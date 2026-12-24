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

#include <fstream>
#include <string>

#include <gtest/gtest.h>

#include <QDir>
#include <QTemporaryDir>

#include <OpenColorIO/OpenColorIO.h>

#include "BaseTest.h"
#include "IccTestProfiles.h"
#include "NativeParity.h"
#include "OcioNodeTestSupport.h"

#include "Engine/AppInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/OCIO/OCIOFileTransform.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING
using namespace OcioNodeTest;

namespace {

bool
writeBytes(const std::string& path,
           const IccTestProfiles::Bytes& bytes)
{
    std::ofstream out(path.c_str(), std::ios::binary);

    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    out.close();

    return bool(out);
}

OCIO_NAMESPACE::ConstTransformRcPtr
fileTransform(const std::string& src)
{
    OCIO_NAMESPACE::FileTransformRcPtr transform = OCIO_NAMESPACE::FileTransform::Create();

    transform->setSrc(src.c_str());
    transform->setInterpolation(OCIO_NAMESPACE::INTERP_LINEAR);

    return transform;
}

bool
pressReload(const NodePtr& node)
{
    KnobButton* button = node ? dynamic_cast<KnobButton*>(node->getKnobByName(kOcioFileParamReload).get()) : NULL;

    EXPECT_TRUE(button != NULL);
    if (!button) {
        return false;
    }
    button->trigger();

    return true;
}

} // namespace

class OCIOFileTransformIccTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        setConfig(getApp(), kStudioURI);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        OCIO_NAMESPACE::ClearAllCaches();
        OCIOFileTransformOp::clearIccInspections();
        BaseTest::TearDown();
    }

    ParityPair makePair()
    {
        ParityPair pair = makeParityPair(getApp(), PLUGINID_NATRON_OCIOFILETRANSFORM, PLUGIN_MAJOR_NATRON_OCIOFILETRANSFORM);

        EXPECT_TRUE(bool(pair.native));

        return pair;
    }

    OCIO_NAMESPACE::ConstCPUProcessorRcPtr reference(const std::string& path)
    {
        return referenceProcessor(config(getApp()), fileTransform(path));
    }
};

TEST_F(OCIOFileTransformIccTest, AMatrixProfileGoesToOpenColorIO)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = QDir(tmp.path()).filePath(QString::fromUtf8("monitor.icc")).toStdString();
    ASSERT_TRUE(writeBytes(path, IccTestProfiles::monitorRgb()));

    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    ASSERT_TRUE(setKnobValue(pair.native, kOcioFileParamFile, path));
    EXPECT_TRUE(persistentMessage(pair.native).isEmpty()) << persistentMessage(pair.native).toStdString();
    expectProcessed(pair.native, pair.source, reference(path), "matrix");
}

TEST_F(OCIOFileTransformIccTest, AHybridProfileIsAnErrorInsteadOfItsMatrix)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // Capital letters in the suffix are an ICC profile too.
    const std::string path = QDir(tmp.path()).filePath(QString::fromUtf8("hybrid.ICC")).toStdString();
    ASSERT_TRUE(writeBytes(path, IccTestProfiles::hybridRgb()));

    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    ASSERT_TRUE(setKnobValue(pair.native, kOcioFileParamFile, path));
    const QString message = persistentMessage(pair.native);
    EXPECT_TRUE(message.contains(QString::fromUtf8("hybrid"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("matrix profiles only"))) << message.toStdString();
    expectProcessed(pair.native, pair.source, OCIO_NAMESPACE::ConstCPUProcessorRcPtr(), "hybrid");
}

TEST_F(OCIOFileTransformIccTest, ALookupTableProfileIsAnError)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = QDir(tmp.path()).filePath(QString::fromUtf8("printer.icm")).toStdString();
    ASSERT_TRUE(writeBytes(path, IccTestProfiles::printerRgbLut()));

    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    ASSERT_TRUE(setKnobValue(pair.native, kOcioFileParamFile, path));
    const QString message = persistentMessage(pair.native);
    EXPECT_TRUE(message.contains(QString::fromUtf8("matrix profiles only"))) << message.toStdString();
    expectProcessed(pair.native, pair.source, OCIO_NAMESPACE::ConstCPUProcessorRcPtr(), "lut");
}

TEST_F(OCIOFileTransformIccTest, ReloadSwitchesBetweenTheOutcomesWhenTheFileIsReplaced)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = QDir(tmp.path()).filePath(QString::fromUtf8("profile.icc")).toStdString();
    ASSERT_TRUE(writeBytes(path, IccTestProfiles::hybridRgb()));

    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    ASSERT_TRUE(setKnobValue(pair.native, kOcioFileParamFile, path));
    EXPECT_FALSE(persistentMessage(pair.native).isEmpty());
    expectProcessed(pair.native, pair.source, OCIO_NAMESPACE::ConstCPUProcessorRcPtr(), "hybrid first");

    ASSERT_TRUE(writeBytes(path, IccTestProfiles::monitorRgb()));
    ASSERT_TRUE(pressReload(pair.native));
    EXPECT_TRUE(persistentMessage(pair.native).isEmpty()) << persistentMessage(pair.native).toStdString();
    expectProcessed(pair.native, pair.source, reference(path), "matrix after reload");

    ASSERT_TRUE(writeBytes(path, IccTestProfiles::hybridRgb()));
    ASSERT_TRUE(pressReload(pair.native));
    EXPECT_FALSE(persistentMessage(pair.native).isEmpty());
    expectProcessed(pair.native, pair.source, OCIO_NAMESPACE::ConstCPUProcessorRcPtr(), "hybrid again");
}
