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

#include "Serialization/Bundle/ZipStore.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <utility>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <zlib.h>

NATRON_NAMESPACE_ENTER
namespace Serialization {

namespace {

    constexpr std::uint32_t kLocalHeaderSignature = 0x04034b50;
    constexpr std::uint32_t kCentralHeaderSignature = 0x02014b50;
    constexpr std::uint32_t kEndOfCentralDirectorySignature = 0x06054b50;
    constexpr std::uint32_t kZip64LocatorSignature = 0x07064b50;
    constexpr std::uint32_t kZip64EndSignature = 0x06064b50;

    constexpr std::size_t kLocalHeaderSize = 30;
    constexpr std::size_t kCentralHeaderSize = 46;
    constexpr std::size_t kEndOfCentralDirectorySize = 22;
    constexpr std::size_t kZip64LocatorSize = 20;
    constexpr std::size_t kZip64EndSize = 56;
    constexpr std::uint64_t kZip64EndRecordSize = kZip64EndSize - 12;
    constexpr std::size_t kZip64LocalExtraSize = 4 + 16;

    // The id usdz uses for its alignment padding; any reader that does not know it skips it.
    constexpr std::uint16_t kAlignmentExtraId = 0x1986;
    constexpr std::uint16_t kZip64ExtraId = 0x0001;

    constexpr std::uint16_t kVersionNeededStored = 10;
    constexpr std::uint16_t kVersionNeededZip64 = 45;
    constexpr std::uint16_t kVersionMadeByUnix = (3 << 8) | 20;
    constexpr std::uint16_t kVersionMadeByUnixZip64 = (3 << 8) | kVersionNeededZip64;
    constexpr std::uint16_t kFlagEncrypted = 1 << 0;
    constexpr std::uint16_t kFlagStrongEncryption = 1 << 6;
    constexpr std::uint16_t kFlagUtf8Name = 1 << 11;
    constexpr std::uint16_t kMethodStored = 0;
    constexpr std::uint16_t kMethodDeflated = 8;

    // 1980-01-01 00:00, the earliest DOS date, so output never depends on the clock.
    constexpr std::uint16_t kDosTime = 0;
    constexpr std::uint16_t kDosDate = (1 << 5) | 1;

    constexpr std::uint32_t kRegularFileMode = 0100644;

    constexpr std::uint16_t kMax16 = 0xFFFF;
    constexpr std::uint32_t kMax32 = 0xFFFFFFFF;

    std::string
    methodName(std::uint16_t method)
    {
        switch (method) {
        case 12:
            return "bzip2 (method 12)";
        case 14:
            return "lzma (method 14)";
        case 93:
            return "zstd (method 93)";
        default:
            return "method " + std::to_string(method);
        }
    }

    struct AlignedFree {
        void operator()(std::byte* p) const
        {
            std::free(p);
        }
    };

    using AlignedBuffer = std::unique_ptr<std::byte, AlignedFree>;

    class ByteSink {
    public:
        void u16(std::uint16_t v)
        {
            _bytes.push_back(static_cast<unsigned char>(v & 0xFF));
            _bytes.push_back(static_cast<unsigned char>(v >> 8));
        }

        void u32(std::uint32_t v)
        {
            u16(static_cast<std::uint16_t>(v & 0xFFFF));
            u16(static_cast<std::uint16_t>(v >> 16));
        }

        void u64(std::uint64_t v)
        {
            u32(static_cast<std::uint32_t>(v & 0xFFFFFFFF));
            u32(static_cast<std::uint32_t>(v >> 32));
        }

        void bytes(std::string_view s)
        {
            _bytes.insert(_bytes.end(), s.begin(), s.end());
        }

        void zeros(std::size_t n)
        {
            _bytes.insert(_bytes.end(), n, 0);
        }

        const unsigned char* data() const
        {
            return _bytes.data();
        }

        std::size_t size() const
        {
            return _bytes.size();
        }

    private:
        std::vector<unsigned char> _bytes;
    };

    std::uint16_t
    readU16(const std::byte* p)
    {
        return static_cast<std::uint16_t>(std::to_integer<unsigned>(p[0]) | (std::to_integer<unsigned>(p[1]) << 8));
    }

    std::uint32_t
    readU32(const std::byte* p)
    {
        return static_cast<std::uint32_t>(readU16(p)) | (static_cast<std::uint32_t>(readU16(p + 2)) << 16);
    }

