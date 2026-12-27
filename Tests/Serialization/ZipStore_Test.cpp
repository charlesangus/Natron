/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

#include <sys/mman.h>

#include <gtest/gtest.h>
#include <zlib.h>

#include <QProcess>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include "Serialization/Bundle/ZipStore.h"

NATRON_NAMESPACE_USING
using Serialization::ZipError;
using Serialization::ZipMember;
using Serialization::ZipReader;
using Serialization::ZipWriter;

namespace {

struct TestMember {
    std::string name;
    std::vector<std::byte> data;
};

std::vector<std::byte>
patternBytes(std::size_t size,
             std::uint32_t seed)
{
    std::vector<std::byte> bytes(size);
    std::uint32_t state = seed * 2654435761u + 1;
    for (std::byte& b : bytes) {
        state = state * 1664525u + 1013904223u;
        b = static_cast<std::byte>(state >> 24);
    }

    return bytes;
}

std::vector<TestMember>
makeMembers(std::size_t count)
{
    static const std::size_t sizes[] = { 0, 1, 63, 64, 65, 1 << 20 };
    std::vector<TestMember> members;
    for (std::size_t i = 0; i < count; ++i) {
        TestMember member;
        member.name = "blobs/node" + std::to_string(i) + ((i % 3 == 0) ? std::string(".bin") : std::string("/curve.bin"));
        member.data = patternBytes(sizes[i % std::size(sizes)], static_cast<std::uint32_t>(i));
        members.push_back(std::move(member));
    }

    return members;
}

void
writeArchive(const std::string& path,
             const std::vector<TestMember>& members)
{
    ZipWriter writer(path);
    for (const TestMember& member : members) {
        writer.addMember(member.name, member.data);
    }
    writer.finish();
}

std::vector<std::byte>
readFile(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    std::vector<char> chars((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<std::byte> bytes(chars.size());
    std::memcpy(bytes.data(), chars.data(), chars.size());

    return bytes;
}

std::string
asString(std::span<const std::byte> bytes)
{
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

void
replaceAll(std::vector<std::byte>& bytes,
           const std::string& from,
           const std::string& to)
{
    ASSERT_EQ(from.size(), to.size());
    auto first = reinterpret_cast<char*>(bytes.data());
    auto last = first + bytes.size();
    int replaced = 0;
    for (auto it = std::search(first, last, from.begin(), from.end()); it != last;
         it = std::search(it + from.size(), last, from.begin(), from.end())) {
        std::memcpy(it, to.data(), to.size());
        ++replaced;
    }
    ASSERT_EQ(replaced, 2) << "expected the name once in the local header and once in the central directory";
}

std::size_t
centralDirectoryOffset(const std::vector<std::byte>& bytes)
{
    std::size_t end = bytes.size() - 22;
    std::uint32_t offset;
    std::memcpy(&offset, bytes.data() + end + 16, 4);

    return offset;
}

QString
findTool(const char* name)
{
    return QStandardPaths::findExecutable(QString::fromUtf8(name));
}

int
runTool(const QString& program,
        const QStringList& args,
        QString* output = nullptr)
{
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(program, args);
    if (!process.waitForFinished(60000)) {
        return -1;
    }
    if (output) {
        *output = QString::fromUtf8(process.readAll());
    }

    return process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
}

struct RawMember {
    std::string name;
    std::uint16_t method = 0;
    bool dataDescriptor = false;
    std::uint32_t crc = 0;
    std::uint32_t uncompressedSize = 0;
    std::vector<std::byte> payload;
};

std::vector<std::byte>
rawDeflate(const std::vector<std::byte>& data)
{
    z_stream strm {};
    EXPECT_EQ(deflateInit2(&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY), Z_OK);
    std::vector<std::byte> out(deflateBound(&strm, static_cast<uLong>(data.size())) + 16);
    strm.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(data.data()));
    strm.avail_in = static_cast<uInt>(data.size());
    strm.next_out = reinterpret_cast<Bytef*>(out.data());
    strm.avail_out = static_cast<uInt>(out.size());
    EXPECT_EQ(deflate(&strm, Z_FINISH), Z_STREAM_END);
    out.resize(strm.total_out);
    deflateEnd(&strm);

    return out;
}

RawMember
deflatedMember(const std::string& name,
               const std::vector<std::byte>& data,
               bool dataDescriptor = false)
{
    RawMember member;
    member.name = name;
    member.method = 8;
    member.dataDescriptor = dataDescriptor;
    member.crc = Serialization::zipCrc32(data);
    member.uncompressedSize = static_cast<std::uint32_t>(data.size());
    member.payload = rawDeflate(data);

    return member;
}

RawMember
storedMember(const std::string& name,
             const std::vector<std::byte>& data)
{
    RawMember member;
    member.name = name;
    member.crc = Serialization::zipCrc32(data);
    member.uncompressedSize = static_cast<std::uint32_t>(data.size());
    member.payload = data;

    return member;
}

void
put16(std::vector<std::byte>& out,
      std::uint32_t v)
{
    out.push_back(static_cast<std::byte>(v & 0xFF));
    out.push_back(static_cast<std::byte>((v >> 8) & 0xFF));
}

void
put32(std::vector<std::byte>& out,
      std::uint32_t v)
{
    put16(out, v & 0xFFFF);
    put16(out, v >> 16);
}

void
putString(std::vector<std::byte>& out,
          const std::string& s)
{
    out.insert(out.end(), reinterpret_cast<const std::byte*>(s.data()), reinterpret_cast<const std::byte*>(s.data()) + s.size());
}

std::vector<std::byte>
buildZip(const std::vector<RawMember>& members)
{
    std::vector<std::byte> out;
    std::vector<std::uint32_t> offsets;
    for (const RawMember& m : members) {
        offsets.push_back(static_cast<std::uint32_t>(out.size()));
        const std::uint16_t flags = m.dataDescriptor ? 8 : 0;
        put32(out, 0x04034b50);
        put16(out, 20);
        put16(out, flags);
        put16(out, m.method);
        put16(out, 0);
        put16(out, 33);
        put32(out, m.dataDescriptor ? 0 : m.crc);
        put32(out, m.dataDescriptor ? 0 : static_cast<std::uint32_t>(m.payload.size()));
        put32(out, m.dataDescriptor ? 0 : m.uncompressedSize);
        put16(out, static_cast<std::uint32_t>(m.name.size()));
        put16(out, 0);
        putString(out, m.name);
        out.insert(out.end(), m.payload.begin(), m.payload.end());
        if (m.dataDescriptor) {
            put32(out, 0x08074b50);
            put32(out, m.crc);
            put32(out, static_cast<std::uint32_t>(m.payload.size()));
            put32(out, m.uncompressedSize);
        }
    }
    const std::uint32_t directoryOffset = static_cast<std::uint32_t>(out.size());
    for (std::size_t i = 0; i < members.size(); ++i) {
        const RawMember& m = members[i];
        put32(out, 0x02014b50);
        put16(out, 20);
        put16(out, 20);
        put16(out, m.dataDescriptor ? 8 : 0);
        put16(out, m.method);
        put16(out, 0);
        put16(out, 33);
        put32(out, m.crc);
        put32(out, static_cast<std::uint32_t>(m.payload.size()));
        put32(out, m.uncompressedSize);
        put16(out, static_cast<std::uint32_t>(m.name.size()));
        put16(out, 0);
        put16(out, 0);
        put16(out, 0);
        put16(out, 0);
        put32(out, 0);
        put32(out, offsets[i]);
        putString(out, m.name);
    }
    const std::uint32_t directorySize = static_cast<std::uint32_t>(out.size()) - directoryOffset;
    put32(out, 0x06054b50);
    put16(out, 0);
    put16(out, 0);
    put16(out, static_cast<std::uint32_t>(members.size()));
    put16(out, static_cast<std::uint32_t>(members.size()));
    put32(out, directorySize);
    put32(out, directoryOffset);
    put16(out, 0);

    return out;
}

class MemoryOutput
    : public Serialization::ZipOutput {
public:
    void write(const void* data,
               std::size_t size) override
    {
        const std::byte* begin = static_cast<const std::byte*>(data);
        bytes.insert(bytes.end(), begin, begin + size);
    }

    std::vector<std::byte> bytes;
};

bool
containsSignature(const std::vector<std::byte>& bytes,
                  std::uint32_t signature)
{
    for (std::size_t i = 0; i + 4 <= bytes.size(); ++i) {
        std::uint32_t value;
        std::memcpy(&value, bytes.data() + i, 4);
        if (value == signature) {
            return true;
        }
    }

    return false;
}

constexpr std::uint32_t kZip64EndSignature = 0x06064b50;
constexpr std::uint32_t kZip64LocatorSignature = 0x07064b50;

// Every member size, member offset, directory offset and the member count crosses the lowered
// limits, so each zip64 field the writer knows is present.
std::vector<std::byte>
forcedZip64Archive(const std::vector<TestMember>& members)
{
    MemoryOutput output;
    ZipWriter writer(output);
    writer.setZip64Limits(64, 3);
    for (const TestMember& member : members) {
        writer.addMember(member.name, member.data);
    }
    writer.finish();

    return output.bytes;
}

std::vector<std::byte>
compressibleBytes(std::size_t size)
{
    std::vector<std::byte> bytes(size);
    for (std::size_t i = 0; i < size; ++i) {
        bytes[i] = static_cast<std::byte>((i / 7) % 13);
    }

    return bytes;
}
} // anon namespace

TEST(ZipStore, RoundTripsMembersOnAlignedOffsets)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    for (std::size_t count : { 0u, 1u, 50u }) {
        SCOPED_TRACE(count);
        std::string path = dir.filePath(QString::fromUtf8("roundtrip%1.ntpz").arg(count)).toStdString();
        std::vector<TestMember> expected = makeMembers(count);
        writeArchive(path, expected);

        ZipReader reader(path);
        const std::vector<ZipMember>& members = reader.members();
        ASSERT_EQ(members.size(), count + 1);
        EXPECT_EQ(members[0].name, "mimetype");
        EXPECT_EQ(members[0].dataOffset, 38u);
        EXPECT_EQ(asString(reader.data("mimetype")), std::string(Serialization::kNatronProjectMimeType));
        for (std::size_t i = 0; i < count; ++i) {
            const ZipMember& member = members[i + 1];
            EXPECT_EQ(member.name, expected[i].name);
            EXPECT_EQ(member.dataOffset % Serialization::kZipMemberAlignment, 0u) << member.name;
            std::span<const std::byte> data = reader.data(member.name);
            EXPECT_EQ(reinterpret_cast<std::uintptr_t>(data.data()) % Serialization::kZipMemberAlignment, 0u) << member.name;
            ASSERT_EQ(data.size(), expected[i].data.size()) << member.name;
            EXPECT_TRUE(std::equal(data.begin(), data.end(), expected[i].data.begin())) << member.name;
        }
        EXPECT_NO_THROW(reader.verify());
        EXPECT_FALSE(reader.contains("missing.bin"));
        EXPECT_THROW(reader.data("missing.bin"), ZipError);
    }
}

TEST(ZipStore, OutputIsDeterministic)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::vector<TestMember> members = makeMembers(12);
    std::string first = dir.filePath(QString::fromUtf8("a.ntpz")).toStdString();
    std::string second = dir.filePath(QString::fromUtf8("b.ntpz")).toStdString();
    writeArchive(first, members);
    writeArchive(second, members);
    EXPECT_TRUE(readFile(first) == readFile(second));
}

