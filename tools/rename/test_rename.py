import shutil
import subprocess
import sys
from pathlib import Path

import pytest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import rename  # noqa: E402

FIXTURES = HERE / "fixtures"
SCRIPT = HERE / "rename.py"


def git(root, *args):
    return subprocess.run(
        ["git", "-c", "user.name=test", "-c", "user.email=test@example.com", *args],
        cwd=root,
        check=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    ).stdout


def run(root, *args):
    return subprocess.run(
        [sys.executable, str(SCRIPT), "--root", str(root), *args],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )


def snapshot(root):
    return {
        p.relative_to(root).as_posix(): p.read_bytes()
        for p in sorted(root.rglob("*"))
        if p.is_file() and ".git" not in p.relative_to(root).parts
    }


@pytest.fixture
def repo(tmp_path):
    root = tmp_path / "repo"
    shutil.copytree(FIXTURES, root)
    (root / "gitattributes").rename(root / ".gitattributes")
    raw = root / "Tests" / "fixtures" / "raw"
    raw.mkdir(parents=True, exist_ok=True)
    # Assembled at runtime so no file in the repo is a literal LFS pointer,
    # which git-lfs's pre-push check would reject as a missing object.
    (raw / "natron-sample.dng").write_text(
        "version https://git-lfs.github.com/spec/v1\n"
        "oid sha256:4d7a214614ab2935c943f9e0ff69d22eadbb8f32b1258daaa5e2ca24d17e2393\n"
        "size 1234\n"
    )
    git(root, "init", "-q")
    git(root, "add", "-A")
    git(root, "commit", "-q", "-m", "base")
    return root


def read(root, path):
    return (root / path).read_text()