    std::uint64_t
    readU64(const std::byte* p)
    {
        return static_cast<std::uint64_t>(readU32(p)) | (static_cast<std::uint64_t>(readU32(p + 4)) << 32);
    }

    bool
    isAscii(std::string_view s)
    {
        for (char c : s) {
            if (static_cast<unsigned char>(c) >= 0x80) {
                return false;
            }
        }

        return true;
    }

    // Returns an empty string when the name is acceptable, else why it is not. Names that could
    // escape an extraction directory are refused even though this reader never extracts, because
    // other tools will.
    std::string
    memberNameProblem(std::string_view name,
                      bool allowDirectory)
    {
        if (name.empty()) {
            return "empty member name";
        }
        if (name.find('\0') != std::string_view::npos) {
            return "member name contains a NUL byte";
        }
        if (name.find('\\') != std::string_view::npos) {
            return "member name contains a backslash";
        }
        if (name.front() == '/') {
            return "absolute member name";
        }
        if ((name.size() >= 2) && (name[1] == ':')) {
            return "member name starts with a drive letter";
        }
        std::string_view path = name;
        if (allowDirectory && (path.back() == '/')) {
            path.remove_suffix(1);
        }
        std::size_t start = 0;
        for (;;) {
            std::size_t slash = path.find('/', start);
            std::string_view component = path.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
            if (component.empty()) {
                return "member name has an empty path component";
            }
            if ((component == ".") || (component == "..")) {
                return "member name has a '.' or '..' path component";
            }
            if (slash == std::string_view::npos) {
                break;
            }
            start = slash + 1;
        }

        return std::string();
    }

} // anon namespace

std::uint32_t
zipCrc32(std::span<const std::byte> data,
         std::uint32_t crc)
{
    return static_cast<std::uint32_t>(crc32_z(crc, reinterpret_cast<const Bytef*>(data.data()), data.size()));
}

ZipOutput::~ZipOutput() = default;

struct ZipReader::InflateCache {
    std::mutex mutex;
    std::vector<AlignedBuffer> buffers;
};

std::string
zipMemberNameProblem(std::string_view name)
{
    return memberNameProblem(name, false);
}

ZipWriter::ZipWriter(const std::string& path,
                     std::string_view mimeType,
                     std::string_view root)
    : _path(path)
    , _root(root.empty() ? std::string() : std::string(root) + '/')
{
    _file = std::fopen(path.c_str(), "wb");
    if (!_file) {
        throw ZipError("cannot create " + path + ": " + std::strerror(errno));
    }
    try {
        writeMember(std::string_view("mimetype"), std::as_bytes(std::span<const char>(mimeType.data(), mimeType.size())), false);
    } catch (...) {
        close();
        throw;
    }
}

ZipWriter::ZipWriter(ZipOutput& output,
                     std::string_view mimeType,
                     std::string_view root)
    : _path("<output>")
    , _root(root.empty() ? std::string() : std::string(root) + '/')
    , _output(&output)
{
    try {
        writeMember(std::string_view("mimetype"), std::as_bytes(std::span<const char>(mimeType.data(), mimeType.size())), false);
    } catch (...) {
        close();
        throw;
    }
}

ZipWriter::~ZipWriter()
{
    close();
}

void
ZipWriter::close()
{
    if (_file) {
        std::fclose(_file);
        _file = nullptr;
    }
    _output = nullptr;
}

void
ZipWriter::writeBytes(const void* data,
                      std::size_t size)
{
    if (_output) {
        if (size > 0) {
            try {
                _output->write(data, size);
            } catch (...) {
                close();
                throw;
            }
        }
        _offset += size;

        return;
    }
    if ((size > 0) && (std::fwrite(data, 1, size, _file) != size)) {
        int error = errno;
        close();
        throw ZipError("cannot write " + _path + ": " + std::strerror(error));
    }
    _offset += size;
}

void
ZipWriter::setZip64Limits(std::uint64_t sizeLimit,
                          std::uint64_t countLimit)
{
    _zip64SizeLimit = std::min<std::uint64_t>(std::max<std::uint64_t>(sizeLimit, 1), kMax32);
    _zip64CountLimit = std::min<std::uint64_t>(std::max<std::uint64_t>(countLimit, 1), kMax16);
}

void
ZipWriter::addMember(std::string_view name,
                     std::span<const std::byte> data)
{
    writeMember(name, data, true);
}

void
ZipWriter::addMember(std::string_view name,
                     std::span<const std::byte> data,
                     std::uint32_t crc32)
{
    writeMember(name, data, true, crc32);
}

void
ZipWriter::writeMember(std::string_view relativeName,
                       std::span<const std::byte> data,
                       bool align,
                       std::optional<std::uint32_t> crc32)
{
    if (!_file && !_output) {
        throw ZipError("zip archive " + _path + " is closed");
    }
    const std::string fullName = _root + std::string(relativeName);
    const std::string_view name = fullName;
    std::string problem = memberNameProblem(name, false);
    if (!problem.empty()) {
        throw ZipError(problem + ": \"" + std::string(name) + "\"");
    }
    if (name.size() > kMax16) {
        throw ZipError("member name longer than 65535 bytes");
    }
    std::string key(name);
    if (_names.count(key)) {
        throw ZipError("duplicate member name \"" + key + "\"");
    }

    Entry entry;
    entry.name = key;
    entry.crc = crc32 ? *crc32 : zipCrc32(data);
    entry.size = data.size();
    entry.localHeaderOffset = _offset;
    entry.zip64Sizes = entry.size >= _zip64SizeLimit;

    const std::size_t zip64ExtraSize = entry.zip64Sizes ? kZip64LocalExtraSize : 0;
    std::size_t alignExtraSize = 0;
    if (align) {
        std::uint64_t unpaddedDataStart = _offset + kLocalHeaderSize + name.size() + zip64ExtraSize + 4;
        alignExtraSize = 4 + (kZipMemberAlignment - unpaddedDataStart % kZipMemberAlignment) % kZipMemberAlignment;
    }
    const std::uint32_t classicSize = entry.zip64Sizes ? kMax32 : static_cast<std::uint32_t>(entry.size);

    ByteSink header;
    header.u32(kLocalHeaderSignature);
    header.u16(entry.zip64Sizes ? kVersionNeededZip64 : kVersionNeededStored);
    header.u16(isAscii(name) ? 0 : kFlagUtf8Name);
    header.u16(kMethodStored);
    header.u16(kDosTime);
    header.u16(kDosDate);
    header.u32(entry.crc);
    header.u32(classicSize);
    header.u32(classicSize);
    header.u16(static_cast<std::uint16_t>(name.size()));
    header.u16(static_cast<std::uint16_t>(zip64ExtraSize + alignExtraSize));
    header.bytes(name);
    if (entry.zip64Sizes) {
        header.u16(kZip64ExtraId);
        header.u16(16);
        header.u64(entry.size);
        header.u64(entry.size);
    }
    if (alignExtraSize > 0) {
        header.u16(kAlignmentExtraId);
        header.u16(static_cast<std::uint16_t>(alignExtraSize - 4));
        header.zeros(alignExtraSize - 4);
    }
    writeBytes(header.data(), header.size());
    writeBytes(data.data(), data.size());

    _names.emplace(key, _entries.size());
    _entries.push_back(std::move(entry));
}

void
ZipWriter::finish()
{
    if (!_file && !_output) {
        throw ZipError("zip archive " + _path + " is closed");
    }
    const std::uint64_t directoryOffset = _offset;
    for (const Entry& entry : _entries) {
        const bool zip64Offset = entry.localHeaderOffset >= _zip64SizeLimit;
        ByteSink extra;
        if (entry.zip64Sizes) {
            extra.u64(entry.size);
            extra.u64(entry.size);
        }
        if (zip64Offset) {
            extra.u64(entry.localHeaderOffset);
        }
        const bool zip64 = extra.size() > 0;
        const std::uint32_t classicSize = entry.zip64Sizes ? kMax32 : static_cast<std::uint32_t>(entry.size);

        ByteSink header;
        header.u32(kCentralHeaderSignature);
        header.u16(zip64 ? kVersionMadeByUnixZip64 : kVersionMadeByUnix);
        header.u16(zip64 ? kVersionNeededZip64 : kVersionNeededStored);
        header.u16(isAscii(entry.name) ? 0 : kFlagUtf8Name);
        header.u16(kMethodStored);
        header.u16(kDosTime);
        header.u16(kDosDate);
        header.u32(entry.crc);
        header.u32(classicSize);
        header.u32(classicSize);
        header.u16(static_cast<std::uint16_t>(entry.name.size()));
        header.u16(static_cast<std::uint16_t>(zip64 ? 4 + extra.size() : 0));
        header.u16(0);
        header.u16(0);
        header.u16(0);
        header.u32(kRegularFileMode << 16);
        header.u32(zip64Offset ? kMax32 : static_cast<std::uint32_t>(entry.localHeaderOffset));
        header.bytes(entry.name);
        if (zip64) {
            header.u16(kZip64ExtraId);
            header.u16(static_cast<std::uint16_t>(extra.size()));
            header.bytes(std::string_view(reinterpret_cast<const char*>(extra.data()), extra.size()));
        }
        writeBytes(header.data(), header.size());
    }
    const std::uint64_t directorySize = _offset - directoryOffset;
    const std::uint64_t count = _entries.size();
    const bool zip64Count = count >= _zip64CountLimit;
    const bool zip64DirectorySize = directorySize >= _zip64SizeLimit;
    const bool zip64DirectoryOffset = directoryOffset >= _zip64SizeLimit;

    if (zip64Count || zip64DirectorySize || zip64DirectoryOffset) {
        const std::uint64_t zip64EndOffset = _offset;
        ByteSink zip64End;
        zip64End.u32(kZip64EndSignature);
        zip64End.u64(kZip64EndRecordSize);
        zip64End.u16(kVersionMadeByUnixZip64);
        zip64End.u16(kVersionNeededZip64);
        zip64End.u32(0);
        zip64End.u32(0);
        zip64End.u64(count);
        zip64End.u64(count);
        zip64End.u64(directorySize);
        zip64End.u64(directoryOffset);
        zip64End.u32(kZip64LocatorSignature);
        zip64End.u32(0);
        zip64End.u64(zip64EndOffset);
        zip64End.u32(1);
        writeBytes(zip64End.data(), zip64End.size());
    }

    ByteSink end;
    end.u32(kEndOfCentralDirectorySignature);
    end.u16(0);
    end.u16(0);
    end.u16(zip64Count ? kMax16 : static_cast<std::uint16_t>(count));
    end.u16(zip64Count ? kMax16 : static_cast<std::uint16_t>(count));
    end.u32(zip64DirectorySize ? kMax32 : static_cast<std::uint32_t>(directorySize));
    end.u32(zip64DirectoryOffset ? kMax32 : static_cast<std::uint32_t>(directoryOffset));
    end.u16(0);
    writeBytes(end.data(), end.size());

    if (_output) {
        _output = nullptr;

        return;
    }
    bool flushed = std::fflush(_file) == 0;
    int flushErrno = errno;
    bool closed = std::fclose(_file) == 0;
    _file = nullptr;
    if (!flushed || !closed) {
        throw ZipError("cannot write " + _path + ": " + std::strerror(flushed ? errno : flushErrno));
    }
}

ZipReader::ZipReader(const std::string& path)
    : _origin(path)
    , _inflated(std::make_unique<InflateCache>())
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        throw ZipError("cannot open " + path + ": " + std::strerror(errno));
    }
    struct stat st;
    if (::fstat(fd, &st) != 0) {
        int error = errno;
        ::close(fd);
        throw ZipError("cannot stat " + path + ": " + std::strerror(error));
    }
    if (st.st_size <= 0) {
        ::close(fd);
        throw ZipError(path + " is empty, not a zip archive");
    }
    _size = static_cast<std::size_t>(st.st_size);
    void* mapping = ::mmap(nullptr, _size, PROT_READ, MAP_PRIVATE, fd, 0);
    int mapErrno = errno;
    ::close(fd);
    if (mapping == MAP_FAILED) {
        throw ZipError("cannot map " + path + ": " + std::strerror(mapErrno));
    }
    _mapping = mapping;
    _bytes = static_cast<const std::byte*>(mapping);
    try {
        parse();
    } catch (...) {
        unmap();
        throw;
    }
}