TEST(ZipStore, ExternalToolsAcceptOutput)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString path = dir.filePath(QString::fromUtf8("external.ntpz"));
    writeArchive(path.toStdString(), makeMembers(50));

    QString python = findTool("python3");
    if (python.isEmpty()) {
        std::cout << "[  SKIPPED ] python3 not found, zipfile check skipped" << std::endl;
    } else {
        QString output;
        int status = runTool(python, { QString::fromUtf8("-I"), QString::fromUtf8("-c"), QString::fromUtf8("import sys, zipfile\n"
                                                                                                           "z = zipfile.ZipFile(sys.argv[1])\n"
                                                                                                           "sys.exit(0 if z.testzip() is None and len(z.namelist()) == 51 else 1)\n"),
                                       path },
                             &output);
        EXPECT_EQ(status, 0) << output.toStdString();
    }

    QString unzip = findTool("unzip");
    if (unzip.isEmpty()) {
        std::cout << "[  SKIPPED ] unzip not found, unzip -t check skipped" << std::endl;
    } else {
        QString output;
        int status = runTool(unzip, { QString::fromUtf8("-tq"), path }, &output);
        EXPECT_EQ(status, 0) << output.toStdString();
    }
}

TEST(ZipStore, AcceptsForeignStoredAndDeflatedArchives)
{
    QString python = findTool("python3");
    if (python.isEmpty()) {
        std::cout << "[  SKIPPED ] python3 not found, foreign archive checks skipped" << std::endl;

        return;
    }
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString stored = dir.filePath(QString::fromUtf8("stored.zip"));
    QString deflated = dir.filePath(QString::fromUtf8("deflated.zip"));
    QString output;
    int status = runTool(python, { QString::fromUtf8("-I"), QString::fromUtf8("-c"), QString::fromUtf8("import sys, zipfile\n"
                                                                                                       "for path, method in ((sys.argv[1], zipfile.ZIP_STORED), (sys.argv[2], zipfile.ZIP_DEFLATED)):\n"
                                                                                                       "    with zipfile.ZipFile(path, 'w', method) as z:\n"
                                                                                                       "        z.writestr('mimetype', 'application/vnd.natron.project+zip')\n"
                                                                                                       "        z.writestr('project.yaml', 'a' * 1000)\n"
                                                                                                       "        z.writestr('blobs/x.bin', bytes(range(256)))\n"),
                                   stored, deflated },
                         &output);
    ASSERT_EQ(status, 0) << output.toStdString();

    ZipReader reader(stored.toStdString());
    EXPECT_NO_THROW(reader.verify());
    EXPECT_EQ(asString(reader.data("project.yaml")), std::string(1000, 'a'));
    std::span<const std::byte> blob = reader.data("blobs/x.bin");
    ASSERT_EQ(blob.size(), 256u);
    for (std::size_t i = 0; i < blob.size(); ++i) {
        EXPECT_EQ(std::to_integer<std::size_t>(blob[i]), i);
    }

    ZipReader deflatedReader(deflated.toStdString());
    EXPECT_NO_THROW(deflatedReader.verify());
    EXPECT_EQ(asString(deflatedReader.data("project.yaml")), std::string(1000, 'a'));
    EXPECT_EQ(asString(deflatedReader.data("mimetype")), std::string(Serialization::kNatronProjectMimeType));
    std::span<const std::byte> deflatedBlob = deflatedReader.data("blobs/x.bin");
    ASSERT_EQ(deflatedBlob.size(), 256u);
    for (std::size_t i = 0; i < deflatedBlob.size(); ++i) {
        EXPECT_EQ(std::to_integer<std::size_t>(deflatedBlob[i]), i);
    }
}

