#!/usr/bin/env python3
"""Check the installed manifest test's CTest rows without building the engine."""
from pathlib import Path
import re
import runpy
import unittest


ROOT = Path(__file__).resolve().parents[1]
PREFIX = "test_selected_admit_manifest"


class ManifestSlicesCover(unittest.TestCase):
    def test_manifest_slices_cover_identity_changes(self):
        cmake = ROOT / "tests/CMakeLists.txt"
        program = ROOT / f"tests/{PREFIX}.py"
        print(f"Manifest cover sources:\n{cmake}\n{program}", flush=True)
        for path in (cmake, program):
            resolved = path.resolve()
            if (resolved.name.endswith(".env")
                    or any(part in (".ssh", ".aws", ".codex") for part in resolved.parts)
                    or "/.config/zsh/keys/" in str(resolved) + "/"
                    or "/.config/pineforge/" in str(resolved) + "/"):
                raise ValueError(f"refusing protected path: {resolved}")

        code = re.sub(r"#[^\n]*", "", cmake.read_text(encoding="utf-8"))
        rows = re.findall(rf"\badd_test\(\s*NAME\s+({PREFIX}\w*)\s+COMMAND\s+([^)]+)\)", code)
        cover = f"{PREFIX}_slices_cover"
        names = [f"{PREFIX}_slice_{i}" for i in range(1, 4)]
        self.assertCountEqual([name for name, _ in rows], [*names, cover])
        commands = {name: command.split() for name, command in rows}
        python = ["${Python3_EXECUTABLE}", "-I", "-B"]
        self.assertEqual(commands[cover], [*python, "${PROJECT_SOURCE_DIR}/scripts/"
                                                   "test_selected_admit_manifest_split.py"])
        properties = re.findall(r"set_tests_properties\((.*?)\s+PROPERTIES\s+(.*?)\)", code, re.S)
        for name in (*names, cover):
            self.assertEqual([value.split() for tests, value in properties if name in tests.split()],
                             [["LABELS", '"selected_admit_helper;release-only"']], name)

        module = runpy.run_path(str(program))
        count = module["SLICE_COUNT"]
        self.assertEqual(len(names), count)
        plan = module["install_plan"]
        previous, weak, restore = plan(None)
        self.assertIsNone(previous)
        self.assertTrue(restore)
        self.assertEqual(len(weak) + 1, count)
        for i, name in enumerate(names, 1):
            self.assertEqual(commands[name], [
                *python, "${PROJECT_SOURCE_DIR}/tests/test_selected_admit_manifest.py",
                "--parent-build", "${CMAKE_BINARY_DIR}",
                "--work-dir", "${CMAKE_CURRENT_BINARY_DIR}/" + name,
                "--expected-stages", r'"[\"source\",\"selected\"]"', "--slice", f"{i}/{count}"])
            index = module["slice_index"](commands[name][-1])
            self.assertEqual(plan(index), (
                None if i == 1 else weak[i - 2][0],
                weak[i - 1:i], i == count))
        print(f"Manifest cover: {count} slices, {len(weak)} weak identities, "
              "one dirty-to-clean start and one restoration with both layouts", flush=True)


if __name__ == "__main__":
    unittest.main()
