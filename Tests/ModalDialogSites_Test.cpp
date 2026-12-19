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

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace fs = std::filesystem;

namespace {

const char* const kScannedDirs[] = { "Engine", "Gui", "App", "Global", "Renderer", "Serialization", "HostSupport" };

std::string
trim(const std::string& s)
{
    const std::size_t first = s.find_first_not_of(" \t\r");
    if (first == std::string::npos) {
        return std::string();
    }
    const std::size_t last = s.find_last_not_of(" \t\r");

    return s.substr(first, last - first + 1);
}

// Counts the calls to the blocking message dialogs on one line. A definition such as
// "Dialogs::errorDialog(const std::string & title," has a parameter list, not arguments, and is skipped.
int
countModalCalls(const std::string& rawLine)
{
    static const std::regex dialogCall("(Dialogs::|->|\\.)(error|warning|information)Dialog\\s*\\(\\s*(const\\s)?");
    static const std::regex messageBoxCall("QMessageBox::(critical|warning|information)\\s*\\(");

    std::string line = rawLine;
    const std::size_t comment = line.find("//");
    if (comment != std::string::npos) {
        line.erase(comment);
    }
    const std::string stripped = trim(line);
    if (stripped.empty() || stripped[0] == '*' || stripped.compare(0, 2, "/*") == 0) {
        return 0;
    }

    int count = 0;
    for (std::sregex_iterator it(line.begin(), line.end(), dialogCall), end; it != end; ++it) {
        if (!(*it)[3].matched) {
            ++count;
        }
    }
    for (std::sregex_iterator it(line.begin(), line.end(), messageBoxCall), end; it != end; ++it) {
        ++count;
    }

    return count;
}

bool
isCppSource(const fs::path& path)
{
    const std::string ext = path.extension().string();

    return ext == ".cpp" || ext == ".h" || ext == ".hpp" || ext == ".mm";
}

std::map<std::string, int>
scanSources(const fs::path& root)
{
    std::map<std::string, int> counts;
    for (const char* dirName : kScannedDirs) {
        const fs::path dir = root / dirName;
        if (!fs::is_directory(dir)) {
            continue;
        }
        for (const fs::directory_entry& entry : fs::recursive_directory_iterator(dir)) {
            if (!entry.is_regular_file() || !isCppSource(entry.path())) {
                continue;
            }
            std::ifstream in(entry.path());
            std::string line;
            int fileCount = 0;
            while (std::getline(in, line)) {
                fileCount += countModalCalls(line);
            }
            if (fileCount > 0) {
                counts[fs::relative(entry.path(), root).generic_string()] = fileCount;
            }
        }
    }

    return counts;
}

struct AllowEntry {
    int count = 0;
    std::string reason;
};

// Lines are "relative/path: count: reason"; blank lines and lines starting with '#' are ignored.
std::map<std::string, AllowEntry>
loadAllowlist(const fs::path& file, std::vector<std::string>* problems)
{
    std::map<std::string, AllowEntry> entries;
    std::ifstream in(file);
    if (!in) {
        problems->push_back("cannot open allowlist " + file.string());

        return entries;
    }
    std::string line;
    int lineNo = 0;
    while (std::getline(in, line)) {
        ++lineNo;
        const std::string text = trim(line);
        if (text.empty() || text[0] == '#') {
            continue;
        }
        const std::string where = "allowlist line " + std::to_string(lineNo) + ": ";
        const std::size_t first = text.find(": ");
        const std::size_t second = first == std::string::npos ? std::string::npos : text.find(": ", first + 2);
        if (second == std::string::npos) {
            problems->push_back(where + "expected 'path: count: reason'");
            continue;
        }
        AllowEntry entry;
        const std::string countText = trim(text.substr(first + 2, second - first - 2));
        if (countText.empty() || countText.find_first_not_of("0123456789") != std::string::npos) {
            problems->push_back(where + "count is not a number");
            continue;
        }
        entry.count = std::stoi(countText);
        entry.reason = trim(text.substr(second + 2));
        if (entry.reason.empty()) {
            problems->push_back(where + "missing reason");
            continue;
        }
        const std::string path = trim(text.substr(0, first));
        if (!entries.insert(std::make_pair(path, entry)).second) {
            problems->push_back(where + "duplicate entry for " + path);
        }
    }

    return entries;
}

} // namespace