def test_first_run_output(repo):
    result = run(repo)
    assert result.returncode == 0, result.stderr

    macros = read(repo, "Global/Macros.h")
    assert " * This file is part of OpenNucleon <https://opennucleon.github.io/>,\n" \
        " * (C) 2026 The OpenNucleon developers\n" \
        " * (C) 2018-2023 The Natron developers\n" \
        " * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat\n" in macros
    assert "#ifndef NUCLEON_GLOBAL_MACROS_H\n#define NUCLEON_GLOBAL_MACROS_H\n" in macros
    assert "namespace Nucleon {\n}\n#define NUCLEON_NAMESPACE Nucleon\n" in macros
    assert "#define NUCLEON_NAMESPACE_ENTER namespace NUCLEON_NAMESPACE {\n" in macros
    assert '#define NUCLEON_COPYRIGHT "(C) 2026 The OpenNucleon developers. ' \
        '(C) 2018-2023 The Natron developers. (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat."' in macros
    assert '#define NUCLEON_ORGANIZATION_NAME "OpenNucleon"' in macros
    assert '#define NUCLEON_ORGANIZATION_DOMAIN_TOPLEVEL "io"' in macros
    assert '#define NUCLEON_ORGANIZATION_DOMAIN_SUB "github.opennucleon"' in macros
    assert '#define NUCLEON_ORGANIZATION_DOMAIN "opennucleon.github.io"' in macros
    assert '#define NUCLEON_APPLICATION_NAME "Nucleon"' in macros
    assert '#define NUCLEON_WEBSITE_URL "https://opennucleon.github.io"' in macros
    assert '#define NUCLEON_ISSUE_TRACKER_URL "https://github.com/opennucleon/OpenNucleon/issues"' in macros
    assert '#define NUCLEON_PROJECT_FILE_EXT "nucz"' in macros
    assert '#define NUCLEON_PROJECT_FILE_MIME_TYPE "application/vnd.opennucleon.project"' in macros
    assert '#define NUCLEON_CACHE_FILE_EXT "nucc"' in macros
    assert '#define NUCLEON_LAYOUT_FILE_EXT "nucl"' in macros
    assert '#define NUCLEON_PRESETS_FILE_EXT "nucp"' in macros

    header = read(repo, "Engine/NucleonThing.h")
    assert header.startswith("#ifndef NUCLEON_ENGINE_NUCLEONTHING_H\n")
    assert "class NucleonThing {\n" in header
    assert '"io.github.opennucleon.Nucleon"' in header

    assert read(repo, "Engine/NucleonThing.cpp").startswith('#include "NucleonThing.h"\n')
    assert read(repo, "Engine/User.cpp") == (
        '#include "Engine/NucleonThing.h"\n\nusing Nucleon::NucleonThing;\n'
    )

    cmake = read(repo, "CMakeLists.txt")
    assert "project(Nucleon CXX)" in cmake
    assert "option(NUCLEON_BUILD_TESTS" in cmake
    assert "add_library(NucleonEngine\n    Engine/NucleonThing.cpp\n" in cmake
    assert cmake.startswith(
        "# This file is part of OpenNucleon <https://opennucleon.github.io/>,\n"
        "# (C) 2026 The OpenNucleon developers\n"
        "# (C) 2018-2023 The Natron developers\n"
    )

    pyplug = read(repo, "Gui/Resources/PyPlugs/ZMask.py")
    assert 'return "io.github.opennucleon.ZMask"' in pyplug
    assert "import NucleonEngine\nfrom NucleonGui import *\n" in pyplug
    assert 'nucleon.setStatus("ok")' in pyplug
    assert "fr.inria" not in pyplug

    mime = read(repo, "Gui/Resources/Mime/x-nucleon.xml")
    assert '<mime-type type="application/vnd.opennucleon.project">' in mime
    assert '<glob pattern="*.nucz"/>' in mime
    assert '<glob pattern="*.nucl"/>' in mime

    desktop = read(repo, "Gui/Resources/Applications/io.github.opennucleon.Nucleon.desktop")
    assert "Icon=io.github.opennucleon.Nucleon\n" in desktop
    assert "Exec=Nucleon %f\n" in desktop

    assert read(repo, "Tests/Layout_Test.cpp") == (
        'static const char* const kLayoutFixture = "Tests/fixtures/default.nucl";\n'
        'static const char* const kProjectFixture = "Tests/fixtures/scene.nucz";\n'
        'static const char* const kPresetsFixture = "presets.nucp";\n'
        'static const char* const kCacheFixture = "tiles.nucc";\n'
    )
    assert read(repo, "Tests/fixtures/default.nucl") == '{"layout": "Nucleon"}\n'
    assert read(repo, "libs/OpenFX_extensions/ofxNucleon.h") == (
        '#define kNucleonOfxParamStringSublabelName "NucleonOfxParamStringSublabelName"\n'
    )
    assert "*.nucz binary\n" in read(repo, ".gitattributes")

    readme = read(repo, "README.md")
    assert readme.startswith("# Nucleon\n")
    assert "Clone https://github.com/opennucleon/OpenNucleon and build with ghcr.io/opennucleon/nucleon-dev." in readme
    assert "https://github.com/opennucleon/openfx-misc and https://github.com/opennucleon/openfx-nucleon." in readme
    assert "Settings live in ~/.config/OpenNucleon/Nucleon.conf." in readme


def test_second_run_is_noop(repo):
    assert run(repo).returncode == 0
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "renamed")
    before = snapshot(repo)

    result = run(repo)
    assert result.returncode == 0, result.stderr
    assert snapshot(repo) == before
    assert git(repo, "status", "--porcelain") == ""
    assert "files whose content changed (0)" in result.stdout
    assert "path renames (0)" in result.stdout


def test_allowlist(repo):
    decision = "docs/decisions/2026-01-01-keep-natron-name.md"
    vendored = "libs/vendored/README.Natron"
    kept = {p: (repo / p).read_bytes() for p in (decision, vendored)}

    assert run(repo).returncode == 0

    for path, data in kept.items():
        assert (repo / path).read_bytes() == data

    readme = read(repo, "README.md")
    assert "OpenNucleon is a fork of Natron.\n" in readme
    assert "See https://github.com/NatronGitHub/Natron/issues/202 for the history." in readme
    assert "User guide: https://natron.readthedocs.io/en/rb-2.6/\n" in readme
    assert f"Why the name stayed: {decision}\n" in readme
    assert f"Vendored notes: {vendored}\n" in readme

    macros = read(repo, "Global/Macros.h")
    assert ' * (C) 2018-2023 The Natron developers\n' in macros
    assert '#define NUCLEON_FORUM_URL "https://discuss.pixls.us/c/software/natron"' in macros