TEST(ZipStore, ReadsDeflatedAndMixedMembersInAnyOrder)
{
    const std::vector<std::byte> a = compressibleBytes(100000);
    const std::vector<std::byte> b = patternBytes(777, 3);
    const std::vector<std::byte> c = compressibleBytes(5);
    const std::vector<std::byte> empty;
    std::vector<std::byte> zip = buildZip({ deflatedMember("big.bin", a), storedMember("mimetype", c),
                                            deflatedMember("sub/random.bin", b), storedMember("plain.bin", b),
                                            deflatedMember("empty.bin", empty) });
    ZipReader reader { std::span<const std::byte>(zip) };
    ASSERT_EQ(reader.members().size(), 5u);
    EXPECT_NO_THROW(reader.verify());

    std::span<const std::byte> big = reader.data("big.bin");
    ASSERT_EQ(big.size(), a.size());
    EXPECT_EQ(std::memcmp(big.data(), a.data(), a.size()), 0);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(big.data()) % Serialization::kZipMemberAlignment, 0u);
    EXPECT_EQ(reader.data("big.bin").data(), big.data()) << "inflated once and cached";

    std::span<const std::byte> random = reader.data("sub/random.bin");
    ASSERT_EQ(random.size(), b.size());
    EXPECT_EQ(std::memcmp(random.data(), b.data(), b.size()), 0);
    EXPECT_EQ(reader.data("empty.bin").size(), 0u);

    const ZipMember* plain = reader.find("plain.bin");
    ASSERT_NE(plain, nullptr);
    EXPECT_EQ(reader.data(*plain).data(), zip.data() + plain->dataOffset) << "stored members stay zero-copy";

    ZipReader moved = std::move(reader);
    EXPECT_EQ(moved.data("big.bin").data(), big.data());
}