ZipReader::ZipReader(std::span<const std::byte> bytes)
    : _bytes(bytes.data())
    , _size(bytes.size())
    , _origin("<memory>")
    , _inflated(std::make_unique<InflateCache>())
{
    parse();
}

ZipReader::~ZipReader()
{
    _inflated.reset();
    unmap();
}

ZipReader::ZipReader(ZipReader&& other) noexcept
    : _bytes(std::exchange(other._bytes, nullptr))
    , _size(std::exchange(other._size, 0))
    , _mapping(std::exchange(other._mapping, nullptr))
    , _origin(std::move(other._origin))
    , _members(std::move(other._members))
    , _index(std::move(other._index))
    , _inflated(std::move(other._inflated))
{
}

ZipReader&
ZipReader::operator=(ZipReader&& other) noexcept
{
    if (this != &other) {
        unmap();
        _bytes = std::exchange(other._bytes, nullptr);
        _size = std::exchange(other._size, 0);
        _mapping = std::exchange(other._mapping, nullptr);
        _origin = std::move(other._origin);
        _members = std::move(other._members);
        _index = std::move(other._index);
        _inflated = std::move(other._inflated);
    }

    return *this;
}

void
ZipReader::unmap() noexcept
{
    if (_mapping) {
        ::munmap(_mapping, _size);
        _mapping = nullptr;
    }
}