def test_extension_rules_leave_bare_nl(repo):
    assert run(repo).returncode == 0
    text = read(repo, "Engine/Text.cpp")
    assert "    int nl = 0;\n" in text
    assert "            ++nl;\n" in text
    assert "    return nl;\n" in text
    assert 'kNewlineName = "nl";' in text
    assert 'kLayoutName = "default.nucl";' in text
    assert "nucl" not in text.replace('"default.nucl"', "")


def test_binary_and_lfs_files(repo):
    icon = (repo / "Gui/Resources/Icons/natron/natronIcon.png").read_bytes()
    scene = (repo / "Tests/fixtures/scene.ntpz").read_bytes()
    pointer = "Tests/fixtures/raw/natron-sample.dng"
    pointer_data = (repo / pointer).read_bytes()

    assert run(repo).returncode == 0

    assert (repo / "Gui/Resources/Icons/nucleon/nucleonIcon.png").read_bytes() == icon
    assert (repo / "Tests/fixtures/scene.nucz").read_bytes() == scene
    assert not (repo / pointer).exists()
    assert (repo / "Tests/fixtures/raw/nucleon-sample.dng").read_bytes() == pointer_data
    assert "R  Tests/fixtures/raw/natron-sample.dng -> Tests/fixtures/raw/nucleon-sample.dng" \
        in git(repo, "status", "--porcelain")


def test_renamed_directory_and_included_header(repo):
    assert run(repo).returncode == 0

    assert not (repo / "Gui/Resources/Icons/natron").exists()
    assert (repo / "Gui/Resources/Icons/nucleon").is_dir()
    assert not (repo / "Engine/NatronThing.h").exists()

    status = git(repo, "status", "--porcelain")
    assert "R  Gui/Resources/Icons/natron/natronIcon.png -> Gui/Resources/Icons/nucleon/nucleonIcon.png" in status
    assert "Engine/NatronThing.h -> Engine/NucleonThing.h" in status

    included = read(repo, "Engine/User.cpp").splitlines()[0]
    assert included == '#include "Engine/NucleonThing.h"'
    assert (repo / "Engine/NucleonThing.h").is_file()


def test_path_collision_aborts_with_both_paths(repo):
    (repo / "Engine/NucleonThing.h").write_text("#pragma once\n")
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "clash")
    before = snapshot(repo)

    result = run(repo)

    assert result.returncode == rename.EXIT_COLLISION
    assert "Engine/NatronThing.h" in result.stderr
    assert "Engine/NucleonThing.h" in result.stderr
    assert snapshot(repo) == before
    assert git(repo, "status", "--porcelain") == ""


def test_changed_since_touches_only_diffed_files(repo):
    base = git(repo, "rev-parse", "HEAD").strip()
    (repo / "Engine/Feature.cpp").write_text(
        '#include "Engine/NatronThing.h"\n\nNATRON_NAMESPACE_ENTER\nNATRON_NAMESPACE_EXIT\n'
    )
    readme = repo / "README.md"
    readme.write_text(readme.read_text() + "Natron branch note.\n")
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "branch work")
    before = snapshot(repo)

    result = run(repo, "--changed-since", base)
    assert result.returncode == 0, result.stderr

    assert read(repo, "Engine/Feature.cpp") == (
        '#include "Engine/NucleonThing.h"\n\nNUCLEON_NAMESPACE_ENTER\nNUCLEON_NAMESPACE_EXIT\n'
    )
    assert read(repo, "README.md").endswith("Nucleon branch note.\n")
    assert read(repo, "Engine/NucleonThing.h").startswith("#ifndef NUCLEON_ENGINE_NUCLEONTHING_H\n")

    after = snapshot(repo)
    touched = {"Engine/Feature.cpp", "README.md", "Engine/NatronThing.h", "Engine/NucleonThing.h"}
    for path, data in before.items():
        if path not in touched:
            assert after.get(path) == data, path
    assert set(after) - set(before) == {"Engine/NucleonThing.h"}


def test_dry_run_writes_nothing(repo):
    before = snapshot(repo)

    result = run(repo, "--dry-run")

    assert result.returncode == 0, result.stderr
    assert snapshot(repo) == before
    assert git(repo, "status", "--porcelain") == ""
    assert "word-title" in result.stdout
    assert "files whose content would change" in result.stdout
    assert "  Global/Macros.h\n" in result.stdout
    assert "  Engine/NatronThing.h -> Engine/NucleonThing.h\n" in result.stdout