TEST(ZipStore, ReadsDataDescriptorMembers)
{
    const std::vector<std::byte> a = compressibleBytes(4096);
    const std::vector<std::byte> b = patternBytes(100, 9);
    std::vector<std::byte> zip = buildZip({ deflatedMember("a.bin", a, true), storedMember("b.bin", b),
                                            deflatedMember("c.bin", b, true) });
    ZipReader reader { std::span<const std::byte>(zip) };
    EXPECT_NO_THROW(reader.verify());
    EXPECT_EQ(std::memcmp(reader.data("a.bin").data(), a.data(), a.size()), 0);
    EXPECT_EQ(std::memcmp(reader.data("c.bin").data(), b.data(), b.size()), 0);
}

TEST(ZipStore, RejectsBadDeflateStreams)
{
    const std::vector<std::byte> a = compressibleBytes(50000);
    {
        RawMember truncated = deflatedMember("a.bin", a);
        truncated.payload.resize(truncated.payload.size() / 2);
        std::vector<std::byte> zip = buildZip({ truncated });
        ZipReader reader { std::span<const std::byte>(zip) };
        EXPECT_THROW(reader.data("a.bin"), ZipError);
        EXPECT_THROW(reader.verify(), ZipError);
    }
    {
        RawMember longer = deflatedMember("a.bin", a);
        longer.uncompressedSize -= 10;
        std::vector<std::byte> zip = buildZip({ longer });
        ZipReader reader { std::span<const std::byte>(zip) };
        EXPECT_THROW(reader.data("a.bin"), ZipError);
    }
    {
        RawMember shorter = deflatedMember("a.bin", a);
        shorter.uncompressedSize += 10;
        std::vector<std::byte> zip = buildZip({ shorter });
        ZipReader reader { std::span<const std::byte>(zip) };
        EXPECT_THROW(reader.data("a.bin"), ZipError);
    }
    {
        RawMember badCrc = deflatedMember("a.bin", a);
        badCrc.crc ^= 1;
        std::vector<std::byte> zip = buildZip({ badCrc });
        ZipReader reader { std::span<const std::byte>(zip) };
        EXPECT_THROW(reader.data("a.bin"), ZipError);
    }
    {
        RawMember garbage = deflatedMember("a.bin", a);
        for (std::byte& byte : garbage.payload) {
            byte = static_cast<std::byte>(0xFF);
        }
        std::vector<std::byte> zip = buildZip({ garbage });
        ZipReader reader { std::span<const std::byte>(zip) };
        EXPECT_THROW(reader.data("a.bin"), ZipError);
    }
}

