#!/usr/bin/env python3
"""Mutation controls for the live aggregate ownership and ABI pair guards."""
from __future__ import annotations

from pathlib import Path
import shutil
import tempfile
import unittest

import check_aggregate_cpp_versions as checker
from cpp_abi_pairing import run_synthetic_pair
import source_clone


ROOT = Path(__file__).resolve().parents[1]


class AggregateVersions(unittest.TestCase):
    def copied_root(self) -> Path:
        directory = tempfile.TemporaryDirectory(prefix="pf-aggregate-versions-")
        self.addCleanup(directory.cleanup)
        root = Path(directory.name) / "repo"
        # source_clone.py excludes volatile bytecode and pytest cache names.
        source_clone.clone_source_tree(ROOT, root, extra_ignore=(
            "build*", ".git", "corpus", "*.so", "*.a", ".native-fx-introduced-*"))
        return root

    def test_current_tree(self) -> None:
        checker.check(ROOT)

    def test_epoch_mutation_rejects(self) -> None:
        root = self.copied_root()
        path = root / "include/pineforge/engine.hpp"
        path.write_text(path.read_text().replace("engine_script_run_v23", "engine_script_run_v0", 1))
        with self.assertRaises(ValueError):
            checker.check(root)

    def test_reopened_epoch_mutation_rejects(self) -> None:
        root = self.copied_root()
        path = root / "include/pineforge/engine.hpp"
        before = ("inline namespace engine_script_run_v23 {\n"
                  "// The fold broker_state_hash() is built on:")
        text = path.read_text()
        self.assertIn(before, text)
        path.write_text(text.replace(
            before, before.replace("engine_script_run_v23", "engine_script_run_v0"), 1))
        with self.assertRaisesRegex(ValueError, "the engine requires engine_script_run_v23"):
            checker.check(root)

    def test_stream_fold_mutation_rejects(self) -> None:
        root = self.copied_root()
        path = root / "src/engine_stream.cpp"
        path.write_text(path.read_text().replace(
            "integer(20); integer(broker_state_hash());",
            "if (false) { integer(20); integer(broker_state_hash()); }", 1))
        with self.assertRaises(ValueError):
            checker.check(root)

    def test_host_hash_seam_mutations_reject(self) -> None:
        # N5: the generic host seam of the broker-state fold. Each row breaks
        # one half of it: the projection's call, the default's forward, the
        # established marker, the public sink, the source host's use of it.
        for relative, before, after in (
            ("src/engine_state_hash.cpp",
             "    hash_host_extension(f);\n    return f.h;",
             "    hash_source_extension(f);\n    return f.h;"),
            ("src/engine_state_hash.cpp",
             "    hash_source_extension(sink);\n", "    sink.s(\"source:none\");\n"),
            ("src/engine_state_hash.cpp",
             "sink.s(\"source:none\");", "sink.s(\"host:none\");"),
            ("include/pineforge/native_host.hpp",
             "virtual void hash_host_extension(BrokerStateHashSink&) const;",
             "void hash_host_extension(BrokerStateHashSink&) const;"),
            ("include/pineforge/engine.hpp",
             "class BrokerStateHashSink {", "class BrokerStateHashSinkMoved {"),
            ("src/source/pine_state_hash.cpp",
             "void source::PineStrategyHost::hash_host_extension(",
             "void source::PineStrategyHost::hash_source_extension("),
            ("include/pineforge/source/pine_strategy_host.hpp",
             "void hash_source_extension(BrokerStateHashSink& sink) const final {",
             "void hash_source_extension(BrokerStateHashSink& sink) const override {"),
        ):
            with self.subTest(relative=relative, before=before):
                root = self.copied_root()
                path = root / relative
                text = path.read_text()
                self.assertIn(before, text)
                path.write_text(text.replace(before, after, 1))
                with self.assertRaises(ValueError):
                    checker.check(root)

    def test_real_link_accept_and_reject_pair(self) -> None:
        compiler = shutil.which("c++")
        self.assertIsNotNone(compiler)
        self.assertEqual(run_synthetic_pair(compiler), ["accept", "reject"])


if __name__ == "__main__":
    unittest.main()
