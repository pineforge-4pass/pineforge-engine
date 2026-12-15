#!/usr/bin/env python3
"""Maintainer tool: refresh committed A29 base/inventory/ledger fixtures."""
from __future__ import annotations

import argparse
from functools import lru_cache
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys

import check_twin_parity as parity
from check_private_fixture_reads import is_removed, load_removed


ROOT = Path(__file__).resolve().parents[1]


def git(*args: str) -> str:
    result = subprocess.run(["git", "-C", str(ROOT), *args], text=True,
                            capture_output=True)
    if result.returncode:
        raise SystemExit(result.stderr.strip())
    return result.stdout


def assertion_lines(path: Path, revision: str | None = None) -> dict[int, list[str]]:
    relative = path.relative_to(ROOT).as_posix()
    source = git("show", f"{revision}:{relative}") if revision else path.read_text()
    # A citation belongs to this file alone. In particular, never mix a
    # historical source with headers from the current checkout.
    by_line: dict[int, list[str]] = {}
    for row in parity._extract_assertions_from(source, relative, None, set()):
        by_line.setdefault(row.line, []).append(row.text)
    return by_line


def covering_revision(preamble: str) -> str:
    marker = re.search(r"\bbase\s+`([^`\s]+)`", preamble)
    if marker:
        return marker[1]
    manifest = ROOT / "tests/twin_parity_base.json"
    if manifest.is_file():
        return json.loads(manifest.read_text()).get("base", parity.BASE)
    return parity.BASE


def rewrite_covering_lines(section: str, revision: str | None = None,
                           errors: list[str] | None = None) -> str:
    revision = revision or covering_revision(section)
    problems = errors if errors is not None else []
    private_paths = load_removed(ROOT)
    assertions = lru_cache(maxsize=None)(assertion_lines)
    pattern = re.compile(
        r"(?P<path>tests/(?:[\w-]+/)*test_[A-Za-z0-9_]+_l[4-9][A-Za-z0-9_]*\.cpp):"
        r"(?P<line>\d+)")

    def replace(match: re.Match[str]) -> str:
        path = ROOT / match["path"]
        line = int(match["line"])
        current = assertions(path)
        if line in current:
            return match[0]
        try:
            old = assertions(path, revision).get(line, [])
        except SystemExit as error:
            problems.append(f"{match[0]}: cannot read {revision}: {error}")
            return match[0]
        if len(old) != 1:
            problems.append(f"{match[0]}: {len(old)} assertions at {revision}: {'; '.join(old)}")
            return match[0]
        matches = [number for number, texts in current.items() for text in texts
                   if text == old[0]]
        if len(matches) == 1:
            return f"{match['path']}:{matches[0]}"
        problems.append(f"{match[0]}: {len(matches)} matches at HEAD for {old[0]}")
        return match[0]

    lines = []
    for line in section.splitlines(keepends=True):
        if not any(is_removed(match["path"], *private_paths) for match in pattern.finditer(line)):
            line = pattern.sub(replace, line)
        lines.append(line)
    if errors is None and problems:
        raise SystemExit("\n".join(problems))
    return "".join(lines)


def refresh_observable_rewrites(
    entries: dict[str, dict], tests_dir: Path, base_rows: dict[str, list[dict]]
) -> dict[str, dict]:
    if not isinstance(entries, dict):
        raise parity.ParityError("twin inventory observableRewrites must be an object")
    private_paths = load_removed(tests_dir.parent)
    rewrites = {}
    for name, entry in entries.items():
        rows = base_rows.get(name)
        if not rows:
            raise parity.ParityError("observable rewrite lacks base rows: " + name)
        reason = entry.get("reason") if isinstance(entry, dict) else None
        if not isinstance(reason, str):
            raise parity.ParityError("observable rewrite lacks a reason: " + name)
        rewrites[name] = {"baseAssertions": len(rows), "reason": reason}
        if parity.declared_private_twin(name, private_paths):
            continue
        try:
            twin = parity.find_twin(tests_dir, name)
            twin_rows = parity.extract_assertions(twin.read_text(), twin.name, root=tests_dir)
        except parity.MissingLocalIncludeError as error:
            # The checker skips a pinned family when the private fixtures are
            # absent. Its twin cannot be read here either, so the committed
            # evidence stays; a run with the fixtures recomputes it.
            evidence = {field: entry[field] for field in
                        ("twin", "twinAssertions", "twinAssertionSha256") if field in entry}
            if (parity.private_fixtures_overlay() or len(evidence) != 3
                    or not parity.has_pinned_private_row(tests_dir.parent, name)):
                raise parity.ParityError(
                    f"cannot refresh observable rewrite {name}: {error}") from error
            print(f"KEPT, private fixtures not present: observable rewrite {name}")
            rewrites[name].update(evidence)
            continue
        except (OSError, UnicodeError, parity.ParityError) as error:
            raise parity.ParityError(
                f"cannot refresh observable rewrite {name}: {error}") from error
        rewrites[name].update({
            "twin": twin.name,
            "twinAssertions": len(twin_rows),
            "twinAssertionSha256": parity._assertion_digest(twin_rows),
        })
    return rewrites