TEST(ZipStore, RefusesDeflatedMembersDeclaringMoreThanTheLimits)
{
    // A few bytes of deflate claiming almost 4 GiB: refused on open, before any allocation.
    {
        RawMember bomb = deflatedMember("blobs/a.bin", compressibleBytes(1000));
        bomb.uncompressedSize = 0xFFFFFF00u;
        std::vector<std::byte> zip = buildZip({ bomb });
        EXPECT_THROW(ZipReader { std::span<const std::byte>(zip) }, ZipError);
    }
    // Enough deflated bytes for the ratio, but a size over the per-member cap.
    {
        RawMember large;
        large.name = "blobs/a.bin";
        large.method = 8;
        large.uncompressedSize = static_cast<std::uint32_t>(Serialization::kZipMaxInflatedMemberSize + 1);
        large.payload.resize(large.uncompressedSize / Serialization::kZipMaxDeflateRatio + 1);
        std::vector<std::byte> zip = buildZip({ large });
        EXPECT_THROW(ZipReader { std::span<const std::byte>(zip) }, ZipError);
    }
    // Members each within the per-member cap whose sizes add up past the total cap.
    {
        std::vector<RawMember> members;
        std::uint64_t total = 0;
        for (int i = 0; total <= Serialization::kZipMaxInflatedTotalSize; ++i) {
            RawMember member;
            member.name = "blobs/" + std::to_string(i) + ".bin";
            member.method = 8;
            member.uncompressedSize = static_cast<std::uint32_t>(Serialization::kZipMaxInflatedMemberSize);
            member.payload.resize(member.uncompressedSize / Serialization::kZipMaxDeflateRatio + 1);
            total += member.uncompressedSize;
            members.push_back(std::move(member));
        }
        std::vector<std::byte> zip = buildZip(members);
        EXPECT_THROW(ZipReader { std::span<const std::byte>(zip) }, ZipError);
        members.pop_back();
        zip = buildZip(members);
        EXPECT_NO_THROW(ZipReader { std::span<const std::byte>(zip) });
    }
    // Deflate at its best stays within the ratio, so highly compressible data still opens.
    {
        const std::vector<std::byte> zeros(4 << 20);
        std::vector<std::byte> zip = buildZip({ deflatedMember("blobs/zeros.bin", zeros) });
        ZipReader reader { std::span<const std::byte>(zip) };
        EXPECT_NO_THROW(reader.verify());
        EXPECT_EQ(reader.data("blobs/zeros.bin").size(), zeros.size());
    }
}

TEST(ZipStore, VerifyStreamsDeflatedMembersAndCatchesEveryBadStream)
{
    const std::vector<std::byte> a = compressibleBytes(300000);
    std::vector<std::byte> zip = buildZip({ deflatedMember("a.bin", a), deflatedMember("empty.bin", std::vector<std::byte>()) });
    ZipReader reader { std::span<const std::byte>(zip) };
    EXPECT_NO_THROW(reader.verify());
    EXPECT_NO_THROW(reader.verify("a.bin"));
    EXPECT_NO_THROW(reader.verify("empty.bin"));
    EXPECT_THROW(reader.verify("absent.bin"), ZipError);
    std::span<const std::byte> data = reader.data("a.bin");
    ASSERT_EQ(data.size(), a.size());
    EXPECT_EQ(std::memcmp(data.data(), a.data(), a.size()), 0);

    // Each way a deflate stream can be wrong is caught by the streaming check as by data().
    const auto verifyFails = [&a](const std::function<void(RawMember&)>& damage) {
        RawMember member = deflatedMember("a.bin", a);
        damage(member);
        std::vector<std::byte> bad = buildZip({ member });
        ZipReader badReader { std::span<const std::byte>(bad) };
        EXPECT_THROW(badReader.verify("a.bin"), ZipError);
        EXPECT_THROW(badReader.verify(), ZipError);
    };
    verifyFails([](RawMember& m) { m.payload.resize(m.payload.size() / 2); });
    verifyFails([](RawMember& m) { m.uncompressedSize -= 10; });
    verifyFails([](RawMember& m) { m.uncompressedSize += 10; });
    verifyFails([](RawMember& m) { m.crc ^= 1; });
    verifyFails([](RawMember& m) {
        for (std::byte& byte : m.payload) {
            byte = static_cast<std::byte>(0xFF);
        }
    });
}

TEST(ZipStore, RefusesUnsupportedMethodsByName)
{
    struct Case {
        std::uint16_t method;
        const char* name;
    };
    for (Case c : { Case { 12, "bzip2" }, Case { 14, "lzma" }, Case { 93, "zstd" }, Case { 99, "method 99" } }) {
        RawMember member = storedMember("a.bin", patternBytes(32, 1));
        member.method = c.method;
        std::vector<std::byte> zip = buildZip({ member });
        try {
            ZipReader reader { std::span<const std::byte>(zip) };
            ADD_FAILURE() << "method " << c.method << " was accepted";
        } catch (const ZipError& e) {
            EXPECT_NE(std::string(e.what()).find(c.name), std::string::npos) << e.what();
        }
    }
}