void
ZipReader::parse()
{
    auto fail = [this](const std::string& why) {
        throw ZipError(_origin + ": " + why);
    };

    if (_size < kEndOfCentralDirectorySize) {
        fail("too small to be a zip archive");
    }

    std::size_t endOffset = 0;
    bool foundEnd = false;
    std::size_t lowest = (_size - kEndOfCentralDirectorySize > kMax16) ? _size - kEndOfCentralDirectorySize - kMax16 : 0;
    for (std::size_t pos = _size - kEndOfCentralDirectorySize;; --pos) {
        if ((readU32(_bytes + pos) == kEndOfCentralDirectorySignature) && (pos + kEndOfCentralDirectorySize + readU16(_bytes + pos + 20) == _size)) {
            endOffset = pos;
            foundEnd = true;
            break;
        }
        if (pos == lowest) {
            break;
        }
    }
    if (!foundEnd) {
        fail("no end of central directory record, not a zip archive or truncated");
    }

    const std::byte* end = _bytes + endOffset;
    std::uint32_t diskNumber = readU16(end + 4);
    std::uint32_t directoryDisk = readU16(end + 6);
    std::uint64_t entriesOnDisk = readU16(end + 8);
    std::uint64_t entryCount = readU16(end + 10);
    std::uint64_t directorySize = readU32(end + 12);
    std::uint64_t directoryOffset = readU32(end + 16);

    // The directory must end where the record after it begins, which is the zip64 end record when there is one.
    std::uint64_t directoryLimit = endOffset;
    if ((endOffset >= kZip64LocatorSize) && (readU32(end - kZip64LocatorSize) == kZip64LocatorSignature)) {
        const std::byte* locator = end - kZip64LocatorSize;
        const std::uint64_t zip64EndOffset = readU64(locator + 8);
        if ((readU32(locator + 4) != 0) || (readU32(locator + 16) != 1)) {
            fail("multi-disk archives are not supported");
        }
        const std::uint64_t locatorOffset = endOffset - kZip64LocatorSize;
        if ((zip64EndOffset > locatorOffset) || (locatorOffset - zip64EndOffset < kZip64EndSize)) {
            fail("zip64 end of central directory record lies outside the archive");
        }
        const std::byte* zip64End = _bytes + zip64EndOffset;
        if (readU32(zip64End) != kZip64EndSignature) {
            fail("bad zip64 end of central directory signature");
        }
        const std::uint64_t recordSize = readU64(zip64End + 4);
        if ((recordSize < kZip64EndRecordSize) || (recordSize > locatorOffset - zip64EndOffset - 12)) {
            fail("malformed zip64 end of central directory record");
        }
        const std::uint32_t zip64Disk = readU32(zip64End + 16);
        const std::uint32_t zip64DirectoryDisk = readU32(zip64End + 20);
        const std::uint64_t zip64EntriesOnDisk = readU64(zip64End + 24);
        const std::uint64_t zip64EntryCount = readU64(zip64End + 32);
        const std::uint64_t zip64DirectorySize = readU64(zip64End + 40);
        const std::uint64_t zip64DirectoryOffset = readU64(zip64End + 48);
        if (((entriesOnDisk != kMax16) && (entriesOnDisk != zip64EntriesOnDisk)) || ((entryCount != kMax16) && (entryCount != zip64EntryCount)) || ((directorySize != kMax32) && (directorySize != zip64DirectorySize)) || ((directoryOffset != kMax32) && (directoryOffset != zip64DirectoryOffset))) {
            fail("zip64 and classic end of central directory records disagree");
        }
        diskNumber = zip64Disk;
        directoryDisk = zip64DirectoryDisk;
        entriesOnDisk = zip64EntriesOnDisk;
        entryCount = zip64EntryCount;
        directorySize = zip64DirectorySize;
        directoryOffset = zip64DirectoryOffset;
        directoryLimit = zip64EndOffset;
    } else if ((entriesOnDisk == kMax16) || (entryCount == kMax16) || (directorySize == kMax32) || (directoryOffset == kMax32)) {
        fail("end of central directory needs a zip64 record, which is missing");
    }
    if ((diskNumber != 0) || (directoryDisk != 0) || (entriesOnDisk != entryCount)) {
        fail("multi-disk archives are not supported");
    }
    if ((directoryOffset > directoryLimit) || (directoryLimit - directoryOffset < directorySize)) {
        fail("central directory lies outside the archive");
    }
    if (entryCount > directorySize / kCentralHeaderSize) {
        fail("central directory is truncated");
    }

    const std::size_t directoryEnd = static_cast<std::size_t>(directoryOffset + directorySize);
    std::uint64_t inflatedTotal = 0;
    std::size_t pos = static_cast<std::size_t>(directoryOffset);
    _members.reserve(static_cast<std::size_t>(entryCount));
    for (std::uint64_t i = 0; i < entryCount; ++i) {
        if (directoryEnd - pos < kCentralHeaderSize) {
            fail("central directory is truncated");
        }
        const std::byte* header = _bytes + pos;
        if (readU32(header) != kCentralHeaderSignature) {
            fail("bad central directory entry signature");
        }
        std::uint16_t flags = readU16(header + 8);
        std::uint16_t method = readU16(header + 10);
        std::uint32_t crc = readU32(header + 16);
        std::uint64_t compressedSize = readU32(header + 20);
        std::uint64_t size = readU32(header + 24);
        std::size_t nameSize = readU16(header + 28);
        std::size_t extraSize = readU16(header + 30);
        std::size_t commentSize = readU16(header + 32);
        std::uint32_t startDisk = readU16(header + 34);
        std::uint64_t localOffset = readU32(header + 42);

        if (directoryEnd - pos - kCentralHeaderSize < nameSize + extraSize + commentSize) {
            fail("central directory entry overruns the directory");
        }
        std::string name(reinterpret_cast<const char*>(header + kCentralHeaderSize), nameSize);
        const std::string label = "member \"" + name + "\": ";

        const bool wantsZip64 = (size == kMax32) || (compressedSize == kMax32) || (localOffset == kMax32) || (startDisk == kMax16);
        bool sawZip64 = false;
        const std::byte* extra = header + kCentralHeaderSize + nameSize;
        for (std::size_t e = 0; e < extraSize;) {
            if (extraSize - e < 4) {
                fail(label + "malformed extra field");
            }
            std::uint16_t id = readU16(extra + e);
            std::size_t blockSize = readU16(extra + e + 2);
            if (extraSize - e - 4 < blockSize) {
                fail(label + "malformed extra field");
            }
            if (id == kZip64ExtraId) {
                if (sawZip64) {
                    fail(label + "more than one zip64 extra field");
                }
                sawZip64 = true;
                // Only the fields whose classic value is the 0xFFFF... sentinel are present, in this order.
                const std::byte* field = extra + e + 4;
                std::size_t left = blockSize;
                auto take64 = [&](std::uint64_t* value) {
                    if (left < 8) {
                        fail(label + "zip64 extra field is too short");
                    }
                    *value = readU64(field);
                    field += 8;
                    left -= 8;
                };
                if (size == kMax32) {
                    take64(&size);
                }
                if (compressedSize == kMax32) {
                    take64(&compressedSize);
                }
                if (localOffset == kMax32) {
                    take64(&localOffset);
                }
                if (startDisk == kMax16) {
                    if (left < 4) {
                        fail(label + "zip64 extra field is too short");
                    }
                    startDisk = readU32(field);
                }
            }
            e += 4 + blockSize;
        }
        if (wantsZip64 && !sawZip64) {
            fail(label + "sizes or offset need a zip64 extra field, which is missing");
        }
        if (flags & (kFlagEncrypted | kFlagStrongEncryption)) {
            fail(label + "encrypted members are not supported");
        }
        if ((method != kMethodStored) && (method != kMethodDeflated)) {
            fail(label + "compression " + methodName(method) + " is not supported, only stored and deflate");
        }
        if ((method == kMethodStored) && (compressedSize != size)) {
            fail(label + "stored member with differing compressed and uncompressed sizes");
        }
        if (method == kMethodDeflated) {
            if (compressedSize < size / kZipMaxDeflateRatio + ((size % kZipMaxDeflateRatio) != 0 ? 1 : 0)) {
                fail(label + "declares " + std::to_string(size) + " bytes from " + std::to_string(compressedSize) + " deflated bytes, more than deflate can produce");
            }
            if (size > kZipMaxInflatedMemberSize) {
                fail(label + "declares " + std::to_string(size) + " uncompressed bytes, more than the " + std::to_string(kZipMaxInflatedMemberSize) + " a deflated member may hold");
            }
            inflatedTotal += size;
            if (inflatedTotal > kZipMaxInflatedTotalSize) {
                fail("deflated members declare more than " + std::to_string(kZipMaxInflatedTotalSize) + " uncompressed bytes in total");
            }
        }
        if (startDisk != 0) {
            fail(label + "multi-disk archives are not supported");
        }
        std::string problem = memberNameProblem(name, true);
        if (!problem.empty()) {
            fail(label + problem);
        }

        if ((localOffset > directoryOffset) || (directoryOffset - localOffset < kLocalHeaderSize)) {
            fail(label + "local header lies outside the archive data");
        }
        const std::byte* local = _bytes + localOffset;
        if (readU32(local) != kLocalHeaderSignature) {
            fail(label + "bad local header signature");
        }
        if (readU16(local + 6) & (kFlagEncrypted | kFlagStrongEncryption)) {
            fail(label + "encrypted members are not supported");
        }
        if (readU16(local + 8) != method) {
            fail(label + "local header and central directory compression methods differ");
        }
        std::size_t localNameSize = readU16(local + 26);
        std::size_t localExtraSize = readU16(local + 28);
        std::uint64_t dataOffset = localOffset + kLocalHeaderSize + localNameSize + localExtraSize;
        if ((dataOffset > directoryOffset) || (directoryOffset - dataOffset < compressedSize)) {
            fail(label + "member data lies outside the archive data");
        }
        if ((localNameSize != nameSize) || (std::memcmp(local + kLocalHeaderSize, name.data(), nameSize) != 0)) {
            fail(label + "local and central directory names differ");
        }

        pos += kCentralHeaderSize + nameSize + extraSize + commentSize;

        if (name.back() == '/') {
            if (size != 0) {
                fail(label + "directory entry with data");
            }
            continue;
        }
        if (_index.count(name)) {
            fail(label + "duplicate member name");
        }
        _index.emplace(name, _members.size());
        ZipMember member;
        member.name = std::move(name);
        member.dataOffset = dataOffset;
        member.size = size;
        member.compressedSize = compressedSize;
        member.method = method;
        member.crc32 = crc;
        _members.push_back(std::move(member));
    }
}