TEST(ModalDialogSites, MatcherCountsCallsAndSkipsDeclarations)
{
    EXPECT_EQ(1, countModalCalls("    Dialogs::errorDialog(\"t\", \"m\");"));
    EXPECT_EQ(1, countModalCalls("    Dialogs::warningDialog( tr(\"t\").toStdString(), m );"));
    EXPECT_EQ(1, countModalCalls("    _imp->_gui->informationDialog(title, message, useHtml);"));
    EXPECT_EQ(1, countModalCalls("    app.errorDialog(title, message);"));
    EXPECT_EQ(1, countModalCalls("    QMessageBox::warning(this, title, text);"));
    EXPECT_EQ(2, countModalCalls("    if (a) { Dialogs::errorDialog(t, a); } else { Dialogs::errorDialog(t, b); }"));
    EXPECT_EQ(0, countModalCalls("Dialogs::errorDialog(const std::string & title,"));
    EXPECT_EQ(0, countModalCalls("void errorDialog(const std::string & title, const std::string & message);"));
    EXPECT_EQ(0, countModalCalls("    //Dialogs::errorDialog(title, message);"));
    EXPECT_EQ(0, countModalCalls("    * Dialogs::errorDialog(title, message);"));
    EXPECT_EQ(0, countModalCalls("    Notifications::error(title, message);"));
    EXPECT_EQ(0, countModalCalls("    QMessageBox::question(this, title, text);"));
}

TEST(ModalDialogSites, EverySiteIsAllowlisted)
{
    const fs::path root = fs::path(NATRON_TESTS_SOURCE_DIR).lexically_normal();
    std::vector<std::string> problems;
    const std::map<std::string, AllowEntry> allowed = loadAllowlist(root / "Tests" / "ModalDialogSites.allowlist", &problems);
    for (const std::string& problem : problems) {
        ADD_FAILURE() << problem;
    }

    const std::map<std::string, int> found = scanSources(root);
    EXPECT_FALSE(found.empty()) << "no call sites found under " << root.string() << ": is the source directory right?";

    for (const auto& site : found) {
        const auto it = allowed.find(site.first);
        if (it == allowed.end()) {
            ADD_FAILURE() << site.first << " has " << site.second << " blocking dialog call(s) and no allowlist entry. "
                          << "Use Notifications::error/warning/info, or add the file to Tests/ModalDialogSites.allowlist with a reason.";
        } else if (site.second > it->second.count) {
            ADD_FAILURE() << site.first << " has " << site.second << " blocking dialog call(s) but the allowlist expects "
                          << it->second.count << ".";
        }
    }
}

TEST(ModalDialogSites, NoStaleAllowlistEntries)
{
    const fs::path root = fs::path(NATRON_TESTS_SOURCE_DIR).lexically_normal();
    std::vector<std::string> problems;
    const std::map<std::string, AllowEntry> allowed = loadAllowlist(root / "Tests" / "ModalDialogSites.allowlist", &problems);
    const std::map<std::string, int> found = scanSources(root);

    for (const auto& entry : allowed) {
        const auto it = found.find(entry.first);
        const int actual = it == found.end() ? 0 : it->second;
        if (actual == 0) {
            ADD_FAILURE() << entry.first << " is allowlisted but has no blocking dialog call any more: remove the entry.";
        } else if (actual < entry.second.count) {
            ADD_FAILURE() << entry.first << " is allowlisted for " << entry.second.count << " call(s) but has " << actual
                          << ": lower the count.";
        }
    }
}
