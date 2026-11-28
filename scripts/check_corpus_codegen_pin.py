#!/usr/bin/env python3
"""Guard that a corpus checkout's generated C++ matches the engine's codegen pin.

Reads the engine's pinned release from ``VERSION`` and pinned codegen commit
from ``scripts/regen_corpus_cpp.sh`` (``CODEGEN_COMMIT``), then inspects what
the corpus checkout records about its generator (``run_manifest.json``,
optional ``owned_strategies.json``, and any generator header comments in
``validation/*/generated.cpp``).

Exit 0: recorded generator matches the engine pin.
Exit 1: generator mismatch, conflicting/malformed generator record, or no
        generator record present in the corpus.
Exit 2: NOT COMPARED (precondition failed: missing/uninitialized corpus or
        unreadable engine pins).
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
from pathlib import Path
import re
import sys

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import release_version  # noqa: E402

ROOT = SCRIPT_DIR.parent
REGEN_SCRIPT = "scripts/regen_corpus_cpp.sh"
CODEGEN_COMMIT_RE = re.compile(
    r'^CODEGEN_COMMIT="([0-9a-f]{40})"$', re.MULTILINE
)
FULL_SHA_RE = re.compile(r"[0-9a-f]{40}")
SHORT_SHA_RE = re.compile(r"[0-9a-f]{7,40}")

# Generator header patterns that generated.cpp files may carry in leading lines.
HEADER_BANNER_RE = re.compile(
    r"^\s*//\s*(?:Generated\s+by\s+)?pineforge-codegen\b\s*[:=]?\s*"
    r"v?(?P<version>[0-9]+\.[0-9]+\.[0-9]+(?:-rc\.[1-9][0-9]*)?)"
    r"(?:\s*\(\s*(?:commit\s+)?(?P<commit>[0-9a-fA-F]{7,40})\s*\))?",
    re.IGNORECASE,
)
HEADER_VERSION_RE = re.compile(
    r"^\s*//\s*(?:codegen|generator)[_-](?:version|release)\s*[:=]\s*"
    r"v?(?P<value>\S+)",
    re.IGNORECASE,
)
HEADER_COMMIT_RE = re.compile(
    r"^\s*//\s*(?:codegen|generator)[_-](?:commit|sha)\s*[:=]\s*"
    r"(?P<value>\S+)",
    re.IGNORECASE,
)

TOP_VERSION_KEYS = (
    "codegenVersion",
    "codegen_version",
    "codegenRelease",
    "codegen_release",
    "generatorVersion",
    "generator_version",
)
TOP_COMMIT_KEYS = (
    "codegenCommit",
    "codegen_commit",
    "generatorCommit",
    "generator_commit",
)
NESTED_OBJECT_KEYS = ("codegen", "generator")
NESTED_VERSION_KEYS = (
    "version",
    "release",
    "tag",
    "codegenVersion",
    "codegen_version",
)
NESTED_COMMIT_KEYS = (
    "commit",
    "sha",
    "gitSha",
    "git_sha",
    "codegenCommit",
    "codegen_commit",
)
HEADER_SCAN_LINES = 25


class PreconditionError(Exception):
    """Comparison cannot run (exit 2, NOT COMPARED)."""


@dataclass(frozen=True)
class EnginePins:
    version: str
    commit: str


@dataclass(frozen=True)
class GeneratorRecord:
    source: str
    kind: str  # "version" or "commit"
    raw: object
    normalized: str | None
    error: str | None = None


def _unique_object(pairs: list[tuple]) -> dict:
    result: dict = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON key {key!r}")
        result[key] = value
    return result


def _local_regular_file(root: Path, path: Path) -> None:
    if path.is_symlink() or not path.resolve().is_relative_to(root.resolve()):
        raise ValueError(f"{path}: must be a regular file inside {root}")
    if not path.is_file():
        raise ValueError(f"{path}: missing or not a regular file")


def _normalize_version(raw: object) -> tuple[str | None, str | None]:
    if not isinstance(raw, str) or not raw.strip():
        return None, f"malformed codegen version {raw!r}"
    cleaned = raw.strip()
    if cleaned.startswith("v") and len(cleaned) > 1 and cleaned[1].isdigit():
        cleaned = cleaned[1:]
    try:
        parsed = release_version.parse_version(cleaned)
    except release_version.ReleaseError as error:
        return None, f"malformed codegen version {raw!r}: {error}"
    return str(parsed), None


def _normalize_commit(raw: object) -> tuple[str | None, str | None]:
    if not isinstance(raw, str) or not raw.strip():
        return None, f"malformed codegen commit {raw!r}"
    cleaned = raw.strip().lower()
    if not SHORT_SHA_RE.fullmatch(cleaned):
        return None, f"malformed codegen commit {raw!r}: expected 7..40 hex digits"
    return cleaned, None


def read_engine_pins(
    engine: Path,
    *,
    expected_version: str | None = None,
    expected_commit: str | None = None,
) -> EnginePins:
    """Read the engine's pinned release (VERSION) and CODEGEN_COMMIT."""
    engine = Path(engine).resolve()
    if expected_version is not None:
        raw_version = expected_version.strip()
    else:
        version_path = engine / "VERSION"
        if not version_path.is_file():
            raise PreconditionError(f"engine VERSION file is missing: {version_path}")
        try:
            raw_version = version_path.read_text(encoding="utf-8").strip()
        except OSError as error:
            raise PreconditionError(f"cannot read {version_path}: {error}") from error
    version, version_error = _normalize_version(raw_version)
    if version is None:
        raise PreconditionError(f"engine pin {version_error}")

    if expected_commit is not None:
        commit = expected_commit.strip().lower()
        if not FULL_SHA_RE.fullmatch(commit):
            raise PreconditionError(
                f"--expected-commit must be a 40-hex SHA, got {expected_commit!r}"
            )
    else:
        regen_path = engine / REGEN_SCRIPT
        if not regen_path.is_file():
            raise PreconditionError(f"engine regen script is missing: {regen_path}")
        try:
            regen_text = regen_path.read_text(encoding="utf-8")
        except OSError as error:
            raise PreconditionError(f"cannot read {regen_path}: {error}") from error
        matches = CODEGEN_COMMIT_RE.findall(regen_text)
        if len(matches) != 1:
            raise PreconditionError(
                f"{regen_path} defines CODEGEN_COMMIT {len(matches)} times; expected 1"
            )
        commit = matches[0]
    return EnginePins(version=version, commit=commit)


