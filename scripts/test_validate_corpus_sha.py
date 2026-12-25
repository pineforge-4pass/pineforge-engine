#!/usr/bin/env python3
"""Unit tests for corpus records; no engine parity oracle is used."""
from contextlib import ExitStack, redirect_stderr, redirect_stdout
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import validate_corpus_sha as validator
import write_corpus_file_digests as writer


class CorpusRecordsTests(unittest.TestCase):
    def setUp(self):
        resources = ExitStack()
        self.addCleanup(resources.close)
        self.root = Path(resources.enter_context(
            tempfile.TemporaryDirectory(prefix="corpus-records-")))
        git(self.root, "init", "-q")
        probe = self.root / "validation" / "sample"
        probe.mkdir(parents=True)
        (self.root / "data").mkdir()
        (self.root / "data" / "ohlcv_ETH-USDT-USDT_1m.csv").write_bytes(
            b"timestamp,open,high,low,close,volume\n0,1,1,1,1,1\n")
        for filename in validator.ARTIFACT_FILES.values():
            (probe / filename).write_bytes(b"recorded bytes\n")
        self.write_records()
        self.rewrite_file_digests()

    def rewrite_file_digests(self):
        git(self.root, "add", "--all")
        git(self.root, "commit", "-q", "-m", "Record corpus records fixture")
        output = io.StringIO()
        with redirect_stdout(output), redirect_stderr(output):
            code = writer.main(["--corpus", str(self.root)])
        self.assertEqual(code, 0, output.getvalue())
        # Only the first refresh introduces a new tracked file. Later refreshes
        # need not commit an identical manifest.
        git(self.root, "add", "--all")
        if git(self.root, "diff", "--cached", "--name-only"):
            git(self.root, "commit", "-q", "-m", "Record file digests")

    def write_records(self):
        probe = self.root / "validation" / "sample"
        digest = lambda path: hashlib.sha256(path.read_bytes()).hexdigest()
        self.manifest = {
            "kind": "pineforge-corpus-run-manifest",
            "schemaVersion": 2,
            "feedSha256": digest(
                self.root / "data" / "ohlcv_ETH-USDT-USDT_1m.csv"),
            "tapes": {"validation/sample": digest(probe / "engine_trades.csv")},
        }
        self.owned = {
            "schema_version": "pineforge-owned-corpus-manifest-v1",
            "entries": [{
                "corpus_id": "sample",
                "artifacts": {key: digest(probe / filename)
                              for key, filename in validator.ARTIFACT_FILES.items()},
            }],
        }
        self.save()

    def save(self):
        (self.root / "run_manifest.json").write_text(json.dumps(self.manifest))
        (self.root / "owned_strategies.json").write_text(json.dumps(self.owned))

    def test_records_bind_each_artifact_and_feed_to_bytes(self):
        self.assertEqual(validator.check_records(self.root), [])
        for filename in (*validator.ARTIFACT_FILES.values(),
                         "../../data/ohlcv_ETH-USDT-USDT_1m.csv"):
            with self.subTest(filename=filename):
                path = self.root / "validation" / "sample" / filename
                previous = path.read_bytes()
                path.write_bytes(previous + b"x")
                self.rewrite_file_digests()
                errors = validator.check_records(self.root)
                self.assertTrue(errors)
                self.assertIn(path.resolve().name, "\n".join(errors))
                self.assertTrue(any(
                    error.startswith(f"records {path.resolve()}: sha256 ")
                    and "differs from recorded" in error for error in errors), errors)
                path.write_bytes(previous)
                self.rewrite_file_digests()

    def test_renamed_directory_reports_missing_and_unrecorded(self):
        (self.root / "validation" / "sample").rename(
            self.root / "validation" / "renamed")
        self.rewrite_file_digests()
        errors = "\n".join(validator.check_records(self.root))
        self.assertIn("validation/sample", errors)
        self.assertIn("validation/renamed", errors)
        self.assertIn(
            f"records {self.root / 'validation/sample'}: recorded probe directory is missing",
            errors)
        self.assertIn(
            f"records {self.root / 'validation/renamed'}: directory is unrecorded in run_manifest.json",
            errors)

    def test_empty_population_and_wrong_schemas_are_invalid(self):
        for kind in ("tapes", "kind", "schemaVersion"):
            previous = self.manifest[kind]
            self.manifest[kind] = {} if kind == "tapes" else "wrong"
            self.save()
            self.rewrite_file_digests()
            errors = validator.check_records(self.root)
            self.assertTrue(errors)
            reason = ("tapes must be a nonempty map" if kind == "tapes"
                      else f"unsupported {kind}")
            self.assertIn(f"records {self.root / 'run_manifest.json'}: {reason}", errors)
            self.manifest[kind] = previous
        self.owned["entries"] = []
        self.save()
        self.rewrite_file_digests()
        errors = validator.check_records(self.root)
        self.assertTrue(errors)
        self.assertIn(
            f"records {self.root / 'owned_strategies.json'}: entries must be a nonempty list",
            errors)

    def test_lfs_pointer_is_checked_against_materialized_bytes(self):
        feed = self.root / "data" / "ohlcv_ETH-USDT-USDT_1m.csv"
        oid = hashlib.sha256(feed.read_bytes()).hexdigest()
        pointer = (f"version https://git-lfs.github.com/spec/v1\n"
                   f"oid sha256:{oid}\nsize {feed.stat().st_size}\n").encode()
        self.assertIsNone(validator.lfs_problem(feed, pointer))
        self.assertIn(str(feed), validator.lfs_problem(
            feed, pointer.replace(oid.encode(), b"0" * 64)))
        feed.write_bytes(pointer)
        self.assertIn("materialized", validator.lfs_problem(feed, pointer))

    def test_subset_rejects_empty_duplicate_and_unknown_probes(self):
        path = self.root / "subset.txt"
        for text in ("# empty\n", "validation/sample\nvalidation/sample\n",
                     "validation/missing\n", "../sample\n"):
            with self.subTest(text=text):
                path.write_text(text)
                with self.assertRaises(ValueError):
                    validator.read_subset(path, {"validation/sample"})
        path.write_text("validation/sample # mechanism\n")
        self.assertEqual(validator.read_subset(
            path, {"validation/sample"}), ["validation/sample"])


class CorpusShardTests(unittest.TestCase):
    def test_shard_slice_uses_sorted_one_based_round_robin_slices(self):
        names = {
            "validation/zulu",
            "validation/alpha",
            "validation/echo",
            "validation/bravo",
            "validation/delta",
        }
        self.assertEqual(
            validator.shard_slice(names, 1, 3),
            ["validation/alpha", "validation/echo"],
        )
        self.assertEqual(
            validator.shard_slice(names, 2, 3),
            ["validation/bravo", "validation/zulu"],
        )
        self.assertEqual(
            validator.shard_slice(names, 3, 3),
            ["validation/delta"],
        )

    def test_shard_slice_partitions_every_count_through_twelve(self):
        names = {
            "validation/lima",
            "validation/alpha",
            "validation/kilo",
            "validation/bravo",
            "validation/hotel",
            "validation/echo",
            "validation/juliet",
            "validation/foxtrot",
            "validation/india",
            "validation/golf",
            "validation/charlie",
            "validation/delta",
        }
        for count in range(1, 13):
            with self.subTest(count=count):
                shards = [
                    validator.shard_slice(names, index, count)
                    for index in range(1, count + 1)
                ]
                flattened = [name for shard in shards for name in shard]
                self.assertEqual(set(flattened), names)
                self.assertEqual(len(flattened), len(names))
                self.assertTrue(all(shards))
                sizes = [len(shard) for shard in shards]
                self.assertLessEqual(max(sizes) - min(sizes), 1)

    def test_strategy_target_table_is_hand_written_and_collisions_refuse(self):
        expected = {
            "validation/a-b": "strategy_validation_a_b",
            "validation/a_b": "strategy_validation_a_b",
            "validation/period.name": "strategy_validation_period_name",
        }
        for name, target in expected.items():
            with self.subTest(name=name):
                self.assertEqual(validator.strategy_target(name), target)
        with self.assertRaisesRegex(ValueError, "probe target collision"):
            validator._strategy_targets({"validation/a-b", "validation/a_b"})


