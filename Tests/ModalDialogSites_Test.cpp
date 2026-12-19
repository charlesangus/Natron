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

typedef std::map<std::string, int> KindCounts;

// Lists the blocking message dialog calls on one line, one kind name per call ("errorDialog",
// "QMessageBox::critical", ...). The dialog name needs a word boundary before it, so "onErrorDialog(" and
// "_errorDialogShown" never match, and any qualifier (Dialogs::, Gui::, ->, .) or none is accepted. A definition or
// declaration has a parameter list, not arguments, so "(const ..." and "void [Class::]name(" are skipped.
std::vector<std::string>
modalCallKinds(const std::string& rawLine)
{
    static const std::regex dialogCall("\\b(error|warning|information)Dialog\\s*\\(\\s*(const\\s)?");
    static const std::regex messageBoxCall("QMessageBox::(critical|warning|information)\\s*\\(");
    static const std::regex returnsVoid("\\bvoid\\s*$");
    static const std::regex classQualifier("(\\w+::)*$");

    std::vector<std::string> kinds;
    // std::regex is slow in unoptimised builds, and nearly every line lacks both needles.
    if (rawLine.find("Dialog") == std::string::npos && rawLine.find("QMessageBox::") == std::string::npos) {
        return kinds;
    }
    std::string line = rawLine;
    const std::size_t comment = line.find("//");
    if (comment != std::string::npos) {
        line.erase(comment);
    }
    const std::string stripped = trim(line);
    if (stripped.empty() || stripped[0] == '*' || stripped.compare(0, 2, "/*") == 0) {
        return kinds;
    }

    for (std::sregex_iterator it(line.begin(), line.end(), dialogCall), end; it != end; ++it) {
        if ((*it)[2].matched) {
            continue;
        }
        const std::string before = std::regex_replace(line.substr(0, it->position(0)), classQualifier, "");
        if (std::regex_search(before, returnsVoid)) {
            continue;
        }
        kinds.push_back((*it)[1].str() + "Dialog");
    }
    for (std::sregex_iterator it(line.begin(), line.end(), messageBoxCall), end; it != end; ++it) {
        kinds.push_back("QMessageBox::" + (*it)[1].str());
    }

    return kinds;
}

int
countModalCalls(const std::string& rawLine)
{
    return (int)modalCallKinds(rawLine).size();
}

bool
isCppSource(const fs::path& path)
{
    const std::string ext = path.extension().string();

    return ext == ".cpp" || ext == ".h" || ext == ".hpp" || ext == ".mm";
}

std::map<std::string, KindCounts>
scanSources(const fs::path& root)
{
    std::map<std::string, KindCounts> counts;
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
            KindCounts fileCounts;
            while (std::getline(in, line)) {
                for (const std::string& kind : modalCallKinds(line)) {
                    ++fileCounts[kind];
                }
            }
            if (!fileCounts.empty()) {
                counts[fs::relative(entry.path(), root).generic_string()] = fileCounts;
            }
        }
    }

    return counts;
}

struct AllowEntry {
    KindCounts counts;
    std::string reason;
};

