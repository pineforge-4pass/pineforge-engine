#!/usr/bin/env python3
"""Check literal parity between ab9714be tests and switched-route twins.

All inputs needed by CI are committed in ``tests/``. The immutable-base
manifest records every CHECK/REQUIRE/EXPECT/assert invocation (definitions are
not assertions), the inventory identifies the required twins, and the ledger
records the narrowly unobservable owner-private rows. No ambient Git history
or campaign checkout is consulted by this checker.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import re
import sys
from typing import Callable, Iterable

from check_private_fixture_reads import is_removed, load_removed
from private_fixture_policy import fixture_revision, private_fixtures_overlay

ROOT = Path(__file__).resolve().parents[1]
BASE = "ab9714beccb62b796c122cf68986ec9e7dbf4a67"
BASE_MANIFEST = ROOT / "tests/twin_parity_base.json"
INVENTORY = ROOT / "tests/twin_parity_inventory.json"
LEDGER = ROOT / "tests/twin_parity_ledger.md"

# Patched to the generated fixture bytes by the landing. Keeping these pins in
# executable code means a ledger/inventory rewrite cannot silently redefine
# what the guard proves.
BASE_MANIFEST_SHA256 = "1d58b7760903fadb000f80bb59948086879302a25e3e89f99a771a69934af5a0"
INVENTORY_SHA256 = "f8a4a3c150efd956f769b1cfcfd62c2e8df801bf2d94f7cac535f7013c47ca2a"
LEDGER_SHA256 = "1d8e61228d1395cd3002cdfdda9fbc56eeed67f76b8b58a4982cf4208d30c833"

APPENDIX_HEADING = "## Appendix 5 — CHECK-parity unobservable literal ledger"
TABLE_HEADING = "| base file:line | CHECK text | reason unobservable | covering twin row |"
RANGE_TABLE_HEADING = (
    "| base file:range | CHECK count | helper/group | reason unobservable | "
    "covering twin rows |")
ASSERTION_NAME = re.compile(
    r"\b((?:(?:CHECK|REQUIRE|EXPECT)(?:_[A-Za-z0-9_]+)?)|assert)\s*\(")
DIRECTIVE = re.compile(r"^\s*#\s*define\b")
LOCAL_INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*"([^"\n]+)"[ \t]*\r?$', re.M)
TABLE_ROW = re.compile(r"^\|(?P<body>.*)\|\s*$")
COVERING_ROW = re.compile(
    r"(?P<path>tests/test_[A-Za-z0-9_]+_l[4-9][A-Za-z0-9_]*\.cpp):"
    r"(?P<line>\d+)(?:\s|$)")
NOT_PUBLIC_STATEMENT = re.compile(
    r"(?P<path>tests/test_[A-Za-z0-9_]+\.cpp) is not in the public tree")
DOCUMENTATION_ONLY = "documentation only (base family outside the twin inventory)"

A24_NAMES = frozenset({
    "test_chart_tf_security_split_feed", "test_get_input_source",
    "test_htf_chart_close_completion", "test_htf_weekly_lookahead",
    "test_live_abort", "test_ltf_buffer_no_leak",
    "test_ltf_lookahead_first_bucket", "test_market_admission_decisions",
    "test_oanda_lazy_close", "test_security_lower_tf_input_passthrough",
    "test_security_lower_tf_script_bound",
    "test_security_range_start_bucket_gating",
    "test_security_range_start_na_warmup", "test_security_tf_validation",
    "test_security_validation_throws", "test_split_feed_partial_bucket",
    "test_syminfo_metadata", "test_timeframe",
})

# DELTA P1-9: these files used to share one one-CHECK body. Each replacement
# must carry a meaningful assertion set and a distinct implementation body.
RESTORED_CLONE_TWINS = frozenset({
    "test_close_id_retires_ledger", "test_frozen_market_instruction",
    "test_market_admission_matrix", "test_market_admission_state",
    "test_pending_order_core", "test_pending_placement_receipts",
    "test_pending_quantity_intent", "test_pine_transaction_settlement",
    "test_placement_facts", "test_settlement_observation_boundary",
    "test_stop_decline_continue_path", "test_taro_mc_close_residue",
})
MIN_RESTORED_ASSERTIONS = 5


class ParityError(ValueError):
    """Committed parity evidence is absent or inconsistent."""


class MissingLocalIncludeError(ParityError):
    """A quoted same-directory include names a file that is not present."""

    def __init__(self, source: str, include_name: str, missing_path: str) -> None:
        self.source = source
        self.include_name = include_name
        self.missing_path = missing_path
        super().__init__(f"missing local include in {source}: {include_name}")


@dataclass(frozen=True)
class AssertionLiteral:
    path: str
    line: int
    text: str

    @property
    def location(self) -> str:
        return self.path + ":" + str(self.line)


@dataclass(frozen=True)
class LedgerLiteral:
    location: str
    text: str
    reason: str
    covering: str


@dataclass(frozen=True)
class RangeLedgerLiteral:
    path: str
    first_line: int
    last_line: int
    count: int
    group: str
    reason: str
    covering: str

    @property
    def location(self) -> str:
        return f"{self.path}:{self.first_line}-{self.last_line}"


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def require_fixture(path: Path, expected: str, label: str) -> None:
    if not path.is_file():
        raise ParityError(label + " is missing: " + str(path))
    actual = sha256(path)
    if expected == "TO_BE_PINNED" or actual != expected:
        raise ParityError(f"{label} digest changed: expected {expected}, got {actual}")


def normalize(value: str) -> str:
    return re.sub(r"\s+", " ", value.replace("\\|", "|").strip())


_LITERAL_TOKEN = re.compile(
    r'''"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|'''
    r'''\b(?:true|false|nullptr)\b|'''
    r'''\b(?:[A-Za-z_]\w*::)+[A-Za-z_]\w*\b|'''
    r'''(?<![A-Za-z_])(?:0[xX][0-9A-Fa-f']+|0[bB][01']+|'''
    r'''(?:\d[\d']*(?:\.\d[\d']*)?|\.\d[\d']+)(?:[eE][+-]?\d+)?)'''
    r'''(?:[uUlLfF]+)?''')


def literal_signature(value: str) -> tuple[str, ...]:
    """Return assertion kind plus source literals, independent of facade names.

    A29 permits owner-private reads to be rewritten to public projections.  A
    text-only comparison would reject those legitimate rewrites, while a count
    accepts ``CHECK(true)``.  This signature pins the macro kind and every
    string/numeric/bool/scoped-enum literal in source order; literal-free rows
    still require an exact expression match.
    """
    name = ASSERTION_NAME.search(value)
    kind = name.group(1) if name else ""
    tokens = [kind]
    for match in _LITERAL_TOKEN.finditer(value):
        token = match.group(0)
        if re.fullmatch(r"(?:0[xX][0-9A-Fa-f']+|0[bB][01']+|(?:\d[\d']*"
                        r"(?:\.\d[\d']*)?|\.\d[\d']+)(?:[eE][+-]?\d+)?)"
                        r"(?:[uUlLfF]+)?", token):
            token = re.sub(r"[uUlLfF]+$", "", token.replace("'", ""))
        tokens.append(token)
    return tuple(tokens)


def _is_digit_separator(text: str, index: int) -> bool:
    if text[index] != "'" or index == 0 or index + 1 >= len(text):
        return False
    return (text[index - 1] in "0123456789abcdefABCDEF"
            and text[index + 1] in "0123456789abcdefABCDEF")


def _mask_comments(text: str) -> str:
    result: list[str] = []
    index = 0
    state = "code"
    quote = ""
    while index < len(text):
        char = text[index]
        following = text[index + 1] if index + 1 < len(text) else ""
        if state == "code":
            if char == "/" and following == "/":
                state = "line"; result.extend("  "); index += 2; continue
            if char == "/" and following == "*":
                state = "block"; result.extend("  "); index += 2; continue
            if char in ('"', "'") and not _is_digit_separator(text, index):
                state = "string"; quote = char
            result.append(char)
        elif state == "line":
            result.append("\n" if char == "\n" else " ")
            if char == "\n": state = "code"
        elif state == "block":
            if char == "*" and following == "/":
                result.extend("  "); index += 2; state = "code"; continue
            result.append("\n" if char == "\n" else " ")
        else:
            result.append(char if char in (quote, "\\") else
                          ("\n" if char == "\n" else " "))
            if char == "\\" and index + 1 < len(text):
                result.append("\n" if text[index + 1] == "\n" else " ")
                index += 2; continue
            if char == quote: state = "code"
        index += 1
    return "".join(result)


def _line_of(text: str, offset: int) -> int:
    return text.count("\n", 0, offset) + 1


def _balanced_call(text: str, start: int) -> int:
    open_at = text.find("(", start)
    if open_at < 0:
        raise ParityError("assertion macro has no opening parenthesis")
    depth = 0
    state = "code"
    quote = ""
    at = open_at
    while at < len(text):
        char = text[at]
        if state == "code":
            if char in ('"', "'") and not _is_digit_separator(text, at):
                state = "string"; quote = char
            elif char == "(": depth += 1
            elif char == ")":
                depth -= 1
                if depth == 0: return at + 1
        else:
            if char == "\\": at += 2; continue
            if char == quote: state = "code"
        at += 1
    raise ParityError("unbalanced assertion invocation")


def _resolve_source_path(path: str, root: Path | None) -> Path | None:
    candidate = Path(path)
    if candidate.is_absolute():
        return candidate.resolve() if candidate.parent.is_dir() else None
    if root is not None:
        rooted = root / candidate
        return rooted.resolve() if rooted.parent.is_dir() else None
    if candidate.is_file():
        return candidate.resolve()
    repo_candidate = ROOT / candidate
    if repo_candidate.is_file():
        return repo_candidate.resolve()
    return None


def _resolve_local_include(
    base_dir: Path, include_name: str, includer: str = ""
) -> Path | None:
    inc_path = Path(include_name)
    if inc_path.is_absolute():
        return None
    resolved_base = base_dir.resolve()
    target = (resolved_base / inc_path).resolve()
    if target.parent != resolved_base:
        return None
    if not target.is_file():
        source = includer or str(resolved_base)
        missing_path = (
            str(Path(includer).parent / target.name) if includer else str(target)
        )
        raise MissingLocalIncludeError(source, include_name, missing_path)
    return target


def _extract_assertions_from(
    text: str,
    path: str,
    base_dir: Path | None,
    visited: set[Path],
) -> list[AssertionLiteral]:
    masked = _mask_comments(text)
    events: list[tuple[int, str, re.Match[str]]] = []
    for match in ASSERTION_NAME.finditer(masked):
        events.append((match.start(), "assertion", match))
    if base_dir is not None:
        for match in LOCAL_INCLUDE.finditer(masked):
            events.append((match.start(), "include", match))
    events.sort(key=lambda item: item[0])

    found: list[AssertionLiteral] = []
    for _, kind, match in events:
        if kind == "include" and base_dir is not None:
            include_name = text[match.start(1):match.end(1)]
            target = _resolve_local_include(base_dir, include_name, path)
            if target is None or target in visited:
                continue
            visited.add(target)
            include_path = str(Path(path).parent / target.name)
            found.extend(_extract_assertions_from(
                target.read_text(), include_path, base_dir, visited))
            continue
        line_start = masked.rfind("\n", 0, match.start()) + 1
        if DIRECTIVE.match(masked[line_start:match.start()]):
            continue
        end = _balanced_call(masked, match.start())
        found.append(AssertionLiteral(path, _line_of(masked, match.start()),
                                      normalize(text[match.start():end])))
    return found


def extract_assertions(text: str, path: str, *,
                       root: Path | None = None) -> list[AssertionLiteral]:
    source = _resolve_source_path(path, root)
    base_dir = source.parent if source is not None else None
    visited: set[Path] = {source} if source is not None else set()
    return _extract_assertions_from(text, path, base_dir, visited)


extract_checks = extract_assertions


def split_markdown_cells(body: str) -> list[str]:
    cells: list[str] = []
    value: list[str] = []
    escaped = False
    for char in body:
        if escaped:
            value.append(char); escaped = False
        elif char == "\\":
            escaped = True; value.append(char)
        elif char == "|":
            cells.append("".join(value).strip()); value = []
        else:
            value.append(char)
    cells.append("".join(value).strip())
    return cells


def read_appendix(ledger: Path) -> tuple[
        dict[tuple[str, str], LedgerLiteral],
        dict[tuple[str, int, int], RangeLedgerLiteral]]:
    text = ledger.read_text()
    start = text.find(APPENDIX_HEADING)
    if start < 0:
        raise ParityError("twin ledger lacks Appendix 5")
    section = text[start + len(APPENDIX_HEADING):]
    next_heading = re.search(r"^##\s+", section, re.M)
    if next_heading: section = section[:next_heading.start()]
    if TABLE_HEADING not in section:
        raise ParityError("Appendix 5 lacks the required exact-row heading")
    rows: dict[tuple[str, str], LedgerLiteral] = {}
    ranges: dict[tuple[str, int, int], RangeLedgerLiteral] = {}
    for raw in section.splitlines():
        match = TABLE_ROW.match(raw.strip())
        if not match: continue
        cells = split_markdown_cells(match.group("body"))
        if cells[0].lower() in ("base file:line", "base file:range") \
                or cells[0].startswith("---"):
            continue
        if len(cells) == 5:
            location, count_text, group, reason, covering = cells
            location_match = re.fullmatch(
                r"(?P<path>tests/test_[A-Za-z0-9_]+\.cpp):"
                r"(?P<first>\d+)-(?P<last>\d+)", location)
            count_match = re.fullmatch(r"(?P<count>\d+) CHECKs?", count_text)
            if not location_match or not count_match:
                raise ParityError("Appendix 5 has invalid range row: " + raw)
            first, last = int(location_match["first"]), int(location_match["last"])
            count = int(count_match["count"])
            if first <= 0 or last < first or count <= 0 or not group or not reason or not covering:
                raise ParityError("Appendix 5 range row is incomplete: " + raw)
            key = (location_match["path"], first, last)
            if key in ranges: raise ParityError("Appendix 5 duplicates range: " + location)
            ranges[key] = RangeLedgerLiteral(key[0], first, last, count,
                                              group, reason, covering)
            continue
        if len(cells) != 4: continue
        location, assertion, reason, covering = cells
        if not re.fullmatch(r"tests/test_[A-Za-z0-9_]+\.cpp:\d+", location):
            raise ParityError("Appendix 5 has invalid base location: " + location)
        if not assertion or not reason or not covering:
            raise ParityError("Appendix 5 row is incomplete: " + raw)
        key = (location, normalize(assertion))
        if key in rows: raise ParityError("Appendix 5 duplicates literal: " + location)
        rows[key] = LedgerLiteral(location, key[1], reason, covering)
    return rows, ranges


def inventory_names(inventory: Path, *, families: Iterable[str] | None = None) -> list[str]:
    data = json.loads(inventory.read_text())
    if data.get("base") != BASE:
        raise ParityError("twin inventory does not pin " + BASE)
    if families is None:
        names = data.get("removed")
    else:
        declared = data.get("families")
        if not isinstance(declared, dict):
            raise ParityError("twin inventory has no family map")
        names = []
        for family in families:
            members = declared.get(family)
            if not isinstance(members, list) or not all(isinstance(n, str) for n in members):
                raise ParityError("twin inventory has no string family: " + family)
            names.extend(members)
    if not isinstance(names, list) or not all(isinstance(name, str) for name in names):
        raise ParityError("twin inventory has no string removed list")
    if len(names) != len(set(names)):
        raise ParityError("twin inventory has duplicate names")
    return [name for name in names if name not in A24_NAMES]


def load_base_manifest(path: Path) -> dict[str, list[AssertionLiteral]]:
    data = json.loads(path.read_text())
    if data.get("schema") != "pineforge-r4-d-twin-base/v2" or data.get("base") != BASE:
        raise ParityError("unknown twin base manifest")
    tests = data.get("tests")
    if not isinstance(tests, dict): raise ParityError("twin base manifest has no tests")
    result: dict[str, list[AssertionLiteral]] = {}
    for name, row in tests.items():
        assertions = row.get("assertions") if isinstance(row, dict) else None
        if not isinstance(assertions, list):
            raise ParityError("base manifest row has no assertions: " + name)
        path_name = "tests/" + name + ".cpp"
        parsed: list[AssertionLiteral] = []
        for assertion in assertions:
            if (not isinstance(assertion, dict)
                    or not isinstance(assertion.get("line"), int)
                    or not isinstance(assertion.get("text"), str)):
                raise ParityError("invalid base assertion row: " + name)
            parsed.append(AssertionLiteral(path_name, assertion["line"],
                                           normalize(assertion["text"])))
        result[name] = parsed
    return result


def find_twin(tests: Path, name: str) -> Path:
    matches = sorted(tests.glob(name + "_l4*.cpp"))
    if len(matches) != 1:
        if not matches: raise ParityError("missing A29 twin: tests/" + name + "_l4*.cpp")
        raise ParityError("ambiguous A29 twins for " + name + ": "
                          + ", ".join(path.name for path in matches))
    return matches[0]


PRIVATE_FIXTURE_ROWS_FILE = "tests/private_fixture_rows.txt"


def private_fixture_rows(root: Path) -> frozenset[str]:
    """The pinned private-fixture ctest rows (tests/private_fixture_rows.txt)."""
    path = root / PRIVATE_FIXTURE_ROWS_FILE
    if not path.is_file():
        return frozenset()
    return frozenset(line.strip() for line in path.read_text().splitlines()
                     if line.strip() and not line.startswith("//"))


def _has_pinned_private_row(rows: frozenset[str], name: str) -> bool:
    return name in rows or any(
        re.fullmatch(re.escape(name) + r"_l4\w*", row) for row in rows)


def has_pinned_private_row(root: Path, name: str) -> bool:
    """Whether a family's base name or a <name>_l4* twin row is pinned."""
    rows = private_fixture_rows(root)
    return bool(rows) and _has_pinned_private_row(rows, name)