def test_rule_file_globs_limit_a_rule():
    content, _ = rename.load_rules(HERE / "rules.toml")
    rule = next(r for r in content if r.name == "organization-name")
    assert rule.applies_to("Global/Macros.h")
    assert not rule.applies_to("Engine/Other.h")


def test_shipped_rules_and_allowlist_load():
    content, paths = rename.load_rules(HERE / "rules.toml")
    assert content and paths
    allow = rename.load_allowlist(HERE / "allowlist.txt")
    assert allow.skips("docs/decisions/x.md")
    assert allow.skips("libs/glog/README.Natron")
    assert not allow.skips("libs/OpenFX_extensions/ofxNatron.h")
    assert not allow.skips("libs/CMakeLists.txt")
    assert allow.skips("tools/rename/fixtures/Global/Macros.h")


def check(root, *args):
    return run(root, "--check", *args)


HELD = {
    "README.md": "https://natron.readthedocs.io/en/rb-2.6/",
    "Global/Macros.h": "https://discuss.pixls.us/c/software/natron",
}


BINARIES = ("Gui/Resources/Icons/nucleon/nucleonIcon.png", "Tests/fixtures/scene.nucz")


def hand_fix(root):
    for path, url in HELD.items():
        lines = read(root, path).splitlines(keepends=True)
        (root / path).write_text("".join(l for l in lines if url not in l))
    for path in BINARIES:
        data = (root / path).read_bytes()
        (root / path).write_bytes(
            data.replace(b"natron", b"nucleon").replace(b"Natron", b"Nucleon").replace(b"fr.inria", b"io.github")
        )


def test_check_fails_on_unrenamed_tree(repo):
    result = check(repo)
    assert result.returncode == 1
    assert "Engine/NatronThing.h:1: #ifndef NATRON_ENGINE_NATRONTHING_H" in result.stdout
    assert "Engine/NatronThing.h: file name" in result.stdout
    assert "Gui/Resources/PyPlugs/ZMask.py:" in result.stdout
    assert "fr.inria" in result.stdout
    assert "rename.py --changed-since origin/main" in result.stderr
    assert "docs/decisions" not in result.stdout
    assert "libs/vendored" not in result.stdout
    assert "Tests/fixtures/raw/natron-sample.dng: file name\n" in result.stdout
    assert "Tests/fixtures/raw/natron-sample.dng:1" not in result.stdout


def test_check_reports_held_lines_and_passes_once_they_are_fixed(repo):
    assert run(repo).returncode == 0

    result = check(repo)
    assert result.returncode == 1
    hits = result.stdout.splitlines()
    assert len(hits) == len(HELD) + len(BINARIES), result.stdout
    for path, url in HELD.items():
        assert any(h.startswith(f"{path}:") and url in h for h in hits), result.stdout
    for path in BINARIES:
        assert f"{path}: binary content" in hits, result.stdout

    hand_fix(repo)
    result = check(repo)
    assert result.returncode == 0, result.stdout
    assert result.stdout == ""


def test_check_fails_again_on_a_new_natron_line(repo):
    assert run(repo).returncode == 0
    hand_fix(repo)
    user = repo / "Engine/User.cpp"
    user.write_text(user.read_text() + "// Natron leftover\n")

    result = check(repo)
    assert result.returncode == 1
    assert result.stdout == "Engine/User.cpp:4: // Natron leftover\n"


def test_check_given_paths_scans_only_those(repo):
    assert run(repo).returncode == 0
    (repo / "Engine/User.cpp").write_text("// natron\n")

    assert check(repo, str(repo / "Engine/NucleonThing.h")).returncode == 0
    result = check(repo, "Engine")
    assert result.returncode == 1
    assert result.stdout == "Engine/User.cpp:1: // natron\n"
    assert check(repo, str(repo / "docs/decisions")).returncode == 0


