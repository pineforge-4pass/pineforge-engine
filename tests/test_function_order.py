#!/usr/bin/env python3
"""A function list that no longer fits the library may cost speed, never a build.

A library of three functions is built with cmake/PineForgeFunctionOrder.cmake. Its
list names the third function twice, under two versions that its namespace had before,
one that doesn't exist, and the first; the second is missing from it, and one line is
no name at all. A busy function's section has another name: the first is busy in the
library and not in the list, the third in the list and not in the library. The library
has to build and the program that links it has to give the right number. Where the step
is at work (GCC for x86-64), the build says that it found two of the four names, and
the third stands in front of the first with nothing between them.
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FILES = {
    "CMakeLists.txt": f"""cmake_minimum_required(VERSION 3.16)
project(order CXX)
include("{ROOT.as_posix()}/cmake/PineForgeFunctionOrder.cmake")
add_library(small STATIC small.cpp)
pineforge_function_order("${{CMAKE_CURRENT_SOURCE_DIR}}/order.txt" small)
add_executable(host host.cpp)
target_link_libraries(host PRIVATE small)
""",
    "small.cpp": """__attribute__((hot)) int first(int x) { return x + 1; }
int second(int x) { return x * 10; }
namespace kit { inline namespace kit_v10 { int third(int x) { return x * 100; } } }
""",
    "host.cpp": """int first(int);
int second(int);
namespace kit { inline namespace kit_v10 { int third(int); } }
int main(int count, char**) { return first(count) + second(count) + kit::third(count) == 112 ? 0 : 1; }
""",
    "order.txt": "# a comment\nhot._ZN3kit6kit_v95thirdEi\n_Z4gonei\nno name\nhot._ZN3kit6kit_v85thirdEi\n_Z5firsti\n",
}


def told(argv):
    done = subprocess.run([str(word) for word in argv], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if done.returncode:
        sys.exit(f"FAIL: {argv[0]} ended with {done.returncode}\n{done.stdout}")
    return done.stdout


def main():
    ask = argparse.ArgumentParser()
    ask.add_argument("--cmake", required=True)
    ask.add_argument("--compiler", required=True)
    ask.add_argument("--compiler-id", required=True)
    ask.add_argument("--processor", required=True)
    ask.add_argument("--nm", required=True)
    options = ask.parse_args()
    at_work = options.compiler_id == "GNU" and options.processor in ("x86_64", "AMD64", "amd64")
    with tempfile.TemporaryDirectory() as folder:
        for name, text in FILES.items():
            Path(folder, name).write_text(text)
        build = Path(folder, "build")
        told([options.cmake, "-S", folder, "-B", build, "-DCMAKE_BUILD_TYPE=Release",
              f"-DCMAKE_CXX_COMPILER={options.compiler}"])
        said = told([options.cmake, "--build", build])
        told([build / "host"])
        if at_work:
            if "2 of 4 listed functions are in libsmall" not in said:
                sys.exit(f"FAIL: the build doesn't say how many functions it found\n{said}")
            names = [line.split()[-1] for line in told([options.nm, "-n", "--defined-only", build / "host"]).splitlines()]
            if names[names.index("_ZN3kit7kit_v105thirdEi") + 1] != "_Z5firsti":
                sys.exit(f"FAIL: the functions stand as {' '.join(name for name in names if name.startswith('_Z'))}")
    print("PASS")


if __name__ == "__main__":
    main()