def removed_private_test(root: Path, name: str) -> str:
    """The removed, pinned source this family reads; '' when nothing is removed.

    Two shapes reach here, both pinned rows of tests/private_fixture_rows.txt:

    - tests/<name>.cpp (the base source) is gone and the row's own name or a
      <name>_l4* switched-route twin row is pinned; and
    - tests/<name>.cpp survives but its only twin tests/<name>_l4*.cpp is
      gone -- the private-fixture removals take whole family directories, so
      a surviving base source can sit beside a removed twin -- and that twin's
      row is pinned. The twin is the family's switched-route evidence; without
      it the pair cannot be enforced, so the family is named in the skip
      report exactly as a removed base source is.

    The pair is enforced exactly as before whenever the file is present. A
    removed file without a pinned row -- or a tree with no pin file, as in the
    mutation self-test's synthetic roots -- keeps failing closed.
    """
    rows = private_fixture_rows(root)
    if not rows:
        return ""
    base = name + ".cpp"
    if (root / "tests" / base).is_file():
        if sorted((root / "tests").glob(name + "_l4*.cpp")):
            return ""
        twin_rows = sorted(row for row in rows
                           if re.fullmatch(re.escape(name) + r"_l4\w*", row))
        return "tests/" + twin_rows[0] + ".cpp" if twin_rows else ""
    if _has_pinned_private_row(rows, name):
        return "tests/" + base
    return ""


