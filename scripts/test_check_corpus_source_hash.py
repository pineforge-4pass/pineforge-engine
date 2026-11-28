#!/usr/bin/env python3
"""Unit tests for scripts/check_corpus_source_hash.py and validate_corpus_sha integration."""
from __future__ import annotations

from contextlib import ExitStack, redirect_stderr, redirect_stdout
import hashlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import check_corpus_source_hash as checker  # noqa: E402
import validate_corpus_sha as validator  # noqa: E402
import write_corpus_file_digests as writer  # noqa: E402


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _git(root: Path, *arguments: str) -> str:
    return subprocess.run(
        [
            "git",
            "-C",
            str(root),
            "-c",
            "user.name=Corpus tests",
            "-c",
            "user.email=corpus-tests@example.invalid",
            "-c",
            "commit.gpgsign=false",
            "-c",
            "core.hooksPath=/dev/null",
            *arguments,
        ],
        check=True,
        capture_output=True,
        text=True,
    ).stdout.strip()


class CorpusSourceHashTests(unittest.TestCase):
    def setUp(self) -> None:
        resources = ExitStack()
        self.addCleanup(resources.close)
        base = Path(resources.enter_context(
            tempfile.TemporaryDirectory(prefix="corpus-source-hash-")
        ))
        self.corpus = base / "corpus"
        self.probe_a = self.corpus / "validation" / "probe-alpha"
        self.probe_b = self.corpus / "validation" / "probe-beta"
        self.probe_a.mkdir(parents=True)
        self.probe_b.mkdir(parents=True)
        self.pine_a = b"//@version=6\nstrategy('alpha')\n"
        self.pine_b = b"//@version=6\nstrategy('beta')\n"
        (self.probe_a / "strategy.pine").write_bytes(self.pine_a)
        (self.probe_b / "strategy.pine").write_bytes(self.pine_b)
        (self.probe_a / "metrics.json").write_text(
            json.dumps({"sourceArtifactHash": _sha256_bytes(self.pine_a)}),
            encoding="utf-8",
        )
        (self.probe_b / "meta.json").write_text(
            json.dumps({"provenance": {"sourceArtifactHash": "sha256:" + _sha256_bytes(self.pine_b)}}),
            encoding="utf-8",
        )

    def invoke(self, *extra: str) -> tuple[int, str]:
        out = io.StringIO()
        with redirect_stdout(out), redirect_stderr(out):
            code = checker.main(["--corpus", str(self.corpus), *extra])
        return code, out.getvalue()

    def test_all_matching_probes_pass_in_report_and_strict_modes(self) -> None:
        for extra, expected_mode in (((), "report"), (("--strict",), "strict")):
            with self.subTest(mode=expected_mode):
                code, output = self.invoke(*extra)
                self.assertEqual(code, 0, output)
                self.assertIn(f"MODE {expected_mode}", output)
                self.assertIn(
                    f"SOURCE_HASH mode={expected_mode} probes=2 match=2 mismatch=0 "
                    "missing_hash=0 missing_source=0 malformed=0 conflict=0",
                    output,
                )
                self.assertIn("RESULT ok", output)

    def test_mismatch_is_reported_with_exit_0_by_default_and_fails_with_strict(self) -> None:
        wrong = "a" * 64
        (self.probe_a / "metrics.json").write_text(
            json.dumps({"sourceArtifactHash": wrong}),
            encoding="utf-8",
        )
        code, output = self.invoke()
        self.assertEqual(code, 0, output)
        self.assertIn("MODE report", output)
        self.assertIn("PROBE validation/probe-alpha mismatch", output)
        self.assertIn(wrong, output)
        self.assertIn(_sha256_bytes(self.pine_a), output)
        self.assertIn("mismatch=1", output)
        self.assertIn("RESULT report", output)

        strict_code, strict_output = self.invoke("--strict")
        self.assertEqual(strict_code, 1, strict_output)
        self.assertIn("MODE strict", strict_output)
        self.assertIn("PROBE validation/probe-alpha mismatch", strict_output)
        self.assertIn("RESULT fail", strict_output)

    def test_missing_hash_reports_in_default_mode_and_fails_in_strict(self) -> None:
        (self.probe_b / "meta.json").unlink()
        code, output = self.invoke()
        self.assertEqual(code, 0, output)
        self.assertIn("PROBE validation/probe-beta missing_hash", output)
        self.assertIn("missing_hash=1", output)
        self.assertIn("RESULT report", output)

        strict_code, strict_output = self.invoke("--strict")
        self.assertEqual(strict_code, 1, strict_output)
        self.assertIn("RESULT fail", strict_output)

    def test_malformed_and_conflicting_hashes(self) -> None:
        (self.probe_a / "metrics.json").write_text(
            json.dumps({"sourceArtifactHash": "not-a-hash"}),
            encoding="utf-8",
        )
        (self.probe_b / "inputs.json").write_text(
            json.dumps({"sourceArtifactHash": "b" * 64}),
            encoding="utf-8",
        )
        code, output = self.invoke("--json")
        self.assertEqual(code, 0, output)
        payload = json.loads(output)
        self.assertEqual(payload["mode"], "report")
        self.assertEqual(payload["result"], "report")
        self.assertEqual(payload["counts"]["malformed"], 1)
        self.assertEqual(payload["counts"]["conflict"], 1)

        strict_code, strict_output = self.invoke("--strict", "--json")
        self.assertEqual(strict_code, 1, strict_output)
        self.assertEqual(json.loads(strict_output)["result"], "fail")

    def test_missing_source_and_uninitialized_corpus(self) -> None:
        (self.probe_a / "strategy.pine").unlink()
        code, output = self.invoke()
        self.assertEqual(code, 0, output)
        self.assertIn("missing_source=1", output)

        strict_code, _ = self.invoke("--strict")
        self.assertEqual(strict_code, 1)

        empty = self.corpus.parent / "empty"
        empty.mkdir()
        out = io.StringIO()
        with redirect_stdout(out), redirect_stderr(out):
            nc_code = checker.main(["--corpus", str(empty)])
        self.assertEqual(nc_code, 2, out.getvalue())
        self.assertIn("NOT COMPARED", out.getvalue())

    def test_root_manifest_source_artifact_hash_is_supported(self) -> None:
        (self.probe_a / "metrics.json").unlink()
        (self.probe_b / "meta.json").unlink()
        (self.corpus / "run_manifest.json").write_text(
            json.dumps({
                "kind": "pineforge-corpus-run-manifest",
                "schemaVersion": 2,
                "sourceArtifactHashes": {
                    "validation/probe-alpha": _sha256_bytes(self.pine_a),
                    "probe-beta": _sha256_bytes(self.pine_b),
                },
            }),
            encoding="utf-8",
        )
        code, output = self.invoke("--strict")
        self.assertEqual(code, 0, output)
        self.assertIn("match=2", output)
        self.assertIn("RESULT ok", output)