TEST(ZipStore, WriterRefusesBadNames)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ZipWriter writer(dir.filePath(QString::fromUtf8("names.ntpz")).toStdString());
    std::vector<std::byte> data = patternBytes(10, 1);
    for (const char* name : { "", "../evil", "a/../../evil", "/etc/passwd", "a\\b", "a//b", "./a", "C:/x", "dir/" }) {
        EXPECT_THROW(writer.addMember(name, data), ZipError) << name;
    }
    writer.addMember("ok.bin", data);
    EXPECT_THROW(writer.addMember("ok.bin", data), ZipError);
    EXPECT_THROW(writer.addMember("mimetype", data), ZipError);

    writer.finish();
    EXPECT_THROW(writer.addMember("late.bin", data), ZipError);
}

TEST(ZipStore, SmallArchivesCarryNoZip64Records)
{
    MemoryOutput output;
    ZipWriter writer(output);
    for (const TestMember& member : makeMembers(50)) {
        writer.addMember(member.name, member.data);
    }
    writer.finish();
    EXPECT_FALSE(containsSignature(output.bytes, kZip64EndSignature));
    EXPECT_FALSE(containsSignature(output.bytes, kZip64LocatorSignature));
}

TEST(ZipStore, ForcedZip64ArchiveRoundTrips)
{
    const std::vector<TestMember> expected = makeMembers(20);
    const std::vector<std::byte> bytes = forcedZip64Archive(expected);
    EXPECT_TRUE(containsSignature(bytes, kZip64EndSignature));
    EXPECT_TRUE(containsSignature(bytes, kZip64LocatorSignature));

    ZipReader reader { std::span<const std::byte>(bytes) };
    const std::vector<ZipMember>& members = reader.members();
    ASSERT_EQ(members.size(), expected.size() + 1);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const ZipMember& member = members[i + 1];
        EXPECT_EQ(member.name, expected[i].name);
        EXPECT_EQ(member.dataOffset % Serialization::kZipMemberAlignment, 0u) << member.name;
        const std::span<const std::byte> data = reader.data(member.name);
        ASSERT_EQ(data.size(), expected[i].data.size()) << member.name;
        EXPECT_TRUE(std::equal(data.begin(), data.end(), expected[i].data.begin())) << member.name;
    }
    EXPECT_NO_THROW(reader.verify());

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.filePath(QString::fromUtf8("zip64.ntpz"));
    {
        std::ofstream out(path.toStdString(), std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    const QString python = findTool("python3");
    if (python.isEmpty()) {
        std::cout << "[  SKIPPED ] python3 not found, zipfile check skipped" << std::endl;
    } else {
        QString output;
        const int status = runTool(python, { QString::fromUtf8("-I"), QString::fromUtf8("-c"), QString::fromUtf8("import sys, zipfile\n"
                                                                                                                 "z = zipfile.ZipFile(sys.argv[1])\n"
                                                                                                                 "sys.exit(0 if z.testzip() is None and len(z.namelist()) == 21 else 1)\n"),
                                             path },
                                   &output);
        EXPECT_EQ(status, 0) << output.toStdString();
    }
    const QString unzip = findTool("unzip");
    if (unzip.isEmpty()) {
        std::cout << "[  SKIPPED ] unzip not found, unzip -t check skipped" << std::endl;
    } else {
        QString output;
        const int status = runTool(unzip, { QString::fromUtf8("-tq"), path }, &output);
        EXPECT_EQ(status, 0) << output.toStdString();
    }
}

TEST(ZipStore, ForcedZip64ArchiveRejectsTruncationAndSurvivesBitFlips)
{
    const std::vector<std::byte> original = forcedZip64Archive({ { "project.yaml", patternBytes(70, 1) }, { "blobs/a.bin", patternBytes(65, 2) }, { "blobs/b.bin", patternBytes(3, 3) } });
    ASSERT_NO_THROW(ZipReader { std::span<const std::byte>(original) });
    for (std::size_t size = 0; size < original.size(); ++size) {
        std::vector<std::byte> truncated(original.begin(), original.begin() + size);
        EXPECT_THROW(ZipReader { std::span<const std::byte>(truncated) }, ZipError) << "size " << size;
    }
    for (std::size_t i = 0; i < original.size(); ++i) {
        for (int bit = 0; bit < 8; ++bit) {
            std::vector<std::byte> bytes = original;
            bytes[i] ^= static_cast<std::byte>(1 << bit);
            try {
                ZipReader reader { std::span<const std::byte>(bytes) };
                for (const ZipMember& member : reader.members()) {
                    const std::span<const std::byte> data = reader.data(member);
                    ASSERT_GE(data.data(), bytes.data());
                    ASSERT_LE(data.data() + data.size(), bytes.data() + bytes.size());
                }
            } catch (const ZipError&) {
            }
        }
    }
}

TEST(ZipStore, ReadsMoreThan65535Members)
{
    const std::size_t count = 70000;
    MemoryOutput output;
    {
        ZipWriter writer(output);
        for (std::size_t i = 0; i < count; ++i) {
            const std::uint32_t value = static_cast<std::uint32_t>(i);
            writer.addMember("m/" + std::to_string(i), std::span<const std::byte>(reinterpret_cast<const std::byte*>(&value), sizeof(value)));
        }
        writer.finish();
    }
    EXPECT_TRUE(containsSignature(output.bytes, kZip64EndSignature));

    ZipReader reader { std::span<const std::byte>(output.bytes) };
    ASSERT_EQ(reader.members().size(), count + 1);
    for (std::size_t i : { std::size_t(0), std::size_t(65534), std::size_t(65535), count - 1 }) {
        const std::span<const std::byte> data = reader.data("m/" + std::to_string(i));
        ASSERT_EQ(data.size(), 4u);
        std::uint32_t value;
        std::memcpy(&value, data.data(), 4);
        EXPECT_EQ(value, i);
    }
}

// Opt-in: writing the archive image still touches over 4 GiB of real memory, which can OOM a CI
// runner running tests in parallel. The forced-zip64 tests cover the format logic by default.
// The source and the archive image are anonymous mappings that read as zeros.
TEST(ZipStore, WritesAndReadsMembersPast4GiB)
{
    const char* const enabled = std::getenv("NATRON_TEST_LARGE_ZIP");
    if (!enabled || !*enabled) {
        std::cout << "[  SKIPPED ] set NATRON_TEST_LARGE_ZIP to run the past-4-GiB check" << std::endl;

        return;
    }

    const std::size_t hugeSize = (std::size_t(1) << 32) + 100;
    const std::size_t imageSize = hugeSize + (std::size_t(1) << 20);
    void* source = ::mmap(nullptr, hugeSize, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    void* image = ::mmap(nullptr, imageSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if ((source == MAP_FAILED) || (image == MAP_FAILED)) {
        std::cout << "[  SKIPPED ] cannot reserve the address space, past-4-GiB check skipped" << std::endl;
        if (source != MAP_FAILED) {
            ::munmap(source, hugeSize);
        }
        if (image != MAP_FAILED) {
            ::munmap(image, imageSize);
        }

        return;
    }

    class ImageOutput
        : public Serialization::ZipOutput {
    public:
        ImageOutput(std::byte* image, const std::byte* zeros)
            : _image(image)
            , _zeros(zeros)
        {
        }

        void write(const void* data,
                   std::size_t size) override
        {
            if (data != _zeros) {
                std::memcpy(_image + offset, data, size);
            }
            offset += size;
        }

        std::size_t offset = 0;

    private:
        std::byte* _image;
        const std::byte* _zeros;
    };

    const std::byte* zeros = static_cast<const std::byte*>(source);
    ImageOutput output(static_cast<std::byte*>(image), zeros);
    const std::vector<std::byte> tail = patternBytes(10, 9);
    {
        ZipWriter writer(output);
        writer.addMember("before.bin", patternBytes(10, 8));
        writer.addMember("huge.bin", std::span<const std::byte>(zeros, hugeSize), 0);
        writer.addMember("after.bin", tail);
        writer.finish();
    }
    ASSERT_LE(output.offset, imageSize);

    {
        const std::span<const std::byte> bytes(static_cast<const std::byte*>(image), output.offset);
        ZipReader reader { bytes };
        const ZipMember* huge = reader.find("huge.bin");
        ASSERT_NE(huge, nullptr);
        EXPECT_EQ(huge->size, hugeSize);
        EXPECT_EQ(huge->compressedSize, hugeSize);
        EXPECT_EQ(huge->dataOffset % Serialization::kZipMemberAlignment, 0u);
        const ZipMember* after = reader.find("after.bin");
        ASSERT_NE(after, nullptr);
        EXPECT_GT(after->dataOffset, std::uint64_t(1) << 32);
        const std::span<const std::byte> data = reader.data(*after);
        ASSERT_EQ(data.size(), tail.size());
        EXPECT_TRUE(std::equal(data.begin(), data.end(), tail.begin()));
        EXPECT_NO_THROW(reader.verify("after.bin"));
    }
    ::munmap(image, imageSize);
    ::munmap(source, hugeSize);
}

TEST(ZipStore, RejectsMissingAndNonZipFiles)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    EXPECT_THROW(ZipReader(dir.filePath(QString::fromUtf8("absent.ntpz")).toStdString()), ZipError);

    std::string empty = dir.filePath(QString::fromUtf8("empty.ntpz")).toStdString();
    std::ofstream(empty, std::ios::binary).close();
    EXPECT_THROW(ZipReader { empty }, ZipError);

    std::vector<std::byte> text = patternBytes(4096, 7);
    EXPECT_THROW(ZipReader { std::span<const std::byte>(text) }, ZipError);
}

TEST(ZipStore, RejectsEveryTruncation)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::string path = dir.filePath(QString::fromUtf8("small.ntpz")).toStdString();
    writeArchive(path, makeMembers(3));
    std::vector<std::byte> bytes = readFile(path);
    ASSERT_NO_THROW(ZipReader { std::span<const std::byte>(bytes) });

    for (std::size_t size = 0; size < bytes.size(); ++size) {
        std::vector<std::byte> truncated(bytes.begin(), bytes.begin() + size);
        EXPECT_THROW(ZipReader { std::span<const std::byte>(truncated) }, ZipError) << "size " << size;
    }
}

TEST(ZipStore, SurvivesEveryBitFlip)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::string path = dir.filePath(QString::fromUtf8("flip.ntpz")).toStdString();
    std::vector<TestMember> members = { { "project.yaml", patternBytes(40, 1) }, { "blobs/a.bin", patternBytes(65, 2) } };
    writeArchive(path, members);
    const std::vector<std::byte> original = readFile(path);

    int rejected = 0;
    int caughtByCrc = 0;
    for (std::size_t i = 0; i < original.size(); ++i) {
        for (int bit = 0; bit < 8; ++bit) {
            std::vector<std::byte> bytes = original;
            bytes[i] ^= static_cast<std::byte>(1 << bit);
            try {
                ZipReader reader { std::span<const std::byte>(bytes) };
                for (const ZipMember& member : reader.members()) {
                    std::span<const std::byte> data = reader.data(member);
                    ASSERT_GE(data.data(), bytes.data());
                    ASSERT_LE(data.data() + data.size(), bytes.data() + bytes.size());
                }
                try {
                    reader.verify();
                } catch (const ZipError&) {
                    ++caughtByCrc;
                }
            } catch (const ZipError&) {
                ++rejected;
            }
        }
    }
    EXPECT_GT(rejected, 0);
    EXPECT_GT(caughtByCrc, 0);
}