def validate_covering_row(root: Path, row: LedgerLiteral | RangeLedgerLiteral) -> None:
    matches = list(COVERING_ROW.finditer(row.covering))
    if not matches:
        raise ParityError("Appendix 5 covering twin row is invalid: " + row.covering)
    for match in matches:
        path = root / match["path"]
        if not path.is_file():
            raise ParityError("Appendix 5 covering twin is missing: " + match["path"])
        line = int(match["line"])
        calls = extract_assertions(path.read_text(), match["path"], root=root)
        if not any(call.path == match["path"] and call.line == line for call in calls):
            raise ParityError("Appendix 5 covering line has no assertion: "
                              + match.group(0).strip())


def check_public_references(*, root: Path = ROOT, ledger: Path = LEDGER) -> int:
    """Each row identifies which of its named files the checkout lacks.

    A row names its base source and its covering twin rows. A named file that
    is absent from ``root`` must be stated in the row's reason cell as
    "<path> is not in the public tree"; without the private-fixtures overlay
    each such statement must also be true. Only file presence is read, so a
    public checkout and an overlaid run reach the same verdict. Returns the
    number of rows that carry a statement.
    """
    appendix, range_appendix = read_appendix(ledger)
    overlay = private_fixtures_overlay()
    stated_rows = 0
    for row in [*appendix.values(), *range_appendix.values()]:
        named = [row.location.rsplit(":", 1)[0]]
        named += [match["path"] for match in COVERING_ROW.finditer(row.covering)]
        stated = {match["path"] for match in NOT_PUBLIC_STATEMENT.finditer(row.reason)}
        for path in named:
            if path not in stated and not (root / path).is_file():
                raise ParityError(f"Appendix 5 row {row.location} names {path}, which is "
                                  "absent, without stating it is not in the public tree")
        for path in sorted(stated):
            if path not in named:
                raise ParityError(f"Appendix 5 row {row.location} states {path} is not in "
                                  "the public tree but does not name it")
            if not overlay and (root / path).is_file():
                raise ParityError(f"Appendix 5 row {row.location} states {path} is not in "
                                  "the public tree, but the file is present")
        stated_rows += bool(stated)
    return stated_rows


