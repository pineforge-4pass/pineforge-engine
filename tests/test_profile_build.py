#!/usr/bin/env python3
"""A library compiled from counts is made of the counts of this build, or not at all.

A library of one function is built with cmake/PineForgeProfile.cmake. Without counts the
configure stops. With them the busy function gets the section name that GCC gives it from
counts alone, and the training program has to write the same report as before: a changed
one stops the build. Another compiler than GCC is refused.
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FILES = {
    "CMakeLists.txt": f"""cmake_minimum_required(VERSION 3.16)
project(profile CXX)
include("{ROOT.as_posix()}/cmake/PineForgeProfile.cmake")
add_library(small STATIC small.cpp)
pineforge_profile(small training.cpp)
""",
    "small.cpp": "int step(int x) { return x % 7 ? x + 3 : x / 2; }\n",
    "training.cpp": """#include <cstdio>
int step(int);
int main() {
    int x = 1;
    for (int i = 0; i < 1000000; ++i) x = step(x);
    std::printf("%d\\n", x);
}
""",
}


def main():
    ask = argparse.ArgumentParser()
    ask.add_argument("--cmake", required=True)
    ask.add_argument("--compiler", required=True)
    ask.add_argument("--compiler-id", required=True)
    ask.add_argument("--objdump", required=True)
    options = ask.parse_args()

    def ran(what, *argv, stops=None):
        done = subprocess.run([str(word) for word in argv], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if stops is None and done.returncode:
            sys.exit(f"FAIL: {what} ended with {done.returncode}\n{done.stdout}")
        if stops is not None and (not done.returncode or stops not in done.stdout):
            sys.exit(f"FAIL: {what} doesn't stop with '{stops}'\n{done.stdout}")
        return done.stdout

    with tempfile.TemporaryDirectory() as folder:
        for name, text in FILES.items():
            Path(folder, name).write_text(text)
        build = Path(folder, "build")
        configure = [options.cmake, "-S", folder, "-B", build, "-DCMAKE_BUILD_TYPE=Release",
                     f"-DCMAKE_CXX_COMPILER={options.compiler}"]
        train = [options.cmake, "--build", build, "--target", "pineforge_profile"]
        if options.compiler_id != "GNU":
            ran("counting with another compiler", *configure, "-DPINEFORGE_PROFILE=count", stops="needs GCC")
            print("PASS")
            return
        ran("a build without counts", *configure, "-DPINEFORGE_PROFILE=use", stops="No counts in")
        ran("the configure that counts", *configure, "-DPINEFORGE_PROFILE=count")
        ran("the training", *train)
        ran("the configure that uses the counts", *configure, "-DPINEFORGE_PROFILE=use")
        ran("the second training", *train)
        if ".text.hot" not in ran("objdump", options.objdump, "-h", build / "libsmall.a"):
            sys.exit("FAIL: the library is compiled as without counts")
        Path(build, "profile", "small", "reports.txt").write_text("another report\n")
        ran("a changed report", *train, stops="have to be the same")
    print("PASS")


if __name__ == "__main__":
    main()