def test_check_staged_scans_staged_content_only(repo):
    assert run(repo).returncode == 0
    hand_fix(repo)
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "renamed")

    assert run(repo, "--staged").returncode == 0

    (repo / "Engine/Fresh.cpp").write_text('#include "NatronFresh.h"\n')
    (repo / "README.md").write_text("fr.inria.Unstaged\n")
    git(repo, "add", "Engine/Fresh.cpp")
    result = run(repo, "--staged")
    assert result.returncode == 1
    assert result.stdout == 'Engine/Fresh.cpp:1: #include "NatronFresh.h"\n'

    (repo / "Engine/Fresh.cpp").write_text("// clean in the work tree only\n")
    assert run(repo, "--staged").returncode == 1
    git(repo, "add", "Engine/Fresh.cpp")
    assert run(repo, "--staged").returncode == 0


def test_check_writes_nothing(repo):
    before = snapshot(repo)
    assert check(repo).returncode == 1
    assert snapshot(repo) == before
    assert git(repo, "status", "--porcelain") == ""


def rewrite(text, path="Engine/X.cpp"):
    from collections import Counter

    content, _ = rename.load_rules(HERE / "rules.toml")
    allow = rename.load_allowlist(HERE / "allowlist.txt")
    rules = [r for r in content if r.applies_to(path)]
    return rename.rewrite_text(text, rules, allow.shields(), Counter())


def test_quoted_inria_becomes_the_settings_organisation():
    assert rewrite('store = QSettings("INRIA", "Natron")\n') == 'store = QSettings("OpenNucleon", "Nucleon")\n'
    assert rewrite('os.path.join(home, ".config", \'INRIA\', "Natron.conf")\n') == (
        'os.path.join(home, ".config", \'OpenNucleon\', "Nucleon.conf")\n'
    )
    kept = " * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat\n"
    assert rewrite(kept) == kept


def test_distinctive_extensions_follow_any_file_name():
    assert rewrite('EXPECT_EQ(title, "title Live: live-session.ntpz @ 127.0.0.1");\n') == (
        'EXPECT_EQ(title, "title Live: live-session.nucz @ 127.0.0.1");\n'
    )
    assert rewrite('dir.filePath("Shot.ntpz.autosave")\n') == 'dir.filePath("Shot.nucz.autosave")\n'
    assert rewrite('"^RENDER_(\\\\d+)\\\\.ntpz$"\n') == '"^RENDER_(\\\\d+)\\\\.nucz$"\n'
    assert rewrite("  %1 /Users/Me/MyProject.ntpz\\n\n") == "  %1 /Users/Me/MyProject.nucz\\n\n"
    assert rewrite('const char kFileSuffix[] = ".ntc";\n') == 'const char kFileSuffix[] = ".nucc";\n'
    assert rewrite('snprintf(name, n, "%016llx.ntc", i);\n') == 'snprintf(name, n, "%016llx.nucc", i);\n'
    assert rewrite("export_preset(src, blur_default.nps)\n") == "export_preset(src, blur_default.nucp)\n"
    for kept in ("NodeToConnect ntc;\n", "ntc.input = gui;\n", "return ctx.nl + 1;\n", "x = foo.nl\n"):
        assert rewrite(kept) == kept


def test_extension_defines_need_an_ext_macro():
    assert rewrite('#define NATRON_LAYOUT_FILE_EXT "nl"\n', "Global/Macros.h") == (
        '#define NUCLEON_LAYOUT_FILE_EXT "nucl"\n'
    )
    for kept in ('#define kLocaleDutch "nl"\n', '#define PRESET_KIND "nps"\n', '#define COUNTER "ntc"\n'):
        assert rewrite(kept) == kept


def test_unforked_repos_stay_without_a_url_prefix():
    line = "# NatronGitHub/openfx with metadata suite additions, and NatronGitHub/openfx-gmic\n"
    assert rewrite(line) == line
    assert rewrite("see NatronGitHub/openfx-io\n") == "see opennucleon/openfx-io\n"


def shipped_hits(path, text):
    allow = rename.load_allowlist(HERE / "allowlist.txt")
    return rename.scan_text(path, text.encode(), allow)