def serialize_inventory(inventory: dict) -> str:
    return json.dumps(inventory, indent=2, sort_keys=True) + "\n"


def refresh_identity_row(section: str) -> str:
    location = "tests/test_pending_order_identity.cpp:93-463"
    prefix = (
        f"| {location} | 97 CHECKs | "
        "retired pending-owner/OCA mutation matrix | the base drives the deleted "
        "PendingOrder book and private matcher directly; the switched twin uses "
        "real source commands and observes request incarnations, OCA identity, "
        "trade rows and live lots | ")
    # The original evidence precedes any copy appended by an earlier refresh.
    lines = []
    found = False
    for line in section.splitlines():
        row = parity.TABLE_ROW.match(line.strip())
        cells = parity.split_markdown_cells(row["body"]) if row else []
        if len(cells) != 5 or cells[0] != location:
            lines.append(line)
        elif not found:
            lines.append(prefix + cells[-1] + " |")
            found = True
    if found:
        return "\n".join(lines)

    identity_twin = ROOT / "tests/test_pending_order_identity_l4d.cpp"
    identity_lines = list(assertion_lines(identity_twin))
    if len(identity_lines) < 3:
        raise SystemExit("pending-order identity twin lacks public assertions")
    return section.rstrip() + "\n" + prefix + (
        f"tests/test_pending_order_identity_l4d.cpp:{identity_lines[0]} public request identity; "
        f"tests/test_pending_order_identity_l4d.cpp:{identity_lines[1]} public incarnation; "
        f"tests/test_pending_order_identity_l4d.cpp:{identity_lines[2]} public cohort identity |")


def refresh_ledger(ledger: str, errors: list[str] | None = None) -> str:
    start = ledger.find(parity.APPENDIX_HEADING)
    if start < 0:
        raise SystemExit("source ledger lacks Appendix 5")
    section = ledger[start:]
    ending = "\n"
    following = re.search(r"^##\s+", section[len(parity.APPENDIX_HEADING):], re.M)
    if following:
        end = len(parity.APPENDIX_HEADING) + following.start()
        section = section[:end]
        ending = ledger[start + len(section.rstrip()):]
    revision = covering_revision(ledger[:start])
    section = rewrite_covering_lines(refresh_identity_row(section), revision, errors)
    preamble = (
        "# R4-D twin-parity ledger (repo-local CI fixture)\n\n"
        "Extracted from the root-approved deletion ledger for base `" + revision
        + "`. This file is consumed directly by CI; it has no campaign-path dependency.\n\n")
    return preamble + section.rstrip() + ending


def collect_base_tests(path: Path, names: list[str]) -> dict[str, dict]:
    try:
        record = path.read_text()
    except FileNotFoundError:
        tests = {}
    else:
        tests = json.loads(record)["tests"]

    for name in names:
        if name in tests:
            continue
        source_path = f"tests/{name}.cpp"
        try:
            source = git("show", f"{parity.BASE}:{source_path}")
            rows = parity.extract_assertions(source, source_path)
        except (SystemExit, parity.ParityError) as error:
            if (isinstance(error, parity.MissingLocalIncludeError)
                    and is_removed(error.missing_path, *load_removed(ROOT))):
                test_name = Path(name).name
                raise SystemExit(
                    f"cannot read base assertions for {test_name}: "
                    "missing declared private include") from None
            raise SystemExit(f"cannot read base assertions for {name}: {error}") from error
        tests[name] = {
            "base": parity.BASE,
            "sourceSha256": hashlib.sha256(source.encode()).hexdigest(),
            "assertions": [{"line": row.line, "text": row.text} for row in rows],
        }
    return tests


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--inventory", type=Path, required=True)
    parser.add_argument("--ledger", type=Path, required=True)
    args = parser.parse_args()
    inventory = json.loads(args.inventory.read_text())
    inventory["schema"] = "pineforge-r4-d-twin-inventory/v2"
    inventory["base"] = parity.BASE
    names = [name for name in inventory["removed"] if name not in parity.A24_NAMES]
    base_path = ROOT / "tests/twin_parity_base.json"
    tests = collect_base_tests(base_path, names)
    try:
        inventory["observableRewrites"] = refresh_observable_rewrites(
            inventory.get("observableRewrites", {}), ROOT / "tests",
            {name: test["assertions"] for name, test in tests.items()},
        )
    except parity.ParityError as error:
        raise SystemExit(str(error)) from error
    tree = git("rev-parse", parity.BASE + "^{tree}").strip()
    manifest = {
        "schema": "pineforge-r4-d-twin-base/v2",
        "base": parity.BASE,
        "tree": tree,
        "assertionSyntax": "CHECK*/REQUIRE*/EXPECT*/assert; definitions excluded",
        "tests": tests,
    }
    errors: list[str] = []
    ledger = refresh_ledger(args.ledger.read_text(), errors)
    (ROOT / "tests/twin_parity_inventory.json").write_text(serialize_inventory(inventory))
    base_path.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
    (ROOT / "tests/twin_parity_ledger.md").write_text(ledger)
    if errors:
        print("\n".join(errors), file=sys.stderr)
        return 1
    print("wrote repo-local twin parity fixtures for", len(names), "tests")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
