#!/usr/bin/env python3
"""Compare each corpus reference's recorded sourceArtifactHash with strategy.pine.

Runs in REPORT mode by default (exit 0 while printing every mismatch, missing
hash, conflict, malformed hash, or missing source). Pass ``--strict`` (off by
default) to exit 1 when any probe fails to match its recorded
``sourceArtifactHash``.

Exit 0: report mode completed, or strict mode passed with all probes matching.
Exit 1: strict mode found one or more non-matching probes.
Exit 2: NOT COMPARED (missing/uninitialized corpus, no validation probes, or
        invalid arguments).
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
HEX64_RE = re.compile(r"[0-9a-f]{64}")
LFS_VERSION = b"version https://git-lfs.github.com/spec/v1"
TARGET_KEY = "sourceArtifactHash"
PROBE_JSON_FILES = ("metrics.json", "meta.json", "inputs.json")


class PreconditionError(Exception):
    """Check could not run (exit 2, NOT COMPARED)."""


@dataclass(frozen=True)
class ProbeResult:
    probe: str
    status: str  # match | mismatch | missing_hash | missing_source | malformed | conflict
    recorded: str | None
    actual: str | None
    source: str | None
    detail: str | None = None


def _unique_object(pairs: list[tuple]) -> dict:
    result: dict = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON key {key!r}")
        result[key] = value
    return result


def _is_local_regular_file(root: Path, path: Path) -> bool:
    if path.is_symlink():
        return False
    try:
        resolved = path.resolve()
        if not resolved.is_relative_to(root.resolve()):
            return False
    except OSError:
        return False
    return path.is_file()


def _sha256_file(path: Path) -> str:
    with path.open("rb") as stream:
        head = stream.read(len(LFS_VERSION))
        if head == LFS_VERSION:
            raise ValueError("Git-LFS pointer is not materialized")
        digest = hashlib.sha256()
        digest.update(head)
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _normalize_hash(raw: object) -> tuple[str | None, str | None]:
    if not isinstance(raw, str):
        return None, f"expected hex string, got {type(raw).__name__}"
    cleaned = raw.strip()
    if cleaned.lower().startswith("sha256:"):
        cleaned = cleaned[len("sha256:"):].strip()
    lowered = cleaned.lower()
    if not HEX64_RE.fullmatch(lowered):
        return None, f"malformed sha256 value {raw!r}"
    return lowered, None


def _collect_key_values(
    value: object, prefix: str, found: list[tuple[str, object]]
) -> None:
    if isinstance(value, dict):
        for key, item in value.items():
            path = f"{prefix}:{key}" if ":" not in prefix else f"{prefix}.{key}"
            if key == TARGET_KEY:
                found.append((path, item))
            elif isinstance(item, (dict, list)):
                _collect_key_values(item, path, found)
    elif isinstance(value, list):
        for index, item in enumerate(value):
            if isinstance(item, (dict, list)):
                _collect_key_values(item, f"{prefix}[{index}]", found)


def _read_optional_json(root: Path, path: Path) -> tuple[object | None, str | None]:
    if not path.exists() and not path.is_symlink():
        return None, None
    if not _is_local_regular_file(root, path):
        return None, f"{path.name}: not a local regular file"
    try:
        parsed = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=_unique_object)
    except (OSError, ValueError) as error:
        return None, f"{path.name}: {error}"
    return parsed, None


def _root_manifest_hashes(corpus: Path) -> dict[str, list[tuple[str, object]]]:
    """Collect any per-probe sourceArtifactHash recorded in top-level manifests."""
    by_key: dict[str, list[tuple[str, object]]] = {}

    manifest, _ = _read_optional_json(corpus, corpus / "run_manifest.json")
    if isinstance(manifest, dict):
        direct = manifest.get("sourceArtifactHashes")
        if isinstance(direct, dict):
            for name, value in direct.items():
                if isinstance(name, str):
                    by_key.setdefault(name, []).append(
                        (f"run_manifest.json:sourceArtifactHashes[{name!r}]", value)
                    )
        for section in ("probes", "references"):
            mapping = manifest.get(section)
            if isinstance(mapping, dict):
                for name, entry in mapping.items():
                    if isinstance(name, str) and isinstance(entry, dict) and TARGET_KEY in entry:
                        by_key.setdefault(name, []).append(
                            (f"run_manifest.json:{section}[{name!r}].{TARGET_KEY}", entry[TARGET_KEY])
                        )

    owned, _ = _read_optional_json(corpus, corpus / "owned_strategies.json")
    if isinstance(owned, dict) and isinstance(owned.get("entries"), list):
        for entry in owned["entries"]:
            if not isinstance(entry, dict):
                continue
            slug = entry.get("corpus_id")
            if not isinstance(slug, str) or not slug:
                continue
            if TARGET_KEY in entry:
                by_key.setdefault(slug, []).append(
                    (f"owned_strategies.json:{slug}.{TARGET_KEY}", entry[TARGET_KEY])
                )
            artifacts = entry.get("artifacts")
            if isinstance(artifacts, dict) and TARGET_KEY in artifacts:
                by_key.setdefault(slug, []).append(
                    (
                        f"owned_strategies.json:{slug}.artifacts.{TARGET_KEY}",
                        artifacts[TARGET_KEY],
                    )
                )
    return by_key


def _inspect_probe(
    corpus: Path,
    probe_dir: Path,
    root_hashes: dict[str, list[tuple[str, object]]],
) -> ProbeResult:
    rel = probe_dir.relative_to(corpus).as_posix()
    slug = probe_dir.name
    pine_path = probe_dir / "strategy.pine"

    actual: str | None = None
    source_error: str | None = None
    if not _is_local_regular_file(corpus, pine_path):
        source_error = "strategy.pine is missing or not a local regular file"
    else:
        try:
            actual = _sha256_file(pine_path)
        except (OSError, ValueError) as error:
            source_error = f"cannot hash strategy.pine: {error}"

    found: list[tuple[str, object]] = []
    json_errors: list[str] = []
    seen_paths: set[Path] = set()
    candidate_files: list[tuple[str, Path]] = [
        (name, probe_dir / name) for name in PROBE_JSON_FILES
    ]
    inputs_doc, inputs_err = _read_optional_json(corpus, probe_dir / "inputs.json")
    if isinstance(inputs_doc, dict):
        tv_metrics = inputs_doc.get("tv_metrics_json")
        if isinstance(tv_metrics, str) and tv_metrics.strip():
            custom = probe_dir / tv_metrics.strip()
            candidate_files.append((tv_metrics.strip(), custom))

    for label, path in candidate_files:
        try:
            resolved = path.resolve()
        except OSError:
            resolved = path
        if resolved in seen_paths:
            continue
        seen_paths.add(resolved)
        if label == "inputs.json":
            parsed, err = inputs_doc, inputs_err
        else:
            parsed, err = _read_optional_json(corpus, path)
        if err is not None:
            json_errors.append(err)
            continue
        if parsed is not None:
            _collect_key_values(parsed, label, found)

    for key in (rel, slug):
        found.extend(root_hashes.get(key, ()))

    if source_error is not None:
        return ProbeResult(
            probe=rel,
            status="missing_source",
            recorded=None,
            actual=None,
            source=found[0][0] if found else None,
            detail=source_error,
        )

    if not found:
        if json_errors:
            return ProbeResult(
                probe=rel,
                status="malformed",
                recorded=None,
                actual=actual,
                source=None,
                detail="; ".join(json_errors),
            )
        return ProbeResult(
            probe=rel,
            status="missing_hash",
            recorded=None,
            actual=actual,
            source=None,
            detail="no sourceArtifactHash recorded",
        )

    normalized_entries: list[tuple[str, str]] = []
    for location, raw_value in found:
        digest, err = _normalize_hash(raw_value)
        if err is not None or digest is None:
            return ProbeResult(
                probe=rel,
                status="malformed",
                recorded=str(raw_value),
                actual=actual,
                source=location,
                detail=f"{location}: {err}",
            )
        normalized_entries.append((location, digest))

    distinct = sorted({digest for _, digest in normalized_entries})
    if len(distinct) > 1:
        pairs = ", ".join(f"{loc}={digest}" for loc, digest in normalized_entries)
        return ProbeResult(
            probe=rel,
            status="conflict",
            recorded=distinct[0],
            actual=actual,
            source=normalized_entries[0][0],
            detail=f"conflicting sourceArtifactHash values: {pairs}",
        )

    recorded = distinct[0]
    source_loc = normalized_entries[0][0]
    if recorded == actual:
        return ProbeResult(
            probe=rel,
            status="match",
            recorded=recorded,
            actual=actual,
            source=source_loc,
        )
    return ProbeResult(
        probe=rel,
        status="mismatch",
        recorded=recorded,
        actual=actual,
        source=source_loc,
        detail=(
            f"{source_loc} recorded {recorded} differs from "
            f"strategy.pine sha256 {actual}"
        ),
    )


def inspect_corpus(corpus: Path) -> dict:
    """Inspect every probe under <corpus>/validation and summarize hash checks."""
    corpus = Path(corpus).resolve()
    if not corpus.is_dir():
        raise PreconditionError(f"corpus directory does not exist: {corpus}")
    validation = corpus / "validation"
    if validation.is_symlink() or not validation.is_dir():
        raise PreconditionError(f"corpus validation directory is missing: {validation}")
    probe_dirs = [
        path for path in sorted(validation.iterdir())
        if not path.is_symlink() and path.is_dir()
    ]
    if not probe_dirs:
        raise PreconditionError(f"no probe directories found under {validation}")

    root_hashes = _root_manifest_hashes(corpus)
    results = [_inspect_probe(corpus, probe_dir, root_hashes) for probe_dir in probe_dirs]
    counts = {
        "probes": len(results),
        "match": 0,
        "mismatch": 0,
        "missing_hash": 0,
        "missing_source": 0,
        "malformed": 0,
        "conflict": 0,
    }
    for item in results:
        counts[item.status] += 1
    return {
        "corpus": str(corpus),
        "counts": counts,
        "results": results,
    }


def non_matching_results(report: dict) -> list[ProbeResult]:
    return [item for item in report["results"] if item.status != "match"]


def summary_line(report: dict, *, strict: bool = False) -> str:
    counts = report["counts"]
    mode = "strict" if strict else "report"
    return (
        f"SOURCE_HASH mode={mode} probes={counts['probes']} "
        f"match={counts['match']} mismatch={counts['mismatch']} "
        f"missing_hash={counts['missing_hash']} "
        f"missing_source={counts['missing_source']} "
        f"malformed={counts['malformed']} conflict={counts['conflict']}"
    )


def strict_findings(report: dict) -> list[str]:
    findings: list[str] = []
    for item in non_matching_results(report):
        reason = item.detail or item.status
        findings.append(f"source_hash {item.probe}: {item.status}: {reason}")
    return findings


class _Parser(argparse.ArgumentParser):
    def error(self, message: str) -> None:
        raise PreconditionError(message)


def main(argv: list[str] | None = None) -> int:
    parser = _Parser(description=__doc__)
    parser.add_argument(
        "--corpus",
        type=Path,
        default=ROOT / "corpus",
        metavar="DIR",
        help="Corpus checkout directory (default: <engine>/corpus).",
    )
    parser.add_argument(
        "--strict",
        action="store_true",
        default=False,
        help="Fail (exit 1) if any probe does not match its recorded sourceArtifactHash "
             "(default: off; report mode exits 0).",
    )
    parser.add_argument(
        "--verbose",
        action="store_true",
        default=False,
        help="Print a PROBE line for matching probes as well as non-matching ones.",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        dest="emit_json",
        help="Print machine-readable JSON output.",
    )
    raw_args = sys.argv[1:] if argv is None else list(argv)
    try:
        args = parser.parse_args(argv)
        report = inspect_corpus(args.corpus)
    except PreconditionError as error:
        if "--json" in raw_args:
            print(
                json.dumps(
                    {"status": "not_compared", "reason": str(error), "counts": {}},
                    sort_keys=True,
                )
            )
        else:
            print(f"NOT COMPARED: {error}")
            print("RESULT not_compared")
        return 2

    non_matches = non_matching_results(report)
    if args.strict and non_matches:
        verdict = "fail"
        code = 1
    elif non_matches:
        verdict = "report"
        code = 0
    else:
        verdict = "ok"
        code = 0

    if args.emit_json:
        payload = {
            "mode": "strict" if args.strict else "report",
            "corpus": report["corpus"],
            "counts": report["counts"],
            "result": verdict,
            "probes": [
                {
                    "probe": item.probe,
                    "status": item.status,
                    "recorded": item.recorded,
                    "actual": item.actual,
                    "source": item.source,
                    "detail": item.detail,
                }
                for item in report["results"]
                if args.verbose or item.status != "match"
            ],
        }
        print(json.dumps(payload, sort_keys=True))
    else:
        print(f"MODE {'strict' if args.strict else 'report'}")
        print(f"CORPUS {report['corpus']}")
        for item in report["results"]:
            if not args.verbose and item.status == "match":
                continue
            print(
                f"PROBE {item.probe} {item.status} "
                f"recorded={item.recorded or '-'} "
                f"actual={item.actual or '-'} "
                f"source={item.source or '-'}"
            )
        print(summary_line(report, strict=args.strict))
        print(f"RESULT {verdict}")
    return code


if __name__ == "__main__":
    raise SystemExit(main())