def _extract_from_object(
    obj: dict, label: str, *, include_nested: bool = True
) -> list[GeneratorRecord]:
    records: list[GeneratorRecord] = []
    for key in TOP_VERSION_KEYS:
        if key in obj:
            norm, err = _normalize_version(obj[key])
            records.append(GeneratorRecord(f"{label}:{key}", "version", obj[key], norm, err))
    for key in TOP_COMMIT_KEYS:
        if key in obj:
            norm, err = _normalize_commit(obj[key])
            records.append(GeneratorRecord(f"{label}:{key}", "commit", obj[key], norm, err))
    if not include_nested:
        return records
    for nested_key in NESTED_OBJECT_KEYS:
        nested = obj.get(nested_key)
        if isinstance(nested, dict):
            for key in NESTED_VERSION_KEYS:
                if key in nested:
                    norm, err = _normalize_version(nested[key])
                    records.append(
                        GeneratorRecord(
                            f"{label}:{nested_key}.{key}", "version", nested[key], norm, err
                        )
                    )
            for key in NESTED_COMMIT_KEYS:
                if key in nested:
                    norm, err = _normalize_commit(nested[key])
                    records.append(
                        GeneratorRecord(
                            f"{label}:{nested_key}.{key}", "commit", nested[key], norm, err
                        )
                    )
    provenance = obj.get("provenance")
    if isinstance(provenance, dict):
        records.extend(_extract_from_object(provenance, f"{label}:provenance", include_nested=True))
    return records