def git(root, *arguments):
    return subprocess.run(
        ["git", "-C", str(root), "-c", "user.name=Corpus tests",
         "-c", "user.email=corpus-tests@example.invalid",
         "-c", "commit.gpgsign=false", "-c", "core.hooksPath=/dev/null",
         *arguments], check=True, capture_output=True, text=True,
    ).stdout.strip()


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


class CorpusValidatorMainTests(unittest.TestCase):
    def setUp(self):
        resources = ExitStack()
        self.addCleanup(resources.close)
        self.directory = Path(resources.enter_context(
            tempfile.TemporaryDirectory(prefix="corpus-main-")))
        self.root = self.directory / "corpus"
        self.engine = self.directory / "engine"
        self.root.mkdir()
        self.engine.mkdir()
        git(self.root, "init", "-q")
        git(self.root, "lfs", "install", "--local", "--skip-smudge", "--skip-repo")
        feed = self.root / validator.FEED
        feed.parent.mkdir()
        feed.write_bytes(b"timestamp,open,high,low,close,volume\n0,1,1,1,1,1\n")
        (self.root / ".gitattributes").write_text(
            f"{validator.FEED} filter=lfs diff=lfs merge=lfs -text\n")
        (self.root / ".gitignore").write_text("untracked-*\n")
        self.lfs_files = [feed]
        self.owned_probe = self.root / "validation" / "sample"
        self.owned_probe.mkdir(parents=True)
        for filename in validator.ARTIFACT_FILES.values():
            (self.owned_probe / filename).write_bytes(b"recorded bytes\n")
        (self.owned_probe / "engine_trades.csv").write_text(
            "Trade #,Type,Signal\n1,Long,Entry\n")
        self.unowned_probe = self.root / "validation" / "additional"
        self.unowned_probe.mkdir()
        (self.unowned_probe / "generated.cpp").write_text("// additional strategy\n")
        (self.unowned_probe / "strategy.pine").write_text("// additional source\n")
        (self.unowned_probe / "engine_trades.csv").write_text(
            "Trade #,Type,Signal\n1,Long,Entry\n")
        (self.unowned_probe / "tv_trades.csv").write_bytes(b"additional export\n")
        self.manifest = {
            "kind": "pineforge-corpus-run-manifest",
            "schemaVersion": 2,
            "feedSha256": digest(feed),
            "tapes": {probe.relative_to(self.root).as_posix():
                      digest(probe / "engine_trades.csv")
                      for probe in (self.owned_probe, self.unowned_probe)},
        }
        self.owned = {
            "schema_version": "pineforge-owned-corpus-manifest-v1",
            "entries": [{
                "corpus_id": self.owned_probe.name,
                "artifacts": {key: digest(self.owned_probe / filename)
                              for key, filename in validator.ARTIFACT_FILES.items()},
            }],
        }
        (self.root / "run_manifest.json").write_text(json.dumps(self.manifest))
        (self.root / "owned_strategies.json").write_text(json.dumps(self.owned))
        self.commit("Record corpus fixture")
        self.rewrite_file_digests()

    def commit(self, message):
        git(self.root, "add", "--all")
        git(self.root, "commit", "-q", "-m", message)

    def rewrite_file_digests(self):
        output = io.StringIO()
        with redirect_stdout(output), redirect_stderr(output):
            code = writer.main(["--corpus", str(self.root)])
        self.assertEqual(code, 0, output.getvalue())
        self.commit("Record file digests")

    def file_digests(self):
        return json.loads((self.root / "file_digests.json").read_text())

    def save_file_digests(self, record):
        (self.root / "file_digests.json").write_text(json.dumps(record))
        self.commit("Change the file digest record")

    def count_fields(self, output):
        lines = [line for line in output.splitlines() if line.startswith("COUNT ")]
        self.assertEqual([line.split()[0] for line in lines], ["COUNT"], output)
        return {key: int(value) for key, value in
                (field.split("=", 1) for field in lines[0].split()[1:])}

    def invoke(self, *arguments, corpus=None):
        output = io.StringIO()
        with redirect_stdout(output), redirect_stderr(output):
            code = validator.main([
                "--corpus", str(corpus or self.root), "--engine", str(self.engine),
                *arguments,
            ])
        return code, output.getvalue()

    def assert_outcome(self, result, expected):
        code, output = result
        self.assertEqual(code, expected, output)
        self.assertEqual(
            [line for line in output.splitlines() if line.startswith("RESULT ")],
            [f"RESULT {('valid', 'invalid', 'error')[code]}"])
        self.assertNotIn("Traceback", output)
        if code:
            self.assertTrue(any(line.startswith("FINDING ")
                                for line in output.splitlines()), output)
        return output

    def make_build_engine(self):
        engine = self.directory / "build-engine"
        (engine / "scripts").mkdir(parents=True)
        (engine / "CMakeLists.txt").write_text("# fake engine\n")
        (engine / "scripts" / "derive_corpus_feeds.py").write_text(
            BuildAndProbePathTests.DERIVE)
        (engine / "scripts" / "run_strategy.py").write_text(
            BuildAndProbePathTests.RUN)
        (engine / "scripts" / "corpus_parity_subset.txt").write_text(
            "validation/additional\nvalidation/sample\n")
        git(engine, "init", "-q")
        git(engine, "add", "--all")
        git(engine, "commit", "-q", "-m", "Record build engine fixture")
        bin_directory = self.directory / "build-bin"
        bin_directory.mkdir()
        cmake = bin_directory / "cmake"
        cmake.write_text(
            BuildAndProbePathTests.FAKE_CMAKE.replace("{python}", sys.executable))
        cmake.chmod(0o755)
        target_log = self.directory / "cmake-targets"
        environment = {
            "PATH": f"{bin_directory}{os.pathsep}{os.environ['PATH']}",
            "FAKE_HEADER": "Trade #,Type,Signal",
            "FAKE_CMAKE_TARGET_LOG": str(target_log),
            "FAKE_PROBE_LOG": str(self.directory / "probe-log"),
        }
        return engine, environment, target_log

    def test_main_valid_shard_builds_only_its_hand_written_slice(self):
        engine, environment, target_log = self.make_build_engine()
        work = self.directory / "main-work"
        output = io.StringIO()
        with mock.patch.dict(os.environ, environment):
            with redirect_stdout(output), redirect_stderr(output):
                code = validator.main([
                    "--corpus", str(self.root), "--engine", str(engine),
                    "--work", str(work), "--jobs", "1", "--shard", "2/2",
                ])
        printed = self.assert_outcome((code, output.getvalue()), 0)
        self.assertIn("CPUS 1", printed)
        self.assertIn("SHARD 2/2 probes=1/2 selected=1/2", printed)
        self.assertEqual(target_log.read_text().splitlines(),
                         ["strategy_validation_sample"])
        self.assertEqual(
            (self.directory / "probe-log").read_text().splitlines(),
            ["sample"],
        )
        stages = [line.split()[1] for line in printed.splitlines()
                  if line.startswith("TIME ")]
        self.assertEqual(
            stages,
            ["census", "copy", "configure", "build", "derive", "probes", "total"],
        )
        time_lines = [line for line in printed.splitlines()
                      if line.startswith("TIME ")]
        self.assertTrue(all(
            len(fields := line.split()) == 3
            and fields[0] == "TIME"
            and fields[1]
            and fields[2].endswith("s")
            and float(fields[2][:-1]) >= 0
            for line in time_lines
        ))
        times = [float(line.split()[2][:-1]) for line in time_lines]
        self.assertEqual(times, sorted(times))

    def test_main_valid_first_shard_builds_only_its_hand_written_slice(self):
        engine, environment, target_log = self.make_build_engine()
        work = self.directory / "first-shard-work"
        output = io.StringIO()
        with mock.patch.dict(os.environ, environment):
            with redirect_stdout(output), redirect_stderr(output):
                code = validator.main([
                    "--corpus", str(self.root), "--engine", str(engine),
                    "--work", str(work), "--jobs", "1", "--shard", "1/2",
                ])
        printed = self.assert_outcome((code, output.getvalue()), 0)
        self.assertIn("CPUS 1", printed)
        self.assertIn("SHARD 1/2 probes=1/2 selected=1/2", printed)
        self.assertEqual(
            target_log.read_text().splitlines(),
            ["strategy_validation_additional"],
        )
        self.assertEqual(
            (self.directory / "probe-log").read_text().splitlines(),
            ["additional"],
        )

    def test_main_rejects_an_empty_shard(self):
        engine, environment, target_log = self.make_build_engine()
        work = self.directory / "empty-shard-work"
        output = io.StringIO()
        with mock.patch.dict(os.environ, environment):
            with redirect_stdout(output), redirect_stderr(output):
                code = validator.main([
                    "--corpus", str(self.root), "--engine", str(engine),
                    "--work", str(work), "--jobs", "1", "--shard", "3/3",
                ])
        printed = self.assert_outcome((code, output.getvalue()), 2)
        self.assertIn("--shard 3/3 has no probes", printed)
        self.assertFalse(target_log.exists())

    def test_shard_options_are_strict_and_records_only_refuses_them(self):
        malformed = {
            "0/2": "--shard must be I/N with no leading zeros",
            "01/2": "--shard must be I/N with no leading zeros",
            "1/02": "--shard must be I/N with no leading zeros",
            "2/1": "--shard index must be no greater than its count",
            "1/0": "--shard must be I/N with no leading zeros",
            "1/2/3": "--shard must be I/N with no leading zeros",
            "1 /2": "--shard must be I/N with no leading zeros",
        }
        for value, reason in malformed.items():
            with self.subTest(value=value):
                output = self.assert_outcome(self.invoke("--shard", value), 2)
                self.assertEqual(
                    [line for line in output.splitlines()
                     if line.startswith("FINDING ")],
                    [f"FINDING setup arguments: ValueError: {reason}"],
                )
                self.assertNotIn("CPUS ", output)
                self.assertNotIn("TIME ", output)
        output = self.assert_outcome(
            self.invoke("--records-only", "--shard", "1/2"), 2)
        self.assertEqual(
            [line for line in output.splitlines() if line.startswith("FINDING ")],
            ["FINDING setup arguments: ValueError: "
             "--records-only cannot be combined with --shard"],
        )
        self.assertNotIn("CPUS ", output)
        self.assertNotIn("TIME ", output)

    def test_records_only_valid_checkout(self):
        output = self.assert_outcome(self.invoke("--records-only"), 0)
        tracked = set(git(self.root, "ls-files", "-z").rstrip("\0").split("\0"))
        expected = {
            "tapes": len(self.manifest["tapes"]),
            "owned_entries": len(self.owned["entries"]),
            "owned_hashes": sum(len(entry["artifacts"]) for entry in self.owned["entries"]),
            "lfs_pointers": len(self.lfs_files),
            "feed": len(self.lfs_files),
            "tracked": len(tracked),
            "bound": len(tracked - {"file_digests.json"}),
        }
        self.assertIn("COUNT " + " ".join(f"{key}={value}"
                                         for key, value in expected.items()), output)
        self.assertEqual(self.count_fields(output), expected)
        self.assertIn("CLEAN corpus tree unchanged", output)
        self.assertNotIn("FINDING ", output)
        self.assertNotIn("CPUS ", output)
        self.assertNotIn("TIME ", output)

    def leave_the_price_file_out(self):
        """As the corpus does: neither the file nor its large-file rule is in Git, and Git ignores its place."""
        (self.root / ".gitattributes").unlink()
        ignore = self.root / ".gitignore"
        ignore.write_text(ignore.read_text() + f"/{validator.FEED}\n")
        git(self.root, "rm", "-q", "--cached", "--", validator.FEED)
        self.commit("Leave the price file out of Git")
        self.rewrite_file_digests()
        self.assertNotIn(validator.FEED, git(self.root, "ls-files").splitlines())
        return self.root / validator.FEED

    def findings(self, code):
        output = self.assert_outcome(self.invoke("--records-only"), code)
        return [line.removeprefix("FINDING ") for line in output.splitlines() if line.startswith("FINDING ")]

    def test_a_corpus_without_its_price_file_in_git_is_valid(self):
        feed = self.leave_the_price_file_out()
        self.assertEqual(self.file_digests()["files"][validator.FEED], digest(feed))
        output = self.assert_outcome(self.invoke("--records-only"), 0)
        counts = self.count_fields(output)
        self.assertEqual((counts["lfs_pointers"], counts["feed"]), (0, 1))
        self.assertEqual(counts["bound"], counts["tracked"])  # without the manifest, with the price file
        self.assertIn("CLEAN corpus tree unchanged", output)
        # A build copies the file from its place.
        engine, environment, _ = self.make_build_engine()
        output = io.StringIO()
        with mock.patch.dict(os.environ, environment), redirect_stdout(output), redirect_stderr(output):
            code = validator.main(["--corpus", str(self.root), "--engine", str(engine),
                                   "--work", str(self.directory / "without-the-file"), "--jobs", "1"])
        self.assert_outcome((code, output.getvalue()), 0)

    def test_without_the_price_file_the_check_says_how_to_fetch_it(self):
        feed = self.leave_the_price_file_out()
        feed.unlink()
        self.assertEqual(self.findings(1), [
            f"records {feed}: the prices are missing. In the corpus this fetches them: {validator.FETCH_FEED}",
            f"records {feed}: file is missing or is not a regular file"])

    def test_another_price_file_is_invalid(self):
        feed = self.leave_the_price_file_out()
        recorded = digest(feed)
        feed.write_bytes(feed.read_bytes() + b"x")
        problem = f"records {feed}: sha256 {digest(feed)} differs from recorded {recorded}"
        self.assertEqual(self.findings(1), [problem, problem])  # for each of the two records

    def test_two_sums_for_the_price_file_are_invalid(self):
        feed = self.leave_the_price_file_out()
        right, wrong = digest(feed), digest(self.unowned_probe / "tv_trades.csv")
        problem = f"records {feed}: sha256 {right} differs from recorded {wrong}"
        disagrees = (f"records {self.root / 'run_manifest.json'}: feedSha256 digest {{!r}} disagrees with "
                     f"{self.root / 'file_digests.json'}: files[{validator.FEED!r}]={{!r}}")
        manifest = self.root / "run_manifest.json"
        manifest.write_text(json.dumps({**self.manifest, "feedSha256": wrong}))
        self.commit("Change the sum of the run")
        self.rewrite_file_digests()
        self.assertEqual(self.findings(1), [problem, disagrees.format(wrong, right)])
        manifest.write_text(json.dumps(self.manifest))
        self.commit("Put the sum of the run back")
        self.rewrite_file_digests()
        record = self.file_digests()
        for entry, expected in ((wrong, [problem, disagrees.format(right, wrong)]),
                                (None, [disagrees.format(right, None)])):
            with self.subTest(entry=entry):
                del record["files"][validator.FEED]
                if entry:
                    record["files"][validator.FEED] = entry
                self.save_file_digests(record)
                self.assertEqual(self.findings(1), expected)
                record["files"][validator.FEED] = right

    def test_committed_prices_have_to_be_a_large_file_pointer(self):
        feed = self.leave_the_price_file_out()
        git(self.root, "add", "-f", "--", validator.FEED)
        git(self.root, "commit", "-q", "-m", "Commit the prices themselves")
        self.assertEqual(self.findings(1), [f"lfs {feed}: committed feed is not a Git-LFS pointer"])

    def test_unowned_tape_flipped_byte_is_invalid(self):
        self.assertNotIn(self.unowned_probe.name,
                         [entry["corpus_id"] for entry in self.owned["entries"]])
        path = self.unowned_probe / "engine_trades.csv"
        previous = path.read_bytes()
        path.write_bytes(bytes([previous[0] ^ 1]) + previous[1:])
        self.commit("Change an unowned tape byte")
        self.rewrite_file_digests()
        output = self.assert_outcome(self.invoke("--records-only"), 1)
        self.assertIn(str(path), output)
        self.assertIn("differs from recorded", output)

    def test_owned_artifact_flipped_byte_is_invalid(self):
        path = self.owned_probe / "strategy.pine"
        previous = path.read_bytes()
        path.write_bytes(bytes([previous[0] ^ 1]) + previous[1:])
        self.commit("Change an owned artifact byte")
        self.rewrite_file_digests()
        output = self.assert_outcome(self.invoke("--records-only"), 1)
        self.assertIn(str(path), output)
        self.assertIn("differs from recorded", output)

    def test_unowned_export_flipped_byte_is_invalid(self):
        self.assertNotIn(self.unowned_probe.name,
                         [entry["corpus_id"] for entry in self.owned["entries"]])
        path = self.unowned_probe / "tv_trades.csv"
        recorded_paths = {f"{name}/engine_trades.csv" for name in self.manifest["tapes"]}
        recorded_paths.update(
            f"validation/{entry['corpus_id']}/{filename}"
            for entry in self.owned["entries"] for filename in validator.ARTIFACT_FILES.values())
        self.assertNotIn(path.relative_to(self.root).as_posix(), recorded_paths)
        previous = path.read_bytes()
        path.write_bytes(bytes([previous[0] ^ 1]) + previous[1:])
        self.commit("Change an export outside the owned records")
        output = self.assert_outcome(self.invoke("--records-only"), 1)
        self.assertIn(str(path), output)
        self.assertIn("differs from recorded", output)

    def test_new_tracked_file_without_a_digest_is_invalid(self):
        path = self.root / "additional.txt"
        path.write_bytes(b"new tracked bytes\n")
        self.commit("Add a file without rewriting the manifest")
        output = self.assert_outcome(self.invoke("--records-only"), 1)
        self.assertIn(str(path), output)
        self.assertIn("tracked but unlisted", output)

    def test_listed_file_removed_from_repository_is_invalid_and_not_counted(self):
        path = self.unowned_probe / "tv_trades.csv"
        recorded = self.file_digests()["files"]
        relative = path.relative_to(self.root).as_posix()
        git(self.root, "rm", "--", relative)
        git(self.root, "commit", "-q", "-m", "Remove a listed file")
        output = self.assert_outcome(self.invoke("--records-only"), 1)
        self.assertIn(str(path), output)
        self.assertIn("listed but untracked", output)
        self.assertEqual(self.count_fields(output)["bound"],
                         len(set(recorded) - {relative}))

    def test_listed_path_that_was_never_tracked_is_invalid(self):
        source = self.unowned_probe / "tv_trades.csv"
        path = self.root / "untracked-never-recorded.txt"
        path.write_bytes(source.read_bytes())
        record = self.file_digests()
        record["files"][path.name] = record["files"][
            source.relative_to(self.root).as_posix()]
        self.save_file_digests(record)
        self.assertNotIn(path.name, git(self.root, "ls-files").splitlines())
        output = self.assert_outcome(self.invoke("--records-only"), 1)
        self.assertIn(str(path), output)
        self.assertIn("listed but untracked", output)

    def test_tape_digest_disagreement_names_both_records(self):
        name = self.unowned_probe.relative_to(self.root).as_posix()
        replacement = digest(self.unowned_probe / "tv_trades.csv")
        self.assertNotEqual(replacement, self.manifest["tapes"][name])
        self.manifest["tapes"][name] = replacement
        (self.root / "run_manifest.json").write_text(json.dumps(self.manifest))
        self.commit("Change only the tape record")
        self.rewrite_file_digests()
        output = self.assert_outcome(self.invoke("--records-only"), 1)
        self.assertTrue(any("run_manifest.json" in line
                            and "file_digests.json" in line
                            and f"{name}/engine_trades.csv" in line
                            for line in output.splitlines()), output)

    def test_owned_digest_disagreement_names_both_records(self):
        original = dict(self.owned["entries"][0]["artifacts"])
        replacement = digest(self.unowned_probe / "tv_trades.csv")
        for key, filename in validator.ARTIFACT_FILES.items():
            with self.subTest(artifact=key):
                source = self.owned_probe / filename
                self.assertNotEqual(replacement, original[key])
                self.owned["entries"][0]["artifacts"] = {**original, key: replacement}
                (self.root / "owned_strategies.json").write_text(json.dumps(self.owned))
                self.commit("Change only an owned artifact record")
                self.rewrite_file_digests()
                output = self.assert_outcome(self.invoke("--records-only"), 1)
                self.assertTrue(any("owned_strategies.json" in line
                                    and "file_digests.json" in line
                                    and source.relative_to(self.root).as_posix() in line
                                    for line in output.splitlines()), output)

    def test_feed_digest_disagreement_names_both_records(self):
        replacement = digest(self.unowned_probe / "tv_trades.csv")
        self.assertNotEqual(replacement, self.manifest["feedSha256"])
        self.manifest["feedSha256"] = replacement
        (self.root / "run_manifest.json").write_text(json.dumps(self.manifest))
        self.commit("Change only the feed record")
        self.rewrite_file_digests()
        output = self.assert_outcome(self.invoke("--records-only"), 1)
        self.assertTrue(any("run_manifest.json" in line
                            and "feedSha256" in line
                            and "file_digests.json" in line
                            and validator.FEED in line
                            for line in output.splitlines()), output)

    def test_missing_file_digest_manifest_is_invalid(self):
        path = self.root / "file_digests.json"
        git(self.root, "rm", "--", path.name)
        git(self.root, "commit", "-q", "-m", "Remove the digest manifest")
        output = self.assert_outcome(self.invoke("--records-only"), 1)
        self.assertIn(str(path), output)
        self.assertIn("missing", output)

    def test_ignored_untracked_manifest_is_invalid(self):
        path = self.root / "file_digests.json"
        git(self.root, "rm", "--cached", "--", path.name)
        ignore = self.root / ".gitignore"
        ignore.write_text(ignore.read_text() + path.name + "\n")
        self.commit("Leave the manifest ignored and untracked")
        with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            self.assertEqual(writer.main(["--corpus", str(self.root)]), 0)
        self.assertEqual(git(self.root, "status", "--porcelain"), "")
        output = self.assert_outcome(self.invoke("--records-only"), 1)
        self.assertTrue(any(str(path) in line and "must be tracked" in line
                            for line in output.splitlines()), output)

    def test_census_difference_lists_are_capped_per_kind(self):
        limit = 50
        old = {f"old-{index}.txt" for index in range(limit + len(self.manifest["tapes"]))}
        new = {name.replace("old-", "new-", 1) for name in old}
        for name in old:
            (self.root / name).write_bytes(b"census input\n")
        self.commit("Record the initial census population")
        self.rewrite_file_digests()
        git(self.root, "rm", "--", *sorted(old))
        for name in new:
            (self.root / name).write_bytes(b"census input\n")
        self.commit("Replace the census population without a manifest rewrite")
        output = self.assert_outcome(self.invoke("--records-only"), 1)
        for kind, paths in (("tracked but unlisted", new), ("listed but untracked", old)):
            with self.subTest(kind=kind):
                lines = [line for line in output.splitlines() if kind in line]
                summary = [line for line in lines if ": and " in line]
                self.assertEqual(
                    summary,
                    [f"FINDING records {self.root / 'file_digests.json'}: "
                     f"{kind}: and {len(paths) - limit} more"])
                listed = [line for line in lines if line not in summary]
                self.assertEqual(len(listed), limit)
                for name, line in zip(sorted(paths)[:limit], listed):
                    self.assertIn(str(self.root / name), line)

    def test_tracked_executable_is_invalid_even_with_unchanged_bytes(self):
        path = self.unowned_probe / "tv_trades.csv"
        path.chmod(0o755)
        self.commit("Make a recorded file executable")
        mode = git(self.root, "ls-files", "--stage", "--",
                   path.relative_to(self.root).as_posix()).split()[0]
        output = self.assert_outcome(self.invoke("--records-only"), 1)
        self.assertTrue(any(str(path) in line and mode in line
                            and "executable" in line
                            for line in output.splitlines()), output)

    def test_file_manifest_schema_and_population_are_required(self):
        original = self.file_digests()
        for field, value in (("schema_version", "unsupported"),
                             ("files", {}), ("files", []), ("files", None)):
            with self.subTest(field=field, value=value):
                record = dict(original)
                record[field] = value
                self.save_file_digests(record)
                output = self.assert_outcome(self.invoke("--records-only"), 1)
                reason = ("unsupported schema_version" if field == "schema_version"
                          else "files must be a nonempty object")
                self.assertIn(f"FINDING records {self.root / 'file_digests.json'}: {reason}",
                              output)

    def test_file_manifest_rejects_duplicate_keys_and_nonobjects(self):
        path = self.root / "file_digests.json"
        record = self.file_digests()
        for content, reason in (
                (json.dumps([]), "JSON object"),
                ('{"files": {}, "files": {}}', "duplicate JSON key")):
            with self.subTest(reason=reason):
                path.write_text(content)
                self.commit("Record malformed file manifest")
                output = self.assert_outcome(self.invoke("--records-only"), 1)
                self.assertTrue(any(str(path) in line and reason in line
                                    for line in output.splitlines()), output)
        self.save_file_digests(record)

    def test_file_manifest_paths_must_be_normalized_and_cannot_name_itself(self):
        original = self.file_digests()
        expected = next(iter(original["files"].values()))
        for name in ("", ".", "..", "/absolute", "./relative", "a//b",
                     "a/../b", "a/", "with space.txt", "file_digests.json"):
            with self.subTest(name=name):
                record = {**original, "files": {**original["files"], name: expected}}
                self.save_file_digests(record)
                output = self.assert_outcome(self.invoke("--records-only"), 1)
                self.assertTrue(any("file_digests.json" in line
                                    and repr(name) in line and "unusable file path" in line
                                    for line in output.splitlines()), output)

    def test_malformed_digest_is_invalid_and_not_counted_as_bound(self):
        original = self.file_digests()
        name = (self.unowned_probe / "tv_trades.csv").relative_to(self.root).as_posix()
        expected = original["files"][name]
        for value in ("A" + expected[1:], expected[:-1], None):
            with self.subTest(value=value):
                record = {**original, "files": {**original["files"], name: value}}
                self.save_file_digests(record)
                output = self.assert_outcome(self.invoke("--records-only"), 1)
                self.assertIn(str(self.root / name), output)
                self.assertIn("malformed", output)
                self.assertEqual(self.count_fields(output)["bound"],
                                 len(set(original["files"]) - {name}))

    def test_work_is_required_for_builds(self):
        output = self.assert_outcome(self.invoke(), 2)
        self.assertIn("--work is required", output)

    def test_work_inside_either_tree_is_refused(self):
        for tree in (self.root, self.engine):
            with self.subTest(tree=tree.name):
                output = self.assert_outcome(self.invoke("--work", str(tree / "work")), 2)
                self.assertIn("--work must be outside", output)

    def test_jobs_outside_worker_limit_are_errors(self):
        for jobs in (0, 9):
            with self.subTest(jobs=jobs):
                output = self.assert_outcome(
                    self.invoke("--records-only", "--jobs", str(jobs)), 2)
                self.assertIn("--jobs must be between 1 and 8", output)

    def test_corpus_must_be_a_git_checkout(self):
        plain = self.directory / "plain-corpus"
        plain.mkdir()
        output = self.assert_outcome(self.invoke("--records-only", corpus=plain), 2)
        self.assertIn("FINDING setup", output)

    def test_checkout_dirty_before_validation_is_an_error(self):
        path = self.owned_probe / "README.md"
        original = self.directory / "original-readme"
        original.write_bytes(path.read_bytes())
        path.write_bytes(original.read_bytes() + b"dirty\n")
        output = self.assert_outcome(self.invoke_status_fault(path, original), 2)
        self.assertIn("FINDING clean ", output)
        self.assertIn("dirty before validation", output)
        self.assertNotIn("dirty after validation", output)
        self.assertIn(path.relative_to(self.root).as_posix(), output)
        self.assertEqual(path.read_bytes(), original.read_bytes())

    def test_checkout_dirtied_during_validation_is_an_error(self):
        changed = self.root / "changed-during-validation"
        output = self.assert_outcome(self.invoke_status_fault(changed), 2)
        self.assertIn("FINDING clean ", output)
        self.assertNotIn("dirty before validation", output)
        self.assertIn("dirty after validation", output)
        self.assertIn(changed.name, output)
        self.assertTrue(changed.is_file())

    def invoke_status_fault(self, changed, original=None):
        # This controlled fault sits at the tool boundary: one status command
        # is one count. Git may invoke a filesystem-monitor hook several times
        # within a single status command, so a hook cannot control this moment.
        real_git = shutil.which("git")
        self.assertIsNotNone(real_git)
        real_git = str(Path(real_git).resolve())
        directory = self.directory / "git-boundary"
        directory.mkdir()
        shim = directory / "git"
        shim.write_text(
            "#!/bin/sh\n"
            "set -eu\n"
            "for argument do\n"
            '  if [ "$argument" = status ]; then\n'
            "    count=0\n"
            '    if [ -f "$CORPUS_STATUS_COUNTER" ]; then\n'
            '      IFS= read -r count < "$CORPUS_STATUS_COUNTER"\n'
            "    fi\n"
            "    count=$((count + 1))\n"
            '    printf \'%s\\n\' "$count" > "$CORPUS_STATUS_COUNTER"\n'
            '    if [ "$count" -eq 2 ]; then\n'
            '      if [ -n "$CORPUS_STATUS_ORIGINAL" ]; then\n'
            '        cat "$CORPUS_STATUS_ORIGINAL" > "$CORPUS_STATUS_CHANGED"\n'
            "      else\n"
            '        : > "$CORPUS_STATUS_CHANGED"\n'
            "      fi\n"
            "    fi\n"
            "    break\n"
            "  fi\n"
            "done\n"
            'exec "$CORPUS_REAL_GIT" "$@"\n')
        shim.chmod(0o755)
        with mock.patch.dict(os.environ, {
                "PATH": str(directory) + os.pathsep + os.environ.get("PATH", os.defpath),
                "CORPUS_REAL_GIT": real_git,
                "CORPUS_STATUS_COUNTER": str(self.directory / "status-count"),
                "CORPUS_STATUS_CHANGED": str(changed),
                "CORPUS_STATUS_ORIGINAL": str(original) if original is not None else "",
        }):
            return self.invoke("--records-only")

    def test_tracked_file_and_directory_symlinks_are_invalid(self):
        file_link = self.owned_probe / "extra-file"
        directory_link = self.owned_probe / "extra-directory"
        file_link.symlink_to("README.md")
        directory_link.symlink_to("../../data", target_is_directory=True)
        self.commit("Record file and directory symlinks")
        output = self.assert_outcome(self.invoke("--records-only"), 1)
        for path in (file_link, directory_link):
            with self.subTest(path=path.name):
                self.assertIn(f"FINDING records {path}: tracked symlink", output)
        self.assertTrue(file_link.is_symlink())
        self.assertTrue(directory_link.is_symlink())

    def test_engine_commit_is_reported(self):
        git(self.engine, "init", "-q")
        (self.engine / "version.txt").write_text("engine fixture\n")
        git(self.engine, "add", "version.txt")
        git(self.engine, "commit", "-q", "-m", "Record engine fixture")
        expected = git(self.engine, "rev-parse", "HEAD")
        output = self.assert_outcome(self.invoke("--records-only"), 0)
        lines = output.splitlines()
        self.assertEqual([line for line in lines if line.startswith("ENGINE ")],
                         [f"ENGINE {expected}"])
        self.assertLess(lines.index(f"ENGINE {expected}"),
                        next(index for index, line in enumerate(lines)
                             if line.startswith("COUNT ")))

    def test_engine_plain_directory_is_reported_unknown(self):
        output = self.assert_outcome(self.invoke("--records-only"), 0)
        lines = output.splitlines()
        self.assertEqual([line for line in lines if line.startswith("ENGINE ")],
                         ["ENGINE unknown"])
        self.assertLess(lines.index("ENGINE unknown"),
                        next(index for index, line in enumerate(lines)
                             if line.startswith("COUNT ")))


