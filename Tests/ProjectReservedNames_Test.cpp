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

#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/Knob.h"
#include "Engine/Project.h"

#include "Serialization/ProjectReservedNames.h"

NATRON_NAMESPACE_USING

TEST_F(BaseTest, ProjectReservedNamesMatchTheLiveProject)
{
    const AppInstancePtr app = getApp();
    ASSERT_TRUE(app.get() != 0);
    const ProjectPtr project = app->getProject();
    ASSERT_TRUE(project.get() != 0);

    std::set<std::string> live;
    for (const KnobIPtr& knob : project->getKnobs_mt_safe()) {
        if (!knob->isUserKnob()) {
            live.insert(knob->getName());
        }
    }
    const std::set<std::string>& listed = Serialization::projectReservedNames();

    std::string missing;
    for (const std::string& name : live) {
        if (!listed.count(name)) {
            missing += " " + name;
        }
    }
    std::string extra;
    for (const std::string& name : listed) {
        if (!live.count(name)) {
            extra += " " + name;
        }
    }
    EXPECT_TRUE(missing.empty()) << "built-in project names missing from projectReservedNames():" << missing;
    EXPECT_TRUE(extra.empty()) << "names in projectReservedNames() that the project does not create:" << extra;
}