def _load_json_object(root: Path, filename: str, *, required: bool) -> dict | None:
    path = root / filename
    if not path.exists() and not path.is_symlink():
        if required:
            raise PreconditionError(f"corpus manifest is missing: {path}")
        return None
    try:
        _local_regular_file(root, path)
        parsed = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=_unique_object)
    except (OSError, ValueError) as error:
        raise PreconditionError(f"cannot read {path}: {error}") from error
    if not isinstance(parsed, dict):
        raise PreconditionError(f"{path}: expected a JSON object")
    return parsed


def _scan_generated_cpp_headers(corpus: Path) -> list[GeneratorRecord]:
    validation = corpus / "validation"
    if validation.is_symlink() or not validation.is_dir():
        return []
    records: list[GeneratorRecord] = []
    for probe in sorted(validation.iterdir()):
        if probe.is_symlink() or not probe.is_dir():
            continue
        cpp = probe / "generated.cpp"
        if not cpp.exists() or cpp.is_symlink() or not cpp.is_file():
            continue
        if not cpp.resolve().is_relative_to(corpus.resolve()):
            continue
        rel = cpp.relative_to(corpus).as_posix()
        try:
            with cpp.open("r", encoding="utf-8", errors="replace") as stream:
                lines = []
                for _ in range(HEADER_SCAN_LINES):
                    line = stream.readline()
                    if not line:
                        break
                    lines.append(line)
        except OSError:
            continue
        for lineno, line in enumerate(lines, 1):
            banner = HEADER_BANNER_RE.match(line)
            if banner is not None:
                raw_ver = banner.group("version")
                norm_ver, err_ver = _normalize_version(raw_ver)
                records.append(
                    GeneratorRecord(f"{rel}:{lineno}", "version", raw_ver, norm_ver, err_ver)
                )
                raw_sha = banner.group("commit")
                if raw_sha:
                    norm_sha, err_sha = _normalize_commit(raw_sha)
                    records.append(
                        GeneratorRecord(f"{rel}:{lineno}", "commit", raw_sha, norm_sha, err_sha)
                    )
                continue
            ver_match = HEADER_VERSION_RE.match(line)
            if ver_match is not None:
                raw_ver = ver_match.group("value")
                norm_ver, err_ver = _normalize_version(raw_ver)
                records.append(
                    GeneratorRecord(f"{rel}:{lineno}", "version", raw_ver, norm_ver, err_ver)
                )
                continue
            sha_match = HEADER_COMMIT_RE.match(line)
            if sha_match is not None:
                raw_sha = sha_match.group("value")
                norm_sha, err_sha = _normalize_commit(raw_sha)
                records.append(
                    GeneratorRecord(f"{rel}:{lineno}", "commit", raw_sha, norm_sha, err_sha)
                )
    return records


def _commit_matches(recorded: str, expected: str) -> bool:
    if len(recorded) == 40:
        return recorded == expected
    return expected.startswith(recorded)