def test_upstream_issue_and_commit_links_stay():
    for kept in (
        "// https://github.com/NatronGitHub/openfx-io/issues/24\n",
        "// fixes https://github.com/NatronGitHub/openfx-misc/issues/66\n",
        "// removed in https://github.com/NatronGitHub/openfx-io/commit/79ac6546e0a1\n",
        "// see https://github.com/NatronGitHub/openfx-arena/pull/12\n",
    ):
        assert rewrite(kept) == kept
        assert shipped_hits("Engine/X.cpp", kept) == []
    assert rewrite("[x](https://github.com/NatronGitHub/openfx-io/blob/master/LICENSE)\n") == (
        "[x](https://github.com/opennucleon/openfx-io/blob/master/LICENSE)\n"
    )


def test_unforked_test_and_submodule_repos_stay():
    for kept in (
        " *   - https://github.com/NatronGitHub/Natron-Tests/raw/master/TestReadMPEG1/input.mpg\n",
        "// https://raw.githubusercontent.com/NatronGitHub/Natron-Tests/master/TestImageBMP/input.bmp\n",
        "// See also TestImageSVGPremult in Natron-Tests github repository.\n",
        "\turl = https://github.com/NatronGitHub/tinydir\n",
    ):
        assert rewrite(kept) == kept
        assert shipped_hits("Engine/X.cpp", kept) == []


def test_old_inria_site_is_held_for_a_hand_edit():
    line = "[Natron](http://natron.inria.fr), but may be used with other\n"
    assert rewrite(line) == "[Nucleon](http://natron.inria.fr), but may be used with other\n"
    assert len(shipped_hits("README.md", rewrite(line))) == 1


def test_vendored_expat_is_skipped():
    allow = rename.load_allowlist(HERE / "allowlist.txt")
    assert allow.skips("HostSupport/expat-2.4.3/configure")
    assert allow.skips("HostSupport/expat-2.4.3/lib/xmlparse.c")
    assert not allow.skips("HostSupport/src/ofxhHost.cpp")


def test_collision_exit_code_differs_from_usage_errors(repo):
    assert rename.EXIT_COLLISION != 2
    assert run(repo, "--no-such-flag").returncode == 2


def write_zip(path, members, compression):
    import zipfile

    with zipfile.ZipFile(path, "w", compression) as archive:
        for name, data in members.items():
            archive.writestr(name, data)


def test_check_reports_binary_files_and_zip_members(repo):
    import zipfile

    assert run(repo).returncode == 0
    hand_fix(repo)
    bundle = repo / "Tests/fixtures/shot.nucz"
    write_zip(
        bundle,
        {
            "shot/mimetype": "application/vnd.natron.project+zip",
            "shot/manifest.yaml": "format: nucleon-bundle\n",
            "shot/project.yaml": "knob: NatronParamFormatChoice\n" * 50,
        },
        zipfile.ZIP_DEFLATED,
    )
    assert b"NatronParamFormatChoice" not in bundle.read_bytes()
    clean = repo / "Tests/fixtures/clean.nucz"
    write_zip(clean, {"clean/mimetype": "application/vnd.opennucleon.project+zip"}, zipfile.ZIP_STORED)
    (repo / "Gui/blob.bin").write_bytes(b"\0\1fr.inria.openfx.ReadOIIO\0")
    git(repo, "add", "-A")

    result = check(repo)

    assert result.returncode == 1
    assert result.stdout.splitlines() == [
        "Gui/blob.bin: binary content",
        "Tests/fixtures/shot.nucz: zip member shot/mimetype",
        "Tests/fixtures/shot.nucz: zip member shot/project.yaml",
    ]
    assert "need regenerating" in result.stderr


def add_tree(root, files):
    for path, text in files.items():
        (root / path).parent.mkdir(parents=True, exist_ok=True)
        (root / path).write_text(text)