TEST(ZipStore, VerifyDetectsCorruptData)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::string path = dir.filePath(QString::fromUtf8("crc.ntpz")).toStdString();
    writeArchive(path, { { "blobs/a.bin", patternBytes(100, 3) } });
    std::vector<std::byte> bytes = readFile(path);
    ZipReader clean { std::span<const std::byte>(bytes) };
    std::size_t offset = clean.find("blobs/a.bin")->dataOffset;
    bytes[offset + 50] ^= std::byte { 0x01 };

    ZipReader reader { std::span<const std::byte>(bytes) };
    EXPECT_THROW(reader.verify(), ZipError);
    EXPECT_THROW(reader.verify("blobs/a.bin"), ZipError);
    EXPECT_NO_THROW(reader.verify("mimetype"));
}

TEST(ZipStore, RejectsHostileNamesAndUnsupportedEntries)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::string path = dir.filePath(QString::fromUtf8("hostile.ntpz")).toStdString();
    writeArchive(path, { { "aa/evil.bin", patternBytes(8, 4) }, { "ab/evil.bin", patternBytes(8, 5) } });
    const std::vector<std::byte> original = readFile(path);
    ASSERT_NO_THROW(ZipReader { std::span<const std::byte>(original) });

    struct Patch {
        const char* from;
        const char* to;
    };
    for (Patch patch : { Patch { "aa/evil.bin", "../evil.bin" }, Patch { "aa/evil.bin", "/a/evil.bin" },
                         Patch { "aa/evil.bin", "a/../il.bin" }, Patch { "aa/evil.bin", "ab/evil.bin" },
                         Patch { "aa/evil.bin", "aa\\evil.bin" } }) {
        std::vector<std::byte> bytes = original;
        replaceAll(bytes, patch.from, patch.to);
        EXPECT_THROW(ZipReader { std::span<const std::byte>(bytes) }, ZipError) << patch.to;
    }

    const std::size_t central = centralDirectoryOffset(original);
    auto patchCentral = [&](std::size_t field, std::vector<std::uint8_t> value) {
        std::vector<std::byte> bytes = original;
        std::memcpy(bytes.data() + central + field, value.data(), value.size());

        return bytes;
    };
    struct FieldPatch {
        const char* what;
        std::size_t field;
        std::vector<std::uint8_t> value;
    };
    for (const FieldPatch& patch : { FieldPatch { "deflated", 10, { 8, 0 } }, FieldPatch { "encrypted", 8, { 1, 0 } },
                                     FieldPatch { "zip64 size", 24, { 0xFF, 0xFF, 0xFF, 0xFF } },
                                     FieldPatch { "size mismatch", 24, { 7, 0, 0, 0 } },
                                     FieldPatch { "local offset past the data", 42, { 0xF0, 0xFF, 0, 0 } } }) {
        std::vector<std::byte> bytes = patchCentral(patch.field, patch.value);
        EXPECT_THROW(ZipReader { std::span<const std::byte>(bytes) }, ZipError) << patch.what;
    }
}