// Lines are "relative/path: kind=count kind=count: reason"; blank lines and lines starting with '#' are ignored.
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
            problems->push_back(where + "expected 'path: kind=count ...: reason'");
            continue;
        }
        AllowEntry entry;
        const std::string countText = trim(text.substr(first + 2, second - first - 2));
        std::istringstream tokens(countText);
        std::string token;
        bool valid = !countText.empty();
        while (valid && tokens >> token) {
            const std::size_t eq = token.find('=');
            const std::string number = eq == std::string::npos ? std::string() : token.substr(eq + 1);
            if (eq == 0 || number.empty() || number.find_first_not_of("0123456789") != std::string::npos || !entry.counts.insert(std::make_pair(token.substr(0, eq), std::stoi(number))).second) {
                valid = false;
            }
        }
        if (!valid) {
            problems->push_back(where + "counts must be unique 'kind=number' tokens");
            continue;
        }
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
    EXPECT_EQ(1, countModalCalls("    errorDialog(title, message);"));
    EXPECT_EQ(1, countModalCalls("    if (a) warningDialog( title, message, true );"));
    EXPECT_EQ(1, countModalCalls("    Gui::informationDialog(title, message, false);"));
    EXPECT_EQ(1, countModalCalls("    errorDialog("));
    EXPECT_EQ(0, countModalCalls("Dialogs::errorDialog(const std::string & title,"));
    EXPECT_EQ(0, countModalCalls("void Gui::errorDialog(const QString& title,"));
    EXPECT_EQ(0, countModalCalls("void Gui::errorDialog(QString title,"));
    EXPECT_EQ(0, countModalCalls("    virtual void errorDialog(const std::string & title, bool useHtml) const;"));
    EXPECT_EQ(0, countModalCalls("    onErrorDialog(title, message);"));
    EXPECT_EQ(0, countModalCalls("    myerrorDialog(title, message);"));
    EXPECT_EQ(0, countModalCalls("    _errorDialogShown = true;"));
    EXPECT_EQ(0, countModalCalls("    connect(a, &A::errorDialog, b, &B::show);"));
    EXPECT_EQ(0, countModalCalls("void errorDialog(const std::string & title, const std::string & message);"));
    EXPECT_EQ(0, countModalCalls("    //Dialogs::errorDialog(title, message);"));
    EXPECT_EQ(0, countModalCalls("    * Dialogs::errorDialog(title, message);"));
    EXPECT_EQ(0, countModalCalls("    Notifications::error(title, message);"));
    EXPECT_EQ(0, countModalCalls("    QMessageBox::question(this, title, text);"));
}

TEST(ModalDialogSites, MatcherReportsCallKinds)
{
    const std::vector<std::string> kinds = modalCallKinds("    errorDialog(a, b); Dialogs::warningDialog(a, b); QMessageBox::critical(this, a, b);");
    ASSERT_EQ(3u, kinds.size());
    EXPECT_EQ("errorDialog", kinds[0]);
    EXPECT_EQ("warningDialog", kinds[1]);
    EXPECT_EQ("QMessageBox::critical", kinds[2]);
}

TEST(ModalDialogSites, EverySiteIsAllowlisted)
{
    const fs::path root = fs::path(NATRON_TESTS_SOURCE_DIR).lexically_normal();
    std::vector<std::string> problems;
    const std::map<std::string, AllowEntry> allowed = loadAllowlist(root / "Tests" / "ModalDialogSites.allowlist", &problems);
    for (const std::string& problem : problems) {
        ADD_FAILURE() << problem;
    }

    const std::map<std::string, KindCounts> found = scanSources(root);
    EXPECT_FALSE(found.empty()) << "no call sites found under " << root.string() << ": is the source directory right?";

    for (const auto& site : found) {
        const auto it = allowed.find(site.first);
        if (it == allowed.end()) {
            ADD_FAILURE() << site.first << " has blocking dialog call(s) and no allowlist entry. "
                          << "Use Notifications::error/warning/info, or add the file to Tests/ModalDialogSites.allowlist with a reason.";
            continue;
        }
        for (const auto& kind : site.second) {
            const auto allowedKind = it->second.counts.find(kind.first);
            const int expected = allowedKind == it->second.counts.end() ? 0 : allowedKind->second;
            if (kind.second > expected) {
                ADD_FAILURE() << site.first << " has " << kind.second << " " << kind.first << " call(s) but the allowlist expects "
                              << expected << ".";
            }
        }
    }
}

TEST(ModalDialogSites, NoStaleAllowlistEntries)
{
    const fs::path root = fs::path(NATRON_TESTS_SOURCE_DIR).lexically_normal();
    std::vector<std::string> problems;
    const std::map<std::string, AllowEntry> allowed = loadAllowlist(root / "Tests" / "ModalDialogSites.allowlist", &problems);
    const std::map<std::string, KindCounts> found = scanSources(root);

    for (const auto& entry : allowed) {
        const auto it = found.find(entry.first);
        if (it == found.end()) {
            ADD_FAILURE() << entry.first << " is allowlisted but has no blocking dialog call any more: remove the entry.";
            continue;
        }
        for (const auto& kind : entry.second.counts) {
            const auto actualKind = it->second.find(kind.first);
            const int actual = actualKind == it->second.end() ? 0 : actualKind->second;
            if (actual < kind.second) {
                ADD_FAILURE() << entry.first << " is allowlisted for " << kind.second << " " << kind.first << " call(s) but has "
                              << actual << ": lower the count or remove the kind.";
            }
        }
    }
}
