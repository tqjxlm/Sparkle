"""Tests for the clang-tidy validation gate."""

import importlib.util
import json
import os
import sys
import tempfile
import unittest
from unittest.mock import patch

PROJECT_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SPEC = importlib.util.spec_from_file_location(
    "check_tidy", os.path.join(PROJECT_ROOT, "dev", "check_tidy.py"))
check_tidy = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = check_tidy
SPEC.loader.exec_module(check_tidy)


class CompilerArgsTest(unittest.TestCase):

    @patch.object(check_tidy.sys, "platform", "darwin")
    @patch("subprocess.check_output", return_value="/Xcode/MacOSX.sdk\n")
    def test_macos_supplies_the_sdk_to_the_pip_clang(self, check_output):
        self.assertEqual(check_tidy.compiler_args(), [
            "--extra-arg-before=-isysroot",
            "--extra-arg-before=/Xcode/MacOSX.sdk",
        ])
        check_output.assert_called_once_with(
            ["xcrun", "--show-sdk-path"], text=True)

    @patch.object(check_tidy.sys, "platform", "linux")
    def test_other_platforms_need_no_compiler_args(self):
        self.assertEqual(check_tidy.compiler_args(), [])


def source(rel_path):
    return os.path.join(check_tidy.REPO_ROOT, rel_path)


def write_database(db_dir, rel_paths):
    os.makedirs(db_dir, exist_ok=True)
    with open(os.path.join(db_dir, "compile_commands.json"), "w") as db_file:
        json.dump([{"directory": db_dir, "file": source(rel_path), "command": "c++ -c"} for rel_path in rel_paths],
                  db_file)


class FirstPartyFilesTest(unittest.TestCase):

    def setUp(self):
        temp_dir = tempfile.TemporaryDirectory()
        self.addCleanup(temp_dir.cleanup)
        self.build_dir = temp_dir.name
        self.shader_compiler_dir = os.path.join(self.build_dir, "shader_compiler")
        write_database(self.build_dir, ["libraries/source/a.cpp", "thirdparty/imgui/imgui.cpp"])

    def test_each_source_pairs_with_the_database_that_compiles_it(self):
        write_database(self.shader_compiler_dir, ["tools/shader_compiler/main.cpp"])
        self.assertEqual(check_tidy.first_party_files(self.build_dir), [
            (source("libraries/source/a.cpp"), self.build_dir),
            (source("tools/shader_compiler/main.cpp"), self.shader_compiler_dir),
        ])

    def test_the_shader_compiler_database_is_optional(self):
        self.assertEqual(check_tidy.first_party_files(self.build_dir), [
            (source("libraries/source/a.cpp"), self.build_dir),
        ])

    def test_the_engine_database_is_required(self):
        with patch("builtins.print"):
            self.assertIsNone(check_tidy.first_party_files(self.shader_compiler_dir))


if __name__ == "__main__":
    unittest.main()