class ProbeWorkerTests(unittest.TestCase):
    def test_worker_exception_preserves_other_results(self):
        items = ["first", "broken", "last", "clean"]
        normal_findings = {item: f"header {item}: mismatch"
                           for item in items if item not in ("broken", "clean")}

        def work(item):
            if item == "broken":
                raise RuntimeError("probe work interrupted")
            return normal_findings.get(item)

        findings, error = validator.collect_probe_results(work, items, jobs=2)
        self.assertTrue(error)
        for finding in normal_findings.values():
            self.assertIn(finding, findings)
        self.assertEqual(len(findings), len(normal_findings) + 1)
        self.assertTrue(any("broken" in finding
                            and "RuntimeError: probe work interrupted" in finding
                            for finding in findings), findings)


class BuildAndProbePathTests(unittest.TestCase):
    """The build-and-probe stage, with a fake cmake and stub engine scripts.

    The engine is a real tiny Git repository whose tracked scripts are the stubs, and
    the corpus is a plain directory. The fake tools expose the target names requested
    by the validator and decide which step fails, so these tests pin the build graph
    as well as each failure report; they do not claim anything about a real compiler.
    """

    PROBE = "validation/sample"
    TAPE_HEADER = "Trade #,Type,Signal"

    FAKE_CMAKE = '''#!{python}
import os
import sys
from pathlib import Path

arguments = sys.argv[1:]
if "--build" in arguments:
    print("fake cmake build")
    if os.environ.get("FAKE_CMAKE_BUILD") == "fail":
        print("fake build failure")
        sys.exit(7)
    target_index = arguments.index("--target")
    requested = []
    for argument in arguments[target_index + 1:]:
        if argument in ("--parallel", "-j"):
            break
        requested.append(argument)
    raw_requested = list(requested)
    targets = {
        "strategy_validation_sample":
            Path.cwd() / "corpus" / "validation" / "sample",
        "strategy_validation_additional":
            Path.cwd() / "corpus" / "validation" / "additional",
    }
    if requested == ["corpus_strategies"]:
        requested = [target for target, directory in targets.items()
                     if (directory / "generated.cpp").is_file()]
    if not requested:
        print("fake cmake received no targets")
        sys.exit(12)
    for target in requested:
        if target not in targets:
            print("fake unknown target: " + target)
            sys.exit(8)
        if not (targets[target] / "generated.cpp").is_file():
            print("fake target has no generated.cpp: " + target)
            sys.exit(10)
    target_log = os.environ.get("FAKE_CMAKE_TARGET_LOG")
    if target_log:
        Path(target_log).write_text("\\n".join(raw_requested) + "\\n", encoding="utf-8")
    libraries = os.environ.get("FAKE_CMAKE_LIBRARIES", "one")
    if libraries != "none":
        for target in requested:
            directory = targets[target]
            (directory / "strategy.so").write_bytes(b"")
            if libraries == "two":
                (directory / "strategy.dylib").write_bytes(b"")
    sys.exit(0)
print("fake cmake configure")
if os.environ.get("FAKE_CMAKE_CONFIGURE") == "fail":
    print("fake configure failure")
    sys.exit(5)
'''

    DERIVE = '''import os
import sys
from pathlib import Path

if os.environ.get("FAKE_DERIVE") == "fail":
    print("fake derive failure")
    sys.exit(6)
arguments = sys.argv[1:]
Path(arguments[arguments.index("--derived-workspace") + 1]).mkdir(parents=True, exist_ok=True)
'''

    RUN = '''import os
import sys
from pathlib import Path

if os.environ.get("FAKE_PROBE") == "fail":
    print("fake probe failure")
    sys.exit(9)
arguments = sys.argv[1:]
probe_log = os.environ.get("FAKE_PROBE_LOG")
if probe_log:
    with Path(probe_log).open("a", encoding="utf-8") as stream:
        stream.write(Path(arguments[0]).name + "\\n")
output = Path(arguments[arguments.index("--output") + 1])
output.parent.mkdir(parents=True, exist_ok=True)
output.write_text(os.environ["FAKE_HEADER"] + "\\n1,Long,Entry\\n", encoding="utf-8")
'''

    def setUp(self):
        resources = ExitStack()
        self.addCleanup(resources.close)
        self.directory = Path(resources.enter_context(
            tempfile.TemporaryDirectory(prefix="corpus-build-"))).resolve()
        self.engine = self.directory / "engine"
        (self.engine / "scripts").mkdir(parents=True)
        (self.engine / "CMakeLists.txt").write_text("# fake engine\n")
        (self.engine / "scripts" / "derive_corpus_feeds.py").write_text(self.DERIVE)
        (self.engine / "scripts" / "run_strategy.py").write_text(self.RUN)
        git(self.engine, "init", "-q")
        git(self.engine, "add", "--all")
        self.corpus = self.directory / "corpus"
        probe = self.corpus / self.PROBE
        probe.mkdir(parents=True)
        (probe / "generated.cpp").write_text("// fake strategy\n")
        (probe / "engine_trades.csv").write_text(self.TAPE_HEADER + "\n1,Long,Entry\n")
        additional = self.corpus / "validation" / "additional"
        additional.mkdir()
        (additional / "generated.cpp").write_text("// additional strategy\n")
        (additional / "engine_trades.csv").write_text(
            self.TAPE_HEADER + "\n1,Long,Entry\n")
        self.work = self.directory / "work"
        self.work.mkdir()
        bin_directory = self.directory / "bin"
        bin_directory.mkdir()
        cmake = bin_directory / "cmake"
        cmake.write_text(self.FAKE_CMAKE.replace("{python}", sys.executable))
        cmake.chmod(0o755)
        self.environment = {"PATH": f"{bin_directory}{os.pathsep}{os.environ['PATH']}",
                            "FAKE_HEADER": self.TAPE_HEADER,
                            "FAKE_PROBE_LOG": str(self.directory / "probes")}

    def build(self, probes=None, selected=None, shard=None, **fake):
        probes = {self.PROBE} if probes is None else set(probes)
        selected = [self.PROBE] if selected is None else selected
        shard_options = {} if shard is None else {"shard": shard}
        output = io.StringIO()
        environment = {
            **self.environment,
            "FAKE_CMAKE_TARGET_LOG": str(self.directory / "cmake-targets"),
            **fake,
        }
        with mock.patch.dict(os.environ, environment):
            with redirect_stdout(output):
                result = validator._build_and_run(
                    self.corpus, self.engine, self.work, probes, selected,
                    jobs=1, **shard_options)
        return result, output.getvalue()

    def test_a_clean_run_has_no_findings_and_no_error(self):
        (findings, error), printed = self.build()
        self.assertEqual((findings, error), ([], False))
        self.assertIn("WORK ", printed)

    def test_default_build_requests_only_the_corpus_aggregate(self):
        (findings, error), _ = self.build()
        self.assertEqual((findings, error), ([], False))
        self.assertEqual(
            (self.directory / "cmake-targets").read_text().splitlines(),
            ["corpus_strategies"],
        )

    def test_shard_build_requests_only_its_hand_written_target_slice(self):
        (findings, error), _ = self.build(
            probes={self.PROBE},
            selected=[self.PROBE],
            shard=(2, 2),
        )
        self.assertEqual((findings, error), ([], False))
        self.assertEqual(
            (self.directory / "cmake-targets").read_text().splitlines(),
            ["strategy_validation_sample"],
        )
        self.assertEqual(
            (self.directory / "probes").read_text().splitlines(),
            ["sample"],
        )

    def test_shard_missing_library_is_a_finding(self):
        (findings, error), _ = self.build(
            probes={self.PROBE},
            selected=[self.PROBE],
            shard=(2, 2),
            FAKE_CMAKE_LIBRARIES="none",
        )
        self.assertFalse(error)
        self.assertEqual(len(findings), 1, findings)
        self.assertIn("validation/sample/generated.cpp", findings[0])
        self.assertIn("expected one freshly built strategy library", findings[0])

    def test_unknown_shard_target_is_a_build_finding(self):
        unknown = self.corpus / "validation" / "unknown"
        unknown.mkdir()
        (unknown / "generated.cpp").write_text("// unknown strategy\n")
        (unknown / "engine_trades.csv").write_text(
            self.TAPE_HEADER + "\n1,Long,Entry\n")
        (findings, error), printed = self.build(
            probes={"validation/unknown"},
            selected=["validation/unknown"],
            shard=(1, 1),
        )
        self.assertFalse(error)
        self.assertEqual(len(findings), 1, findings)
        self.assertIn("strategy_validation_unknown failed", findings[0])
        self.assertIn("fake unknown target", printed)

    def test_configure_failure_is_an_error_and_shows_its_log(self):
        (findings, error), printed = self.build(FAKE_CMAKE_CONFIGURE="fail")
        self.assertTrue(error)
        self.assertEqual(len(findings), 1, findings)
        self.assertTrue(findings[0].startswith(
            f"build {self.engine / 'CMakeLists.txt'}: configure failed; see "), findings)
        self.assertIn("fake configure failure", printed)

    def test_build_failure_is_a_finding_and_not_an_error(self):
        (findings, error), printed = self.build(FAKE_CMAKE_BUILD="fail")
        self.assertFalse(error)
        self.assertEqual(len(findings), 1, findings)
        self.assertIn("corpus_strategies failed; see ", findings[0])
        self.assertIn("fake build failure", printed)

    def test_a_probe_without_exactly_one_library_is_a_finding(self):
        for libraries in ("none", "two"):
            with self.subTest(libraries=libraries):
                (findings, error), _ = self.build(FAKE_CMAKE_LIBRARIES=libraries)
                self.assertFalse(error)
                self.assertEqual(len(findings), 1, findings)
                self.assertIn("expected one freshly built strategy library", findings[0])

    def test_derivation_failure_is_an_error_and_shows_its_log(self):
        (findings, error), printed = self.build(FAKE_DERIVE="fail")
        self.assertTrue(error)
        self.assertEqual(len(findings), 1, findings)
        self.assertIn("derivation failed; see ", findings[0])
        self.assertIn("fake derive failure", printed)

    def test_probe_failure_is_a_finding_and_shows_its_log(self):
        (findings, error), printed = self.build(FAKE_PROBE="fail")
        self.assertFalse(error)
        self.assertEqual(len(findings), 1, findings)
        self.assertIn("probe failed; see ", findings[0])
        self.assertIn("fake probe failure", printed)

    def test_changed_or_undeclared_headers_are_findings(self):
        declared = "Engine range-end"
        cases = (
            ("renamed column", "Trade #,Kind,Signal", "header changed"),
            ("missing column", "Trade #,Type", "header changed"),
            ("undeclared trailing column", f"{self.TAPE_HEADER},Surprise",
             "undeclared or repeated trailing columns"),
            ("repeated declared column", f"{self.TAPE_HEADER},{declared},{declared}",
             "undeclared or repeated trailing columns"),
        )
        for label, header, reason in cases:
            with self.subTest(case=label):
                (findings, error), _ = self.build(FAKE_HEADER=header)
                self.assertFalse(error)
                self.assertEqual(len(findings), 1, findings)
                self.assertTrue(findings[0].startswith("header "), findings)
                self.assertIn(reason, findings[0])

    def test_the_declared_trailing_column_is_accepted(self):
        self.assertEqual(validator.ALLOWED_EXTRA_COLUMNS, ("Engine range-end",))
        (findings, error), _ = self.build(FAKE_HEADER=f"{self.TAPE_HEADER},Engine range-end")
        self.assertEqual((findings, error), ([], False))

    def test_command_returns_the_exit_code_and_shows_the_log_of_a_failure(self):
        log = self.directory / "command.log"
        for code in (0, 3):
            with self.subTest(code=code):
                output = io.StringIO()
                with redirect_stdout(output):
                    result = validator._command(
                        [sys.executable, "-c", f"print('line'); raise SystemExit({code})"],
                        self.directory, log, os.environ.copy())
                self.assertEqual(result, code)
                self.assertEqual(log.read_text(), "line\n")
                self.assertEqual(output.getvalue(), "line\n" if code else "")