def check_corpus_pin(
    corpus: Path,
    engine: Path = ROOT,
    *,
    expected_version: str | None = None,
    expected_commit: str | None = None,
) -> dict:
    """Compare the corpus checkout's recorded codegen metadata with engine pins."""
    pins = read_engine_pins(
        engine, expected_version=expected_version, expected_commit=expected_commit
    )
    corpus = Path(corpus).resolve()
    if not corpus.is_dir():
        raise PreconditionError(f"corpus directory does not exist: {corpus}")
    if not any(corpus.iterdir()):
        raise PreconditionError(
            f"corpus checkout is empty (submodule not initialized): {corpus}"
        )
    manifest = _load_json_object(corpus, "run_manifest.json", required=True)
    owned = _load_json_object(corpus, "owned_strategies.json", required=False)

    records: list[GeneratorRecord] = []
    assert manifest is not None
    records.extend(_extract_from_object(manifest, "run_manifest.json"))
    if owned is not None:
        records.extend(_extract_from_object(owned, "owned_strategies.json"))
    records.extend(_scan_generated_cpp_headers(corpus))

    findings: list[str] = []
    versions: list[GeneratorRecord] = []
    commits: list[GeneratorRecord] = []
    for record in records:
        if record.error is not None:
            findings.append(f"{record.source}: {record.error}")
            continue
        if record.kind == "version":
            versions.append(record)
        else:
            commits.append(record)

    if not records:
        findings.append(
            "corpus records no codegen version or commit in run_manifest.json, "
            "owned_strategies.json, or validation/*/generated.cpp "
            f"(engine pins release {pins.version}, commit {pins.commit})"
        )

    distinct_versions = sorted({r.normalized for r in versions if r.normalized is not None})
    if len(distinct_versions) > 1:
        findings.append(
            "corpus records conflicting codegen versions: "
            + ", ".join(distinct_versions)
        )
    for record in versions:
        if record.normalized != pins.version:
            findings.append(
                f"{record.source}: recorded codegen release {record.normalized} "
                f"differs from engine pinned release {pins.version}"
            )

    distinct_commits = sorted({r.normalized for r in commits if r.normalized is not None})
    if len(distinct_commits) > 1:
        # Distinct full SHAs or non-prefix-compatible SHAs disagree.
        longest = max(distinct_commits, key=len)
        if any(not longest.startswith(sha) for sha in distinct_commits):
            findings.append(
                "corpus records conflicting codegen commits: "
                + ", ".join(distinct_commits)
            )
    for record in commits:
        assert record.normalized is not None
        if not _commit_matches(record.normalized, pins.commit):
            findings.append(
                f"{record.source}: recorded codegen commit {record.normalized} "
                f"differs from engine pinned CODEGEN_COMMIT {pins.commit}"
            )

    return {
        "engine_version": pins.version,
        "engine_codegen_commit": pins.commit,
        "corpus_versions": distinct_versions,
        "corpus_commits": distinct_commits,
        "records_checked": len(records),
        "findings": findings,
        "status": "fail" if findings else "pass",
    }


class _Parser(argparse.ArgumentParser):
    def error(self, message: str) -> None:
        raise PreconditionError(message)


def main(argv: list[str] | None = None) -> int:
    parser = _Parser(description=__doc__)
    parser.add_argument(
        "--corpus",
        type=Path,
        default=None,
        metavar="DIR",
        help="Corpus checkout directory (default: <engine>/corpus).",
    )
    parser.add_argument(
        "--engine",
        type=Path,
        default=ROOT,
        metavar="DIR",
        help="Engine checkout directory (default: repository containing this script).",
    )
    parser.add_argument(
        "--expected-version",
        default=None,
        help="Override expected codegen release version (default: VERSION).",
    )
    parser.add_argument(
        "--expected-commit",
        default=None,
        help="Override expected 40-hex CODEGEN_COMMIT (default: scripts/regen_corpus_cpp.sh).",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        dest="emit_json",
        help="Print machine-readable JSON summary.",
    )
    raw_args = sys.argv[1:] if argv is None else list(argv)
    try:
        args = parser.parse_args(argv)
        engine = args.engine.resolve()
        corpus = (args.corpus if args.corpus is not None else engine / "corpus").resolve()
        report = check_corpus_pin(
            corpus,
            engine,
            expected_version=args.expected_version,
            expected_commit=args.expected_commit,
        )
    except PreconditionError as error:
        if "--json" in raw_args:
            print(
                json.dumps(
                    {"status": "not_compared", "reason": str(error), "findings": []},
                    sort_keys=True,
                )
            )
        else:
            print(f"NOT COMPARED: {error}")
            print("RESULT not_compared")
        return 2

    if args.emit_json:
        print(json.dumps(report, sort_keys=True))
    else:
        print(f"ENGINE_VERSION {report['engine_version']}")
        print(f"ENGINE_CODEGEN_COMMIT {report['engine_codegen_commit']}")
        versions = ",".join(report["corpus_versions"]) or "missing"
        commits = ",".join(report["corpus_commits"]) or "missing"
        print(f"CORPUS_CODEGEN_VERSION {versions}")
        print(f"CORPUS_CODEGEN_COMMIT {commits}")
        for finding in report["findings"]:
            print(f"FINDING {finding}")
        print(f"RESULT {report['status']}")
    return 1 if report["findings"] else 0


if __name__ == "__main__":
    raise SystemExit(main())