def _is_obvious_tautology(assertion: AssertionLiteral) -> bool:
    text = assertion.text
    open_at, close_at = text.find("("), text.rfind(")")
    body = text[open_at + 1:close_at].strip() if open_at >= 0 and close_at > open_at else ""
    if body in {"true", "1"}: return True
    return re.fullmatch(r"([A-Za-z_]\w*)\s*==\s*\1", body) is not None


def _body_fingerprint(path: Path) -> str:
    text = _mask_comments(path.read_text())
    text = re.sub(r"\s+", "", text)
    return hashlib.sha256(text.encode()).hexdigest()


def _assertion_digest(assertions: list[AssertionLiteral]) -> str:
    payload = "\n".join(row.text for row in assertions) + "\n"
    return hashlib.sha256(payload.encode()).hexdigest()


def _skip_or_fail_private(
    name: str, missing: str, skipped_private: list[tuple[str, str]], *, public_field: str = ""
) -> None:
    if private_fixtures_overlay():
        raise ParityError(f"NOT COMPARED: family {name} requires {missing}; "
                          f"absent with private-fixtures at {fixture_revision()}")
    skipped_private.append((name, public_field or missing))


def declared_private_twin(name: str, paths: tuple[set[str], set[str]]) -> bool:
    """Apply find_twin's filename pattern to the declarations, even without an overlay."""
    pattern = Path("tests") / (name + "_l4*.cpp")
    dirs, files = paths
    return is_removed(pattern.as_posix(), dirs, files) or any(
        path.parent == pattern.parent and path.match(pattern.name) for path in map(Path, files))


