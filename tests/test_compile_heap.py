"""The C++ compiler in a small container: docker/compile_heap.cpp stands in front of its programs and puts into files
what they need beyond a limit, and docker/entrypoint.sh takes that way where files lie on a disk.

The build names its library in TEST_COMPILE_HEAP. The first rows run the real g++ with it. The last ones only look at
how the script calls a stub.
"""
import json
import os
import resource
import subprocess
import sys

import pytest

from test_entrypoint_build_only import assert_full_control, Box, shows_a_container


LIBRARY = os.environ["TEST_COMPILE_HEAP"]
MIB = 1 << 20
LIMIT = 32 * MIB
# The compiler needs several times the limit for these headers alone.
SOURCE = """#include <filesystem>
#include <functional>
#include <future>
#include <iostream>
#include <map>
#include <random>
#include <regex>
#include <unordered_map>
#include <vector>

extern "C" int letters(const char* text) {
    std::map<char, std::vector<int>> places;
    for (int i = 0; text[i]; ++i) places[text[i]].push_back(i);
    for (const auto& [letter, where] : places) std::cout << letter << ' ' << where.size() << '\\n';
    return static_cast<int>(places.size());
}
"""


def compiled(folder, *words, **more):
    """The bytes of the library that the real g++ writes."""
    folder.mkdir()
    (folder / "one.cpp").write_text(SOURCE)
    result = subprocess.run(["g++", "-std=c++17", "-O2", "-fPIC", "-shared", *words, "one.cpp", "-o", "one.so"],
                            cwd=folder, env={**os.environ, "TMPDIR": str(folder)}, capture_output=True, text=True,
                            check=False, **more)
    assert result.returncode == 0, result.stderr
    return (folder / "one.so").read_bytes()


def in_files(log):
    """The words of docker/entrypoint.sh with a smaller limit, and a file for what each program tells."""
    return ["--param", "ggc-min-expand=100", "--param", "ggc-min-heapsize=16777216", "-wrapper",
            f"env,LD_PRELOAD={LIBRARY},PINEFORGE_COMPILE_HEAP_BYTES={LIMIT},PINEFORGE_COMPILE_HEAP_LOG={log}"]


def told_by(program, log):
    return next(row for row in map(json.loads, log.read_text().splitlines()) if row["program"] == program)


def test_the_library_is_the_same_byte_for_byte(tmp_path):
    log = tmp_path / "log"
    assert compiled(tmp_path / "files", *in_files(log)) == compiled(tmp_path / "plain")
    told = told_by("cc1plus", log)
    assert told["moved_bytes"] > LIMIT and not told["gave_up"], told


def test_a_block_larger_than_the_limit_goes_into_a_file(tmp_path):
    # One block of 100 MiB, with the numbers 0 to 255 a hundred times at the beginning of its pages.
    program = "block = bytearray(100 << 20); block[::4096] = bytes(range(256)) * 100; print(block.count(255))"
    log = tmp_path / "log"
    result = subprocess.run([sys.executable, "-S", "-c", program], capture_output=True, text=True, check=False, env={
        **os.environ, "TMPDIR": str(tmp_path), "LD_PRELOAD": LIBRARY, "PINEFORGE_COMPILE_HEAP_BYTES": str(LIMIT),
        "PINEFORGE_COMPILE_HEAP_LOG": str(log)})
    assert (result.returncode, result.stdout) == (0, "100\n"), result.stderr
    told = json.loads(log.read_text())
    assert told["moved_bytes"] >= 100 * MIB and not told["gave_up"], told


def test_a_disk_that_gets_full_ends_no_compile(tmp_path):
    # The heap goes into files of 4 MiB each. Here the system lets no file become as large, so nothing can go.
    def small_files():
        resource.setrlimit(resource.RLIMIT_FSIZE, (3 * MIB, 3 * MIB))

    log = tmp_path / "log"
    assert (compiled(tmp_path / "files", *in_files(log), preexec_fn=small_files)
            == compiled(tmp_path / "plain", preexec_fn=small_files))
    told = told_by("cc1plus", log)
    assert told["moved_bytes"] == 0 and told["gave_up"], told


@pytest.mark.parametrize("room,setting,answer", [
    (1, {}, "files\n"), (1 << 62, {}, ""), (1, {"PINEFORGE_WORK_FILES": "memory"}, ""),
], ids=["a-disk", "a-disk-without-the-room", "files-in-memory"])
def test_it_answers_whether_a_disk_has_the_room(tmp_path, room, setting, answer):
    result = subprocess.run(["env", "true"], env={**os.environ, "TMPDIR": str(tmp_path), "LD_PRELOAD": LIBRARY,
                                                  "PINEFORGE_COMPILE_HEAP_ASK": str(room), **setting},
                            capture_output=True, text=True, check=False)
    assert (result.stdout, result.stderr) == (answer, "")


@pytest.mark.parametrize("guard", [{}, {"PINEFORGE_COMPILE_WALL_MS": "9007199254740990"}], ids=["plain", "guarded"])
@pytest.mark.parametrize("size,setting,files,said", [
    (256 * MIB, {}, True, "into files, which takes longer"), (1024 * MIB - 1, {}, True, None),
    (1024 * MIB, {}, True, None), (64 * 1024 * MIB, {}, True, None),
    (256 * MIB, {"PINEFORGE_HEAP_FILES": "off"}, False, "takes about 552 MiB"),
    (1024 * MIB, {"PINEFORGE_HEAP_FILES": "off"}, False, None),
    (256 * MIB, {"PINEFORGE_COMPILE_AS_BYTES": str(1 << 40)}, False, "takes about 552 MiB"),
    (2048 * MIB, {"PINEFORGE_COMPILE_AS_BYTES": str(1 << 40)}, False, None),
    ("max", {}, False, None), (9223372036854771712, {}, False, None),
], ids=["256-MiB", "less-than-1-GiB", "1-GiB", "64-GiB", "no-files", "1-GiB-no-files", "a-limit-for-the-compiler",
        "2-GiB-a-limit-for-the-compiler", "no-limit", "older-no-limit"])
def test_the_script_takes_files_where_they_lie_on_a_disk(tmp_path, size, setting, files, said, guard):
    box = Box(tmp_path)
    shows_a_container(box)
    library = box.prefix / "lib/libpineforge_compile_heap.so"
    library.symlink_to(LIBRARY)
    result = assert_full_control(box, {"STUB_NEWER": str(size), **setting, **guard})
    told = [line for line in result.stderr.decode().splitlines() if "MiB" in line]
    assert len(told) == (said is not None) and all(said in line for line in told), told
    small = size != "max" and size < 1024 * MIB
    words = (["--param", "ggc-min-expand=100", "--param", "ggc-min-heapsize=16777216", "-wrapper",
              f"env,LD_PRELOAD={library},PINEFORGE_COMPILE_HEAP_BYTES={size // (8 if small else 4)}"] if files else
             ["--param", "ggc-min-expand=5", "--param", "ggc-min-heapsize=8192"] if small else [])
    arguments = box.compiled.read_text().splitlines()
    assert arguments[4:6 + len(words)] == ["-shared", *words, f"-I{box.prefix}/include"]
