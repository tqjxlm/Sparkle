"""Run clang-tidy (using .clang-tidy) over all first-party sources in a build's compile databases.

The compile database comes from a CMake configure, e.g.:

    python3 build.py --framework glfw --clangd

The configure also sets up the shader compiler's nested build (tools/shader_compiler) in the
shader_compiler subdirectory, whose compile database covers the tool's sources.

Usage:
    python3 dev/check_tidy.py                 # report violations, exit 1 if any
    python3 dev/check_tidy.py --build-dir DIR # use another compile database
"""

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

# unlike clang-format, majors are not interchangeable: each adds/changes checks
CLANG_TIDY_MAJOR = 22
CLANG_TIDY_PIP_SPEC = "clang-tidy==22.1.7"

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BUILD_DIR = os.path.join(REPO_ROOT, "build_system", "glfw", "output")

FIRST_PARTY_DIRS = ("libraries", "frameworks", "tests", "tools")

# the nested build of the shader compiler inside the build directory (cmake/ShaderCompiler.cmake)
SHADER_COMPILER_BUILD_DIR = "shader_compiler"


def find_clang_tidy():
    # prefer the pip package over PATH, which may hold another LLVM's clang-tidy
    try:
        import clang_tidy
        data_bin = os.path.join(os.path.dirname(clang_tidy.__file__), "data", "bin")
        exe = shutil.which("clang-tidy", path=data_bin)
    except ImportError:
        exe = None

    if not exe:
        exe = shutil.which("clang-tidy")
    if not exe:
        print(f"ERROR: clang-tidy not found. Install with: pip install {CLANG_TIDY_PIP_SPEC}")
        return None

    version_output = subprocess.check_output([exe, "--version"], text=True)
    match = re.search(r"version (\d+)", version_output)
    if not match or int(match.group(1)) != CLANG_TIDY_MAJOR:
        print(f"ERROR: clang-tidy major version must be {CLANG_TIDY_MAJOR}, "
              f"got: {version_output.strip()}")
        print(f"Install with: pip install {CLANG_TIDY_PIP_SPEC}")
        return None

    return exe


def first_party_files(build_dir):
    """Sorted (source, directory of the compile database that compiles it) pairs of every first-party source."""
    engine_db_path = os.path.join(build_dir, "compile_commands.json")
    if not os.path.exists(engine_db_path):
        print(f"ERROR: {engine_db_path} not found. "
              "Generate it with: python3 build.py --framework glfw --clangd")
        return None

    files = {}
    for db_dir in (build_dir, os.path.join(build_dir, SHADER_COMPILER_BUILD_DIR)):
        db_path = os.path.join(db_dir, "compile_commands.json")
        if not os.path.exists(db_path):
            continue

        with open(db_path) as db_file:
            entries = json.load(db_file)

        for entry in entries:
            rel = os.path.relpath(entry["file"], REPO_ROOT)
            if rel.startswith(FIRST_PARTY_DIRS):
                files[entry["file"]] = db_dir
    return sorted(files.items())


def compiler_args():
    if sys.platform != "darwin":
        return []

    sdk_path = subprocess.check_output(
        ["xcrun", "--show-sdk-path"], text=True).strip()
    return [
        "--extra-arg-before=-isysroot",
        f"--extra-arg-before={sdk_path}",
    ]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", default=DEFAULT_BUILD_DIR,
                        help="build directory containing compile_commands.json")
    args = parser.parse_args()

    clang_tidy = find_clang_tidy()
    if not clang_tidy:
        sys.exit(1)

    files = first_party_files(args.build_dir)
    if files is None:
        sys.exit(1)

    extra_args = compiler_args()

    def check(file_and_db_dir):
        file, db_dir = file_and_db_dir
        command = [clang_tidy, "-p", db_dir, "--quiet"] + extra_args + [file]
        result = subprocess.run(command,
                                capture_output=True, text=True)
        return file, result.returncode, result.stdout + result.stderr

    failures = 0
    with ThreadPoolExecutor(max_workers=os.cpu_count()) as executor:
        for file, returncode, output in executor.map(check, files):
            rel = os.path.relpath(file, REPO_ROOT)
            if returncode == 0:
                print(f"ok {rel}")
            else:
                failures += 1
                print(f"FAILED {rel}")
                print(output)

    if failures:
        print(f"\nclang-tidy check FAILED: {failures}/{len(files)} files")
        sys.exit(1)

    print(f"\nclang-tidy check passed ({len(files)} files).")


if __name__ == "__main__":
    main()