def check_inventory(*, root: Path = ROOT, inventory: Path = INVENTORY,
                    ledger: Path = LEDGER, base_manifest: Path = BASE_MANIFEST,
                    base_reader: Callable[[str], str] | None = None,
                    names: Iterable[str] | None = None,
                    families: Iterable[str] | None = None) -> dict[str, int]:
    if names is not None and families is not None:
        raise ParityError("choose names or families, not both")
    if base_reader is None and root == ROOT:
        require_fixture(base_manifest, BASE_MANIFEST_SHA256, "twin base manifest")
        require_fixture(inventory, INVENTORY_SHA256, "twin inventory")
        require_fixture(ledger, LEDGER_SHA256, "twin ledger")
    selected = list(names) if names is not None else inventory_names(inventory, families=families)
    appendix, range_appendix = read_appendix(ledger)
    manifest = None if base_reader is not None else load_base_manifest(base_manifest)
    inventory_data = json.loads(inventory.read_text())
    rewrites = inventory_data.get("observableRewrites", {})
    if not isinstance(rewrites, dict):
        raise ParityError("twin inventory observableRewrites must be an object")
    private_paths = load_removed(root)

    def check_covering(row: LedgerLiteral | RangeLedgerLiteral) -> None:
        try:
            validate_covering_row(root, row)
        except (OSError, UnicodeError, ParityError):
            citations = COVERING_ROW.finditer(row.covering)
            if any(is_removed(match["path"], *private_paths) for match in citations):
                raise ParityError("NOT COMPARED: twinAssertions") from None
            raise

    # A row whose base family is not a checked inventory name is never compared
    # below; it must say so, and its present covering twin rows are still read.
    checkable = set(inventory_names(inventory))
    for row in [*appendix.values(), *range_appendix.values()]:
        family = row.location.rsplit(":", 1)[0][len("tests/"):-len(".cpp")]
        documented = DOCUMENTATION_ONLY in row.reason
        if family in checkable:
            if documented:
                raise ParityError(f"Appendix 5 row {row.location} is marked "
                                  f"{DOCUMENTATION_ONLY}, but its family is checked")
        elif not documented:
            raise ParityError(f"Appendix 5 row {row.location} has base family {family} "
                              f"outside the twin inventory without the mark "
                              f"{DOCUMENTATION_ONLY}")
        elif all((root / match["path"]).is_file()
                 for match in COVERING_ROW.finditer(row.covering)):
            validate_covering_row(root, row)
    total_base = total_matched = total_ledgered = total_rewritten = total_extra = 0
    used_exact: set[tuple[str, str]] = set()
    used_ranges: set[tuple[str, int, int]] = set()
    restored_fingerprints: dict[str, str] = {}
    skipped_private: list[tuple[str, str]] = []
    if private_fixtures_overlay():
        # A frozen base or another match for the twin glob is not evidence
        # that the overlay supplied the selected family's declared sources.
        requested = set(selected)
        sources = (p for p in private_paths[1] if p.startswith("tests/") and p.endswith(".cpp"))
        for path in sorted(sources):
            stem = path[len("tests/"):-len(".cpp")]
            family = stem if stem in requested else re.sub(r"_l4[^/]*$", "", stem)
            if family in requested and not (root / path).is_file():
                _skip_or_fail_private(family, path, skipped_private)
    for name in selected:
        private = declared_private_twin(name, private_paths)
        private_rewrite = private and name in rewrites
        if private_rewrite and isinstance(rewrites[name], dict):
            for field in ("twin", "twinAssertions", "twinAssertionSha256"):
                if field in rewrites[name]:
                    raise ParityError("unexpected private rewrite field: " + field)
        removed = removed_private_test(root, name)
        if removed:
            _skip_or_fail_private(name, removed, skipped_private,
                                  public_field="twin" if private else "")
            continue
        base_path = "tests/" + name + ".cpp"
        field = "baseAssertions"
        try:
            if base_reader is not None:
                # base_reader resolves includes in the current tree's tests/, not the recorded commit's.
                base = extract_assertions(base_reader(name), base_path, root=root)
            else:
                if manifest is None or name not in manifest:
                    raise ParityError("base manifest lacks " + name)
                base = manifest[name]
            field = "twin"
            twin = find_twin(root / "tests", name)
            twin_path = "tests/" + twin.name
            field = "twinAssertions"
            twin_assertions = extract_assertions(twin.read_text(), twin_path, root=root)
        except MissingLocalIncludeError as error:
            if not private_fixtures_overlay() and not has_pinned_private_row(root, name):
                if private:
                    raise ParityError("NOT COMPARED: " + field) from None
                raise
            _skip_or_fail_private(name, error.missing_path, skipped_private,
                                  public_field=field if private else "")
            continue
        except (OSError, UnicodeError, ParityError):
            if private:
                raise ParityError("NOT COMPARED: " + field) from None
            raise
        if private_rewrite:
            if len(twin_assertions) == 0:
                raise ParityError("NOT COMPARED: twinAssertions")
            _assertion_digest(twin_assertions)
        if name in RESTORED_CLONE_TWINS:
            if len(twin_assertions) < MIN_RESTORED_ASSERTIONS:
                if private:
                    raise ParityError("insufficient evidence: twinAssertions")
                raise ParityError(
                    f"restored twin {name} has only {len(twin_assertions)} assertions; "
                    f"requires at least {MIN_RESTORED_ASSERTIONS}")
            fingerprint = _body_fingerprint(twin)
            duplicate = next((other for other, value in restored_fingerprints.items()
                              if value == fingerprint), None)
            if duplicate:
                if private:
                    raise ParityError("duplicate evidence: twin")
                raise ParityError(f"restored twins share one body: {duplicate}, {name}")
            restored_fingerprints[name] = fingerprint

        remaining = set(range(len(base)))
        relevant = {key: row for key, row in appendix.items()
                    if key[0].startswith(base_path + ":")}
        relevant_ranges = {key: row for key, row in range_appendix.items()
                           if key[0] == base_path}
        by_key: dict[tuple[str, str], list[int]] = {}
        for index, item in enumerate(base):
            by_key.setdefault((item.location, item.text), []).append(index)
        for key, row in relevant.items():
            matches = by_key.get(key, [])
            if len(matches) != 1:
                raise ParityError("Appendix 5 literal does not uniquely match base assertion: "
                                  + row.location + " " + row.text)
            remaining.discard(matches[0])
            check_covering(row)
            used_exact.add(key)

        ordered_ranges = sorted(relevant_ranges.values(),
                                key=lambda row: (row.first_line, row.last_line))
        for number, row in enumerate(ordered_ranges):
            if number and row.first_line <= ordered_ranges[number - 1].last_line:
                raise ParityError("Appendix 5 ranges overlap: " + row.location)
            available = [index for index in sorted(remaining)
                         if base[index].path == row.path
                         and row.first_line <= base[index].line <= row.last_line]
            # A whole-owner range (pending_order_identity and two A36 helpers)
            # is unobservable by definition; consume it before facade matching
            # so coincidental shared numeric literals cannot turn it into a
            # partly observable claim.
            if len(available) == row.count:
                remaining.difference_update(available)
                check_covering(row)
                used_ranges.add((row.path, row.first_line, row.last_line))

        remaining_by_text: dict[str, list[int]] = {}
        for index in sorted(remaining):
            remaining_by_text.setdefault(base[index].text, []).append(index)
        remaining_by_signature: dict[tuple[str, ...], list[int]] = {}
        for index in sorted(remaining):
            signature = literal_signature(base[index].text)
            if len(signature) > 1:
                remaining_by_signature.setdefault(signature, []).append(index)
        matched = 0
        extra = 0
        for assertion in twin_assertions:
            candidates = remaining_by_text.get(assertion.text)
            if candidates:
                index = candidates.pop(0)
                remaining.discard(index)
                matched += 1
                signature = literal_signature(base[index].text)
                if len(signature) > 1 and index in remaining_by_signature.get(signature, []):
                    remaining_by_signature[signature].remove(index)
                continue
            signature = literal_signature(assertion.text)
            candidates = remaining_by_signature.get(signature) if len(signature) > 1 else None
            while candidates and candidates[0] not in remaining:
                candidates.pop(0)
            if candidates:
                index = candidates.pop(0)
                remaining.discard(index)
                if index in remaining_by_text.get(base[index].text, []):
                    remaining_by_text[base[index].text].remove(index)
                matched += 1
            else:
                if _is_obvious_tautology(assertion):
                    if private:
                        raise ParityError("tautological assertion: twinAssertions")
                    raise ParityError("tautological additional twin assertion: "
                                      + assertion.location + " " + assertion.text)
                extra += 1

        for row in ordered_ranges:
            key = (row.path, row.first_line, row.last_line)
            if key in used_ranges:
                continue
            candidates = [index for index in sorted(remaining)
                          if base[index].path == row.path
                          and row.first_line <= base[index].line <= row.last_line]
            if len(candidates) < row.count:
                if private:
                    raise ParityError("insufficient evidence: twinAssertions")
                raise ParityError(
                    f"Appendix 5 range {row.location} requires {row.count} unmatched "
                    f"assertions, found only {len(candidates)}")
            remaining.difference_update(candidates[:row.count])
            check_covering(row)
            used_ranges.add(key)

        if remaining:
            rewrite = rewrites.get(name)
            if not isinstance(rewrite, dict):
                if private:
                    raise ParityError(f"missing evidence: observableRewrites for {name}")
                first = base[min(remaining)]
                raise ParityError(
                    f"literal parity mismatch for {name}: uncovered {first.location} {first.text}; "
                    f"base={len(base)} matched={matched} ledgered="
                    f"{len(relevant) + sum(row.count for row in relevant_ranges.values())} "
                    f"extra={extra}")
            expected = {"baseAssertions": len(base)}
            if not private:
                expected.update({
                    "twin": twin.name,
                    "twinAssertions": len(twin_assertions),
                    "twinAssertionSha256": _assertion_digest(twin_assertions),
                })
            for key, value in expected.items():
                if rewrite.get(key) != value:
                    if private:
                        raise ParityError("observable rewrite evidence changed: " + key)
                    raise ParityError(
                        f"observable rewrite evidence changed for {name}: "
                        f"{key} expected {rewrite.get(key)!r}, got {value!r}")
            reason = rewrite.get("reason")
            if not isinstance(reason, str) or not reason.strip():
                if private:
                    raise ParityError("missing evidence: reason")
                raise ParityError("observable rewrite lacks a reason: " + name)
            total_rewritten += len(remaining)
            remaining.clear()
        total_base += len(base)
        total_matched += matched
        total_ledgered += len(relevant) + sum(row.count for row in relevant_ranges.values())
        total_extra += extra

    for name, removed in skipped_private:
        if removed in ("twin", "twinAssertions", "baseAssertions"):
            print("check_twin_parity: NOT COMPARED: " + removed, file=sys.stderr)
            continue
        print(f"check_twin_parity: private fixtures not present: {removed} "
              f"(family {name})", file=sys.stderr)
    skipped_names = {name for name, _ in skipped_private}
    selected_paths = {"tests/" + name + ".cpp"
                      for name in selected if name not in skipped_names}
    unused = {key for key in appendix if key[0].rsplit(":", 1)[0] in selected_paths} - used_exact
    if unused:
        first = next(iter(sorted(unused)))
        raise ParityError("Appendix 5 contains unused exact row: " + first[0])
    unused_ranges = {key for key in range_appendix if key[0] in selected_paths} - used_ranges
    if unused_ranges:
        first = next(iter(sorted(unused_ranges)))
        raise ParityError(f"Appendix 5 contains unused range: {first[0]}:{first[1]}-{first[2]}")
    return {"tests": len(selected), "skipped": len(skipped_names),
            "base": total_base, "matched": total_matched,
            "ledgered": total_ledgered, "rewritten": total_rewritten,
            "extra": total_extra}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--name", action="append", default=[])
    parser.add_argument("--family", action="append", default=[])
    args = parser.parse_args(argv)
    try:
        result = check_inventory(names=args.name or None, families=args.family or None)
        stated = check_public_references()
    except (OSError, json.JSONDecodeError, ParityError) as error:
        print("check_twin_parity: " + str(error), file=sys.stderr)
        return 1
    print(f"check_twin_parity: {stated} Appendix 5 rows state a named file "
          "is not in the public tree")
    print("check_twin_parity: {checked} tests checked, {skipped} families "
          "skipped because their private fixtures are not present (named "
          "above), {base} base assertions, "
          "{matched} literal-matched twin assertions, {ledgered} ledgered, "
          "{rewritten} pinned observable rewrites, {extra} additional twin "
          "assertions, OK".format(checked=result["tests"] - result["skipped"],
                                  **result))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