def shard_logs(corpus_commit, engine_commit):
    prefix = f"CORPUS {corpus_commit}\nENGINE {engine_commit}\n"
    return {
        "one.log": prefix + "SHARD 1/4 probes=78/312 selected=14/54\nRESULT valid\n",
        "two.log": prefix + "SHARD 2/4 probes=78/312 selected=14/54\nRESULT valid\n",
        "three.log": prefix + "SHARD 3/4 probes=78/312 selected=13/54\nRESULT valid\n",
        "four.log": prefix + "SHARD 4/4 probes=78/312 selected=13/54\nRESULT valid\n",
    }


class JoinShardsHelperTests(unittest.TestCase):
    def test_four_logs_cover_312_probes_and_54_selected_without_files(self):
        corpus_commit = "a" * 40
        engine_commit = "b" * 40
        self.assertEqual(
            validator.join_shards(shard_logs(corpus_commit, engine_commit),
                                  4, corpus_commit, engine_commit),
            ([], {"probes": 312, "selected": 54}))


class JoinShardsMainTests(unittest.TestCase):
    def setUp(self):
        resources = ExitStack()
        self.addCleanup(resources.close)
        self.directory = Path(resources.enter_context(
            tempfile.TemporaryDirectory(prefix="corpus-join-"))).resolve()
        self.root = self.directory / "corpus"
        self.engine = self.directory / "engine"
        for tree in (self.root, self.engine):
            tree.mkdir()
            git(tree, "init", "-q")
            (tree / "version.txt").write_text(f"{tree.name} join fixture\n", encoding="utf-8")
            git(tree, "add", "version.txt")
            git(tree, "commit", "-q", "-m", "Record join fixture")
        self.corpus_commit = git(self.root, "rev-parse", "HEAD")
        self.engine_commit = git(self.engine, "rev-parse", "HEAD")
        self.logs = shard_logs(self.corpus_commit, self.engine_commit)
        self.run_number = 0

    def write_logs(self, logs):
        self.run_number += 1
        directory = self.directory / f"logs-{self.run_number}"
        directory.mkdir()
        for name, text in logs.items():
            (directory / name).write_text(text, encoding="utf-8")
        return directory

    def invoke(self, *arguments):
        output = io.StringIO()
        with redirect_stdout(output), redirect_stderr(output):
            code = validator.main([
                "--corpus", str(self.root), "--engine", str(self.engine), *arguments])
        return code, output.getvalue()

    def join(self, *arguments, logs=None):
        directory = self.write_logs(self.logs if logs is None else logs)
        return self.invoke("--join", str(directory), "--shards", "4", *arguments)

    def assert_outcome(self, result, expected):
        code, output = result
        self.assertEqual(code, expected, output)
        verdict = f"RESULT {('valid', 'invalid', 'error')[expected]}"
        self.assertEqual(
            [line for line in output.splitlines() if line.startswith("RESULT ")],
            [verdict])
        self.assertEqual(output.splitlines()[-1], verdict)
        self.assertNotIn("Traceback", output)
        self.assertNotIn("TIME ", output)
        if code:
            self.assertTrue(any(line.startswith("FINDING ")
                                for line in output.splitlines()), output)
        return output

    def assert_invalid(self, logs, finding):
        output = self.assert_outcome(self.join(logs=logs), 1)
        self.assertIn(f"FINDING {finding}", output.splitlines())
        return output

    def test_four_logs_are_valid_without_records_a_subset_or_a_build(self):
        output = self.assert_outcome(self.join(), 0)
        self.assertEqual(output.splitlines(), [
            f"CORPUS {self.corpus_commit}",
            f"ENGINE {self.engine_commit}",
            "JOIN shards=4/4 probes=312 selected=54",
            "RESULT valid",
        ])
        self.assertEqual(sorted(path.name for path in self.directory.iterdir()),
                         ["corpus", "engine", "logs-1"])

    def test_failed_and_error_results_name_the_shard_that_did_not_end_valid(self):
        for result in ("invalid", "error"):
            with self.subTest(result=result):
                logs = dict(self.logs)
                logs["two.log"] = logs["two.log"].replace("RESULT valid", f"RESULT {result}")
                self.assert_invalid(
                    logs, f"join two.log: shard 2/4 RESULT is {result}, expected valid")

    def test_three_logs_leave_the_fourth_shard_missing(self):
        logs = {name: text for name, text in self.logs.items() if name != "four.log"}
        output = self.assert_invalid(logs, "join: missing shard 4/4")
        self.assertIn("JOIN shards=3/4 probes=312 selected=54", output.splitlines())

    def test_no_logs_name_every_missing_index(self):
        output = self.assert_outcome(self.join(logs={}), 1)
        self.assertEqual(output.splitlines(), [
            f"CORPUS {self.corpus_commit}",
            f"ENGINE {self.engine_commit}",
            "JOIN shards=0/4 probes=- selected=-",
            "FINDING join: missing shard 1/4",
            "FINDING join: missing shard 2/4",
            "FINDING join: missing shard 3/4",
            "FINDING join: missing shard 4/4",
            "RESULT invalid",
        ])

    def test_a_job_cut_off_before_its_result_is_unreadable(self):
        logs = dict(self.logs)
        logs["two.log"] = logs["two.log"].removesuffix("RESULT valid\n")
        self.assert_invalid(
            logs, "join two.log: unreadable log: expected exactly one RESULT line, found 0")

    def test_each_summary_line_must_occur_once_and_match_its_form(self):
        for kind, line, malformed, counts in (
                ("CORPUS", f"CORPUS {self.corpus_commit}\n", "CORPUS short\n", (0, 2)),
                ("ENGINE", f"ENGINE {self.engine_commit}\n", "ENGINE short\n", (0, 2)),
                ("SHARD", "SHARD 2/4 probes=78/312 selected=14/54\n", "SHARD 2/4\n", (0, 2)),
                ("RESULT", "RESULT valid\n", "RESULT skipped\n", (2,))):
            for count in counts:
                with self.subTest(kind=kind, count=count):
                    logs = dict(self.logs)
                    logs["two.log"] = logs["two.log"].replace(line, line * count)
                    self.assert_invalid(
                        logs, f"join two.log: unreadable log: expected exactly one "
                        f"{kind} line, found {count}")
            with self.subTest(kind=kind, malformed=True):
                logs = dict(self.logs)
                logs["two.log"] = logs["two.log"].replace(line, malformed)
                self.assert_invalid(logs, f"join two.log: unreadable log: malformed {kind} line")

    def test_result_must_be_the_last_line_of_the_saved_run(self):
        logs = dict(self.logs)
        logs["two.log"] += "work continued\n"
        self.assert_invalid(logs, "join two.log: unreadable log: RESULT must be the last line")

    def test_a_doubled_index_names_both_logs_and_the_missing_index(self):
        logs = dict(self.logs)
        logs["four.log"] = logs["four.log"].replace("SHARD 4/4", "SHARD 2/4")
        output = self.assert_invalid(
            logs, "join: shard 2/4 appears in multiple logs: four.log, two.log")
        self.assertIn("FINDING join: missing shard 4/4", output.splitlines())

    def test_a_log_from_another_split_is_invalid(self):
        logs = dict(self.logs)
        logs["three.log"] = logs["three.log"].replace("SHARD 3/4", "SHARD 3/5")
        self.assert_invalid(logs, "join three.log: shard count 5 differs from --shards 4")

    def test_an_index_outside_the_split_is_invalid(self):
        for index in (0, 5):
            with self.subTest(index=index):
                logs = dict(self.logs)
                logs["two.log"] = logs["two.log"].replace("SHARD 2/4", f"SHARD {index}/4")
                self.assert_invalid(logs, f"join two.log: shard index {index} is outside 1..4")

    def test_a_log_from_another_corpus_commit_is_invalid(self):
        logs = dict(self.logs)
        other = "c" * 40
        logs["two.log"] = logs["two.log"].replace(
            f"CORPUS {self.corpus_commit}", f"CORPUS {other}")
        self.assert_invalid(
            logs, f"join two.log: CORPUS {other} differs from expected {self.corpus_commit}")

    def test_a_log_from_another_engine_commit_is_invalid(self):
        logs = dict(self.logs)
        other = "d" * 40
        logs["two.log"] = logs["two.log"].replace(
            f"ENGINE {self.engine_commit}", f"ENGINE {other}")
        self.assert_invalid(
            logs, f"join two.log: ENGINE {other} differs from expected {self.engine_commit}")

    def test_unknown_engine_in_a_log_is_invalid(self):
        logs = dict(self.logs)
        logs["two.log"] = logs["two.log"].replace(
            f"ENGINE {self.engine_commit}", "ENGINE unknown")
        self.assert_invalid(
            logs, f"join two.log: ENGINE unknown differs from expected {self.engine_commit}")

    def test_slice_sizes_must_cover_the_whole_probe_total(self):
        logs = dict(self.logs)
        logs["two.log"] = logs["two.log"].replace("probes=78/312", "probes=77/312")
        self.assert_invalid(
            logs, "join shards 1..4: slice probe counts add up to 311, expected 312")

    def test_selected_slice_sizes_must_cover_the_whole_selected_total(self):
        logs = dict(self.logs)
        logs["two.log"] = logs["two.log"].replace("selected=14/54", "selected=13/54")
        self.assert_invalid(
            logs, "join shards 1..4: selected slice counts add up to 53, expected 54")

    def test_logs_must_agree_on_the_probe_total(self):
        logs = dict(self.logs)
        logs["two.log"] = logs["two.log"].replace("probes=78/312", "probes=78/313")
        output = self.assert_invalid(
            logs, "join two.log: all probes 313 differs from 312 in four.log")
        self.assertIn("JOIN shards=4/4 probes=- selected=54", output.splitlines())

    def test_logs_must_agree_on_the_selected_total(self):
        logs = dict(self.logs)
        logs["two.log"] = logs["two.log"].replace("selected=14/54", "selected=14/55")
        output = self.assert_invalid(
            logs, "join two.log: all selected 55 differs from 54 in four.log")
        self.assertIn("JOIN shards=4/4 probes=312 selected=-", output.splitlines())

    def test_a_valid_result_cannot_hide_a_slice_with_no_probes(self):
        logs = dict(self.logs)
        logs["two.log"] = logs["two.log"].replace("probes=78/312", "probes=0/312")
        self.assert_invalid(
            logs, "join two.log: shard 2/4 slice size must be at least 1, found 0")

    def test_file_names_do_not_determine_the_shard_indexes(self):
        logs = {
            "shard-4.log": self.logs["one.log"],
            "shard-3.log": self.logs["two.log"],
            "shard-2.log": self.logs["three.log"],
            "shard-1.log": self.logs["four.log"],
        }
        self.assert_outcome(self.join(logs=logs), 0)

    def test_non_log_files_and_non_regular_entries_are_ignored(self):
        directory = self.write_logs({**self.logs, "notes.txt": "not a shard run\n"})
        (directory / "nested.log").mkdir()
        (directory / "nested.log" / "extra.log").write_text("not a shard run\n", encoding="utf-8")
        (directory / "linked.log").symlink_to("one.log")
        (directory / "dangling.log").symlink_to("absent.log")
        output = self.assert_outcome(
            self.invoke("--join", str(directory), "--shards", "4"), 0)
        self.assertIn("JOIN shards=4/4 probes=312 selected=54", output.splitlines())

    def test_a_missing_directory_is_an_error(self):
        directory = self.directory / "missing"
        output = self.assert_outcome(
            self.invoke("--join", str(directory), "--shards", "4"), 2)
        self.assertIn(f"--join cannot read {directory}", output)

    def test_an_unreadable_directory_is_an_error(self):
        directory = self.write_logs(self.logs)
        with mock.patch.object(validator.os, "scandir",
                               side_effect=PermissionError("saved logs are unreadable")):
            output = self.assert_outcome(
                self.invoke("--join", str(directory), "--shards", "4"), 2)
        self.assertIn(f"--join cannot read {directory}: saved logs are unreadable", output)

    def test_logs_must_be_utf8(self):
        directory = self.write_logs(self.logs)
        (directory / "broken.log").write_bytes(b"\xff")
        output = self.assert_outcome(
            self.invoke("--join", str(directory), "--shards", "4"), 2)
        self.assertIn(f"--join cannot read {directory}", output)
        self.assertIn("broken.log", output)
        self.assertIn("UTF-8", output)

    def test_join_and_shards_are_required_together(self):
        directory = self.write_logs(self.logs)
        for arguments in (("--join", str(directory)), ("--shards", "4")):
            with self.subTest(arguments=arguments):
                output = self.assert_outcome(self.invoke(*arguments), 2)
                self.assertIn("--join and --shards are required together", output)

    def test_shard_count_is_a_positive_integer_without_leading_zeros(self):
        directory = self.write_logs(self.logs)
        for value in ("0", "04", "x"):
            with self.subTest(value=value):
                output = self.assert_outcome(
                    self.invoke("--join", str(directory), "--shards", value), 2)
                self.assertIn(
                    f"--shards must be a positive integer without leading zeros, not {value!r}",
                    output)

    def test_join_refuses_each_option_that_changes_a_shard_run(self):
        for option, arguments in (
                ("--shard", ("--shard", "1/4")),
                ("--records-only", ("--records-only",)),
                ("--work", ("--work", str(self.directory / "work"))),
                ("--subset", ("--subset", str(self.directory / "subset.txt")))):
            with self.subTest(option=option):
                output = self.assert_outcome(self.join(*arguments), 2)
                self.assertIn(f"--join cannot be used with {option}", output)

    def test_join_requires_a_known_engine_checkout_commit(self):
        plain = self.directory / "plain-engine"
        plain.mkdir()
        output = self.assert_outcome(self.join("--engine", str(plain)), 2)
        self.assertIn("--join requires a known engine commit for --engine", output)
        self.assertIn("ENGINE unknown", output.splitlines())


if __name__ == "__main__":
    unittest.main(verbosity=2)