const ZipMember*
ZipReader::find(std::string_view name) const
{
    auto it = _index.find(std::string(name));

    return it == _index.end() ? nullptr : &_members[it->second];
}

std::span<const std::byte>
ZipReader::data(const ZipMember& member) const
{
    if (member.method == kMethodStored) {
        return std::span<const std::byte>(_bytes + member.dataOffset, member.size);
    }
    if (member.size == 0) {
        return {};
    }
    auto it = _index.find(member.name);
    if (it == _index.end()) {
        throw ZipError(_origin + ": no member \"" + member.name + "\"");
    }
    const std::size_t slot = it->second;
    const std::string label = _origin + ": member \"" + member.name + "\": ";

    std::lock_guard<std::mutex> lock(_inflated->mutex);
    if (_inflated->buffers.empty()) {
        _inflated->buffers.resize(_members.size());
    }
    AlignedBuffer& buffer = _inflated->buffers[slot];
    if (!buffer) {
        // One byte beyond the declared size lets a stream that is too long be told apart from
        // one that fits exactly.
        const std::size_t capacity = static_cast<std::size_t>(member.size) + 1;
        const std::size_t rounded = (capacity + kZipMemberAlignment - 1) / kZipMemberAlignment * kZipMemberAlignment;
        AlignedBuffer out(static_cast<std::byte*>(std::aligned_alloc(kZipMemberAlignment, rounded)));
        if (!out) {
            throw ZipError(label + "cannot allocate " + std::to_string(member.size) + " bytes");
        }

        z_stream strm {};
        if (inflateInit2(&strm, -MAX_WBITS) != Z_OK) {
            throw ZipError(label + "cannot initialise inflate");
        }
        strm.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(_bytes + member.dataOffset));
        // Deflated members inflate to at most kZipMaxInflatedMemberSize, whose valid streams fit in one uInt.
        strm.avail_in = static_cast<uInt>(std::min<std::uint64_t>(member.compressedSize, std::numeric_limits<uInt>::max()));
        strm.next_out = reinterpret_cast<Bytef*>(out.get());
        strm.avail_out = static_cast<uInt>(capacity);
        int ret = inflate(&strm, Z_FINISH);
        const uLong produced = strm.total_out;
        inflateEnd(&strm);

        if (produced > member.size) {
            throw ZipError(label + "deflate stream is longer than its declared size of " + std::to_string(member.size) + " bytes");
        }
        if (ret == Z_BUF_ERROR) {
            throw ZipError(label + "deflate stream is truncated");
        }
        if (ret != Z_STREAM_END) {
            throw ZipError(label + "corrupt deflate stream");
        }
        if (produced != member.size) {
            throw ZipError(label + "deflate stream is shorter than its declared size of " + std::to_string(member.size) + " bytes");
        }
        if (zipCrc32(std::span<const std::byte>(out.get(), member.size)) != member.crc32) {
            throw ZipError(label + "CRC-32 mismatch");
        }
        buffer = std::move(out);
    }

    return std::span<const std::byte>(buffer.get(), member.size);
}