class ValidateCorpusShaSourceHashIntegrationTests(unittest.TestCase):
    def setUp(self) -> None:
        resources = ExitStack()
        self.addCleanup(resources.close)
        self.directory = Path(resources.enter_context(
            tempfile.TemporaryDirectory(prefix="corpus-val-srchash-")
        ))
        self.root = self.directory / "corpus"
        self.engine = self.directory / "engine"
        self.root.mkdir()
        self.engine.mkdir()
        _git(self.root, "init", "-q")
        _git(self.root, "lfs", "install", "--local", "--skip-smudge", "--skip-repo")
        feed = self.root / validator.FEED
        feed.parent.mkdir()
        feed.write_bytes(b"timestamp,open,high,low,close,volume\n0,1,1,1,1,1\n")
        (self.root / ".gitattributes").write_text(
            f"{validator.FEED} filter=lfs diff=lfs merge=lfs -text\n",
            encoding="utf-8",
        )
        self.probe = self.root / "validation" / "sample"
        self.probe.mkdir(parents=True)
        for filename in validator.ARTIFACT_FILES.values():
            (self.probe / filename).write_bytes(b"recorded bytes\n")
        (self.probe / "engine_trades.csv").write_text(
            "Trade #,Type,Signal\n1,Long,Entry\n", encoding="utf-8"
        )
        self.pine_digest = _sha256_bytes((self.probe / "strategy.pine").read_bytes())
        (self.probe / "metrics.json").write_text(
            json.dumps({"sourceArtifactHash": self.pine_digest}),
            encoding="utf-8",
        )
        manifest = {
            "kind": "pineforge-corpus-run-manifest",
            "schemaVersion": 2,
            "feedSha256": _sha256_bytes(feed.read_bytes()),
            "tapes": {
                "validation/sample": _sha256_bytes(
                    (self.probe / "engine_trades.csv").read_bytes()
                )
            },
        }
        owned = {
            "schema_version": "pineforge-owned-corpus-manifest-v1",
            "entries": [{
                "corpus_id": "sample",
                "artifacts": {
                    key: _sha256_bytes((self.probe / filename).read_bytes())
                    for key, filename in validator.ARTIFACT_FILES.items()
                },
            }],
        }
        (self.root / "run_manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
        (self.root / "owned_strategies.json").write_text(json.dumps(owned), encoding="utf-8")
        self._commit_and_digest("Initial fixture")

    def _commit_and_digest(self, message: str) -> None:
        _git(self.root, "add", "--all")
        _git(self.root, "commit", "-q", "-m", message)
        buf = io.StringIO()
        with redirect_stdout(buf), redirect_stderr(buf):
            code = writer.main(["--corpus", str(self.root)])
        self.assertEqual(code, 0, buf.getvalue())
        _git(self.root, "add", "--all")
        if _git(self.root, "diff", "--cached", "--name-only"):
            _git(self.root, "commit", "-q", "-m", "Update file digests")

    def invoke(self, *extra: str) -> tuple[int, str]:
        out = io.StringIO()
        with redirect_stdout(out), redirect_stderr(out):
            code = validator.main([
                "--corpus", str(self.root),
                "--engine", str(self.engine),
                "--records-only",
                *extra,
            ])
        return code, out.getvalue()

    def test_validate_corpus_sha_defaults_to_report_mode_and_supports_strict(self) -> None:
        code, output = self.invoke("--strict-source-hash")
        self.assertEqual(code, 0, output)
        self.assertIn("SOURCE_HASH mode=strict probes=1 match=1 mismatch=0", output)
        self.assertIn("RESULT valid", output)

        # Introduce a sourceArtifactHash mismatch while keeping file digests valid.
        (self.probe / "metrics.json").write_text(
            json.dumps({"sourceArtifactHash": "f" * 64}),
            encoding="utf-8",
        )
        self._commit_and_digest("Mismatch sourceArtifactHash")

        # Default mode is REPORT: exits 0 and prints SOURCE_HASH summary.
        rep_code, rep_output = self.invoke()
        self.assertEqual(rep_code, 0, rep_output)
        self.assertIn("SOURCE_HASH mode=report probes=1 match=0 mismatch=1", rep_output)
        self.assertNotIn("FINDING ", rep_output)
        self.assertIn("RESULT valid", rep_output)

        # Strict mode is opt-in: exits 1 with a source_hash finding.
        strict_code, strict_output = self.invoke("--strict-source-hash")
        self.assertEqual(strict_code, 1, strict_output)
        self.assertIn("SOURCE_HASH mode=strict probes=1 match=0 mismatch=1", strict_output)
        self.assertIn("FINDING source_hash validation/sample: mismatch:", strict_output)
        self.assertIn("RESULT invalid", strict_output)

    def test_join_refuses_strict_source_hash(self) -> None:
        logs = self.directory / "logs"
        logs.mkdir()
        out = io.StringIO()
        with redirect_stdout(out), redirect_stderr(out):
            code = validator.main([
                "--corpus", str(self.root),
                "--engine", str(self.engine),
                "--join", str(logs),
                "--shards", "1",
                "--strict-source-hash",
            ])
        self.assertEqual(code, 2, out.getvalue())
        self.assertIn("--join cannot be used with --strict-source-hash", out.getvalue())


if __name__ == "__main__":
    unittest.main()