def test_changed_since_moves_renamed_directories_whole(repo):
    add_tree(repo, {
        "Tests/natronTest/CMakeLists.txt": "add_library(natronTest PluginList.cpp)\n",
        "Tests/natronTest/PluginList.cpp": '#include "NatronTestIDs.h"\n',
        "Tests/natronTest/NatronTestIDs.h": "#define NATRON_TEST_ID 1\n",
        "Tests/other/CMakeLists.txt": "add_library(other other.cpp)\n",
        "Engine/NatronOther.h": "#define NATRON_OTHER 1\n",
        "Engine/NatronThing2.h": '#include "NatronOther.h"\n',
    })
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "more")
    base = git(repo, "rev-parse", "HEAD").strip()
    add_tree(repo, {
        "Docs.md": "Every directory has a CMakeLists.txt.\n",
        "Tests/CMakeLists.txt": "add_subdirectory(natronTest)\n",
        "Engine/Uses.cpp": '#include "NatronThing2.h"\n',
    })
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "branch work")

    result = run(repo, "--changed-since", base)
    assert result.returncode == 0, result.stderr

    assert not (repo / "Tests/natronTest").exists()
    assert sorted(p.name for p in (repo / "Tests/nucleonTest").iterdir()) == [
        "CMakeLists.txt", "NucleonTestIDs.h", "PluginList.cpp",
    ]
    assert read(repo, "Tests/nucleonTest/PluginList.cpp") == '#include "NucleonTestIDs.h"\n'
    assert read(repo, "Tests/CMakeLists.txt") == "add_subdirectory(nucleonTest)\n"
    assert (repo / "Engine/NucleonThing2.h").is_file()
    assert read(repo, "Engine/NucleonOther.h") == "#define NUCLEON_OTHER 1\n"
    assert read(repo, "Tests/other/CMakeLists.txt") == "add_library(other other.cpp)\n"
    assert (repo / "Engine/NatronThing.h").is_file()
    assert (repo / "Gui/Resources/Icons/natron/natronIcon.png").is_file()


def test_changed_since_moves_a_whole_directory_when_one_file_in_it_changed(repo):
    add_tree(repo, {
        "Tests/natronTest/a.cpp": "int a;\n",
        "Tests/natronTest/b.cpp": "int b;\n",
    })
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "more")
    base = git(repo, "rev-parse", "HEAD").strip()
    (repo / "Tests/natronTest/a.cpp").write_text("int a = 1;\n")
    git(repo, "commit", "-q", "-am", "edit")

    assert run(repo, "--changed-since", base).returncode == 0

    assert sorted(p.name for p in (repo / "Tests/nucleonTest").iterdir()) == ["a.cpp", "b.cpp"]
    assert not (repo / "Tests/natronTest").exists()


def test_changed_since_includes_staged_and_unstaged_edits(repo):
    base = git(repo, "rev-parse", "HEAD").strip()
    (repo / "Engine/Staged.cpp").write_text("// Natron staged\n")
    git(repo, "add", "Engine/Staged.cpp")
    user = repo / "Engine/User.cpp"
    user.write_text(user.read_text() + "// Natron unstaged\n")

    result = run(repo, "--changed-since", base)
    assert result.returncode == 0, result.stderr

    assert read(repo, "Engine/Staged.cpp") == "// Nucleon staged\n"
    assert read(repo, "Engine/User.cpp").endswith("// Nucleon unstaged\n")
    assert (repo / "Engine/NucleonThing.h").is_file()
    assert read(repo, "README.md").startswith("# Natron\n")


def test_binary_allowlist_accepts_content_but_not_names(repo, tmp_path):
    assert run(repo).returncode == 0
    hand_fix(repo)
    (repo / "Tests/fixtures/ai").mkdir(parents=True)
    (repo / "Tests/fixtures/ai/model.onnx").write_bytes(b"\0producer Natron tools\0")
    (repo / "Tests/fixtures/ai/natron.onnx").write_bytes(b"\0\1")
    (repo / "Tests/fixtures/ai/notes.txt").write_text("Natron notes\n")
    git(repo, "add", "-A")
    allowlist = tmp_path / "allow.txt"
    allowlist.write_text((HERE / "allowlist.txt").read_text() + "binary Tests/fixtures/ai/*\n")

    result = check(repo, "--allowlist", str(allowlist))

    assert result.returncode == 1
    assert result.stdout.splitlines() == [
        "Tests/fixtures/ai/natron.onnx: file name",
        "Tests/fixtures/ai/notes.txt:1: Natron notes",
    ]


def test_shipped_allowlist_accepts_generated_model_metadata():
    allow = rename.load_allowlist(HERE / "allowlist.txt")
    data = b"\0\1Natron tools/ai/make-test-models.py\0"
    assert rename.scan_text("Tests/fixtures/ai/identity.onnx", data, allow) == []
    assert rename.scan_text("Tests/fixtures/read-time-offset.nucz", data, allow) != []