std::span<const std::byte>
ZipReader::data(std::string_view name) const
{
    const ZipMember* member = find(name);
    if (!member) {
        throw ZipError(_origin + ": no member \"" + std::string(name) + "\"");
    }

    return data(*member);
}

void
ZipReader::verifyMember(const ZipMember& member) const
{
    const std::string label = _origin + ": member \"" + member.name + "\": ";
    // data() hands out an empty deflated member without inflating it, so it is checked the same way.
    if ((member.method == kMethodStored) || (member.size == 0)) {
        if (zipCrc32(std::span<const std::byte>(_bytes + member.dataOffset, member.size)) != member.crc32) {
            throw ZipError(label + "CRC-32 mismatch");
        }

        return;
    }

    z_stream strm {};
    if (inflateInit2(&strm, -MAX_WBITS) != Z_OK) {
        throw ZipError(label + "cannot initialise inflate");
    }
    struct InflateEnd {
        z_stream* strm;
        ~InflateEnd() { inflateEnd(strm); }
    } inflateEndGuard { &strm };

    std::vector<std::byte> window(64 * 1024);
    strm.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(_bytes + member.dataOffset));
    strm.avail_in = static_cast<uInt>(std::min<std::uint64_t>(member.compressedSize, std::numeric_limits<uInt>::max()));
    std::uint64_t produced = 0;
    std::uint32_t crc = 0;
    int ret = Z_OK;
    while (ret == Z_OK) {
        strm.next_out = reinterpret_cast<Bytef*>(window.data());
        strm.avail_out = static_cast<uInt>(window.size());
        ret = inflate(&strm, Z_NO_FLUSH);
        const std::size_t got = window.size() - strm.avail_out;
        produced += got;
        if (produced > member.size) {
            throw ZipError(label + "deflate stream is longer than its declared size of " + std::to_string(member.size) + " bytes");
        }
        crc = zipCrc32(std::span<const std::byte>(window.data(), got), crc);
    }
    if (ret == Z_BUF_ERROR) {
        throw ZipError(label + "deflate stream is truncated");
    }
    if (ret != Z_STREAM_END) {
        throw ZipError(label + "corrupt deflate stream");
    }
    if (produced != member.size) {
        throw ZipError(label + "deflate stream is shorter than its declared size of " + std::to_string(member.size) + " bytes");
    }
    if (crc != member.crc32) {
        throw ZipError(label + "CRC-32 mismatch");
    }
}

void
ZipReader::verify() const
{
    for (const ZipMember& member : _members) {
        verifyMember(member);
    }
}

void
ZipReader::verify(std::string_view name) const
{
    const ZipMember* member = find(name);
    if (!member) {
        throw ZipError(_origin + ": no member \"" + std::string(name) + "\"");
    }
    verifyMember(*member);
}

} // namespace Serialization
NATRON_NAMESPACE_EXIT
