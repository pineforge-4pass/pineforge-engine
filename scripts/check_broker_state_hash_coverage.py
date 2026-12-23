#!/usr/bin/env python3
"""Fail closed when durable generic or source-adapter state loses its hash fold."""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

BLOCK_COMMENT = re.compile(r"/\*.*?\*/", re.S)
LINE_COMMENT = re.compile(r"//[^\n]*")
REGION = re.compile(
    r"^[ \t]*// @(?:broker-state|source-state) begin[ \t]*$(.*?)"
    r"^[ \t]*// @(?:broker-state|source-state) end[ \t]*$", re.M | re.S)
MEMBER = re.compile(r"^\s*(?:[\w:<>, ]+?)\s+(\w+_)\s*(?:=|;|\{)", re.M)
# The head of a nested type definition, up to its opening brace: `class Name {`,
# `struct Name final : Base {`, `enum class Kind : std::uint8_t {`, `union {`.
TYPE_DEFINITION = re.compile(
    r"(?:class|struct|union|enum(?:\s+(?:class|struct))?)\b\s*(?:[A-Za-z_]\w*\s*)?"
    r"(?:final\s*)?(?::[^{};=()]*)?\{")

SOURCE_CLASSES = {
    "include/pineforge/source/pine_adapter.hpp": ("PineExecutionAdapter",),
    "include/pineforge/source/pine_scheduler.hpp": ("PineScheduler",),
    "include/pineforge/source/pine_strategy_host.hpp": ("PineStrategyHost",),
    "include/pineforge/source/pine_language_state.hpp": ("PineLanguageState",),
}
NESTED_STRUCTS = {
    "PineStrategyConfig", "StrategyOverrides", "StagedConfiguration", "StagedInstrumentFeed",
    "PineRiskState",
    "RetainedBegin", "DeferredBoundaryInput", "PineSecurityEvalState",
    "HistoricalSecurityProjection", "DeferredAuxBar",
}

# These three DELTA-review defects belong to the concurrently landing hash
# projection repair.  Naming their exact bad forms here makes this checker
# reject every *new* void/constant/out-of-region fold now and fail closed as
# soon as the sibling repair removes one (the integration merge then deletes
# the stale debt row rather than silently preserving it).
PINNED_HASH_DEBT: set[str] = set()  # L8g settled the three sibling-lane debts (A41(2)); keep empty

# R4-D L10z review fix 7: explicit waivers for PineScheduler caches that live
# outside the @source-state regions (so `durable_members` never sees them) and
# are pure derived lookups over already-hashed state. Each entry is enforced
# fail-closed below: the member must still exist as a mutable cache field in
# the scheduler header and must NOT be folded into pine_state_hash.cpp (fold it
# and delete the row instead of leaving a stale waiver).
SCHEDULER_CACHE_WAIVERS: dict[str, str] = {
    "input_script_cursor": (
        "Derived completion lookup over retained_.bars and the run's timeframe "
        "configuration; input() answers a repeated index from the last flags "
        "or rebuilds by reset-and-rescan. The independent consumed-prefix "
        "cursor is folded in hash_state and is not waived."
    ),
}

GENERIC_HEADERS = ("include/pineforge/engine.hpp",)
SOURCE_HEADERS = (
    "include/pineforge/source/pine_adapter.hpp",
    "include/pineforge/source/pine_scheduler.hpp",
    "include/pineforge/source/pine_strategy_host.hpp",
    "include/pineforge/source/pine_language_state.hpp",
)


def clean(text: str) -> str:
    return LINE_COMMENT.sub("", BLOCK_COMMENT.sub("", text))


def durable_members(root: Path, paths: tuple[str, ...]) -> set[str]:
    result: set[str] = set()
    for relative in paths:
        text = (root / relative).read_text()
        regions = REGION.findall(text)
        if not regions:
            continue
        for region in regions:
            result.update(MEMBER.findall(region))
    return result


def _named_body(text: str, kind: str, name: str) -> str:
    match = re.search(r"\b" + kind + r"\s+" + re.escape(name)
                      + r"(?:\s+final)?(?:\s*:[^{]+)?\s*\{", text)
    if not match:
        raise ValueError(f"cannot find {kind} {name}")
    start = match.end()
    depth = 1
    index = start
    while index < len(text) and depth:
        depth += (text[index] == "{") - (text[index] == "}")
        index += 1
    if depth:
        raise ValueError(f"unclosed {kind} {name}")
    return text[start:index - 1]


def _function_body(text: str, signature: str, label: str) -> str:
    match = re.search(signature, text)
    if not match:
        raise ValueError(f"cannot find {label}")
    start = text.find("{", match.end())
    if start < 0:
        raise ValueError(f"{label} has no body")
    depth = 1
    index = start + 1
    while index < len(text) and depth:
        depth += (text[index] == "{") - (text[index] == "}")
        index += 1
    if depth:
        raise ValueError(f"unclosed {label}")
    return text[start + 1:index - 1]


def _top_level_statements(body: str) -> list[str]:
    statements: list[str] = []
    value: list[str] = []
    braces = 0
    for char in body:
        value.append(char)
        braces += (char == "{") - (char == "}")
        if char == ";" and braces == 0:
            statements.append("".join(value))
            value = []
    return statements


def _defines_type_without_declarator(declaration: str) -> bool:
    """A nested class, struct, union or enum definition with nothing after its
    closing brace. Its members belong to the nested type, not to the enclosing
    one; `struct S { int a; } named_` has a declarator and is a field."""
    head = TYPE_DEFINITION.match(declaration)
    if not head:
        return False
    depth = 1
    for index in range(head.end(), len(declaration)):
        depth += (declaration[index] == "{") - (declaration[index] == "}")
        if not depth:
            return not declaration[index + 1:].strip()
    return False


def _data_fields(body: str, *, trailing_underscore: bool) -> set[str]:
    result: set[str] = set()
    for statement in _top_level_statements(clean(body)):
        value = re.sub(r"\b(?:public|private|protected)\s*:\s*", "", statement).strip()
        if not value or value.startswith(("using ", "friend ", "static_assert", "return ")):
            continue
        declaration = value.rsplit(";", 1)[0]
        if _defines_type_without_declarator(declaration):
            continue
        if "=" in declaration:
            declaration = declaration.split("=", 1)[0]
        declaration = re.sub(r"\{[^{};]*\}\s*$", "", declaration).strip()
        # A function declaration has a parenthesis in its declarator. Field
        # initializers may have parentheses only after '=' and remain valid.
        if "(" in declaration:
            continue
        match = re.search(r"([A-Za-z_]\w*)\s*$", declaration, re.S)
        if not match:
            continue
        name = match.group(1)
        if not trailing_underscore or name.endswith("_"):
            result.add(name)
    return result


def source_class_members(root: Path) -> set[str]:
    result: set[str] = set()
    for relative, classes in SOURCE_CLASSES.items():
        text = (root / relative).read_text()
        for name in classes:
            kind = "struct" if name == "PineLanguageState" else "class"
            result.update(_data_fields(_named_body(text, kind, name),
                                       trailing_underscore=True))
    return result


def nested_fields(root: Path) -> set[str]:
    result: set[str] = set()
    texts = "\n".join((root / path).read_text() for path in SOURCE_HEADERS)
    for name in NESTED_STRUCTS:
        # Nested adapter records and namespace records are all structs.
        result.update(_data_fields(_named_body(texts, "struct", name),
                                   trailing_underscore=False))
    return result


def _remove_false_blocks(text: str) -> str:
    result = list(text)
    pattern = re.compile(r"\bif\s*\(\s*false\s*\)\s*\{")
    for match in reversed(list(pattern.finditer(text))):
        depth = 1
        index = match.end()
        while index < len(text) and depth:
            depth += (text[index] == "{") - (text[index] == "}")
            index += 1
        for position in range(match.start(), index):
            if result[position] != "\n":
                result[position] = " "
    return "".join(result)


def executable_hash_text(text: str) -> str:
    value = _remove_false_blocks(clean(text))
    return re.sub(r"\(\s*void\s*\)\s*[A-Za-z_]\w*\s*;", "", value)


def load_waivers(root: Path) -> dict[str, str]:
    path = root / "scripts/broker_state_hash_waivers.txt"
    result: dict[str, str] = {}
    for number, raw in enumerate(path.read_text().splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if "#" not in raw:
            raise ValueError(f"waiver line {number} has no reason")
        name, reason = raw.split("#", 1)
        name, reason = name.strip(), reason.strip()
        if not name or not reason:
            raise ValueError(f"invalid waiver line {number}")
        result[name] = reason
    return result


def require_once(text: str, value: str, label: str) -> None:
    if text.count(value) != 1:
        raise ValueError(label + " must appear exactly once")


def main(root: Path = ROOT) -> int:
    try:
        engine_hash = executable_hash_text((root / "src/engine_state_hash.cpp").read_text())
        source_hash_raw = (root / "src/source/pine_state_hash.cpp").read_text()
        source_hash = executable_hash_text(source_hash_raw)
        adapter_header = (root / "include/pineforge/source/pine_adapter.hpp").read_text()
        stream_hash = clean((root / "src/engine_stream.cpp").read_text())
        require_once(engine_hash, 'f.s("pineforge-broker-state/v22")', "generic hash domain")
        require_once(adapter_header, 'kSourceAdapterDomain[] = "pineforge-source-adapter/v6"',
                     "source hash domain")
        require_once(stream_hash, "integer(20); integer(broker_state_hash());",
                     "stream v20 fold")
        host_header = (root / "include/pineforge/source/pine_strategy_host.hpp").read_text()
        # expectation corrected: v8 -> v9, because a request's record holds no words
        # for retired fields any more.
        require_once(host_header,
                     'kSourceSecurityDomain[] = "pineforge-source-security/v9"',
                     "source request.security hash domain")
        # expectation corrected: 1 -> 3, because #871 folds runtime, site and caller state.
        if source_hash.count("f.s(kSourceSecurityDomain);") != 3:
            raise ValueError("source request.security hash fold must appear exactly three times")
        if "if (false) { integer(20); integer(broker_state_hash()); }" in stream_hash:
            raise ValueError("stream v20 fold must be unconditional")
        # R5 N5 (RP10): the fold ends in the generic host seam. The projection
        # calls hash_host_extension exactly once and never the deprecated
        # spelling; the default forwards to that spelling, whose default is
        # the marker a host without an extension has always folded; and the
        # source host folds through the generic hook like any other host.
        require_once(engine_hash, "hash_host_extension(f);", "generic host hash extension fold")
        if "hash_source_extension(f);" in engine_hash:
            raise ValueError("the generic fold must not call the deprecated spelling")
        require_once(engine_hash, "hash_source_extension(sink);",
                     "generic host hash default forward")
        require_once(engine_hash, 'sink.s("source:none");', "no-extension marker")
        if "void source::PineStrategyHost::hash_host_extension" not in source_hash:
            raise ValueError("source host hash extension is missing")
        if "hash_source_extension" in source_hash:
            raise ValueError("source host folds through the deprecated spelling")
        if "void source::PineExecutionAdapter::hash_state" not in source_hash:
            raise ValueError("adapter durable-state hash is missing")
        if "void source::PineScheduler::hash_state" not in source_hash:
            raise ValueError("scheduler durable-state hash is missing")
        if "adapter_.hash_state(f);" not in source_hash:
            raise ValueError("source extension does not fold adapter state")
        if "scheduler_.hash_state(f);" not in source_hash:
            raise ValueError("source extension does not fold scheduler state")

        # R5 L7b: the generic broker-state hash folds the native request table
        # through the execution continuation hash, so a request-state field
        # that is durable next-decision state must be folded there. The two
        # anchored-leg fields fold only when set (a Raw anchor and a Working
        # child keep their pre-lane digest); the checker fails closed the
        # moment either conditional fold disappears from the consumer.
        consumer_hash = executable_hash_text(
            (root / "src/native_execution_consumer.cpp").read_text())
        for fold in (
            "if (anchor->rounding != native_order::NativeAnchorRounding::Raw) {",
            "f.u(static_cast<uint64_t>(anchor->rounding));",
            "if (value.visibility != native_order::NativeArmVisibility::Working) {",
            "f.u(static_cast<uint64_t>(value.visibility));",
            "if (value.first_match != native_order::NativeArmFirstMatch::AtArmPrint) {",
            "f.u(static_cast<uint64_t>(value.first_match));",
            "if (value.scope != native_order::NativeArmScope::OwnerLot) {",
            "f.u(static_cast<uint64_t>(value.scope));",
        ):
            require_once(consumer_hash, fold, "native request-state fold `" + fold + "`")

        # The broker hash includes position peaks. Only a new lot can raise
        # them, and another fill can reduce the book before a report mark.
        # The call itself leaves out a run whose host marks its own report.
        orders = executable_hash_text((root / "src/engine_orders.cpp").read_text())
        push = "pyramid_entries_.push_back(std::move(lot));"
        read = "count_filled_position();"
        for opener in ("open_quoted_position", "append_quoted_lot"):
            body = _function_body(orders, rf"void\s+BacktestEngine::{opener}\s*\(", opener)
            require_once(body, push, opener + " lot insertion")
            require_once(body, read, opener + " position peaks")
            # A braced branch hides its statements; an unbraced condition
            # stays attached to the statement and cannot match a bare call.
            statements = [s.strip() for s in _top_level_statements(body)]
            if push not in statements or read not in statements:
                raise ValueError(opener + " must insert the lot and read position peaks unconditionally")
            if statements.index(read) != statements.index(push) + 1:
                raise ValueError(opener + " must read position peaks immediately after lot insertion")
        if "engine.update_equity_extremes();" in consumer_hash:
            raise ValueError("position peaks belong to lot openings, not report points")

        # R5 N5 (RP9): a KernelRecorded run records the per-bar broker-state
        # hash row itself, in exactly one place — the per-calculation
        # recorder, behind the recording switch — so a bare host's
        # broker_state_hash_len stays 1:1 with its curve. The host-marked
        # recorder shares record_report_point and must stay silent (the
        # marking host appends its own row after its continuation snapshot),
        # so the append may not move into the shared helper either.
        recorder = _function_body(
            consumer_hash,
            r"void\s+NativeExecutionConsumer::record_script_report_point\s*\(",
            "kernel report recorder")
        for pin in (
            "if (!spec) return;",
            "if (spec->report_policy != NativeReportPolicy::KernelRecorded) return;",
            "if (engine.broker_state_hash_recording_) {",
            "engine.broker_state_hashes_.push_back(engine.broker_state_hash());",
        ):
            require_once(recorder, pin, "kernel-recorded broker hash row `" + pin + "`")
        require_once(consumer_hash, "broker_state_hashes_.push_back(",
                     "kernel broker hash row append")

        scheduler_header = (root / "include/pineforge/source/pine_scheduler.hpp").read_text()
        cache_errors: list[str] = []
        for cache_name in SCHEDULER_CACHE_WAIVERS:
            if not re.search(r"\bmutable\b[^;{]*\b" + re.escape(cache_name) + r"\b\s*(?:=|;)",
                             scheduler_header):
                cache_errors.append(
                    cache_name + " is no longer a mutable PineScheduler cache member")
            if re.search(r"\b" + re.escape(cache_name) + r"\b", source_hash):
                cache_errors.append(
                    cache_name + " is folded in pine_state_hash.cpp; remove its waiver")
        generic = durable_members(root, GENERIC_HEADERS)
        source = durable_members(root, SOURCE_HEADERS) | source_class_members(root)
        nested = nested_fields(root)
        waivers = load_waivers(root)
        all_hash = engine_hash + "\n" + source_hash
        missing = sorted(
            member for member in generic | source
            if member not in waivers and member not in PINNED_HASH_DEBT
            and not re.search(rf"\b{re.escape(member)}\b", all_hash)
        )
        unknown = sorted(name for name in waivers if name not in generic | source)
        redundant = sorted(
            name for name in waivers if re.search(rf"\b{re.escape(name)}\b", all_hash)
        )
        nested_missing = sorted(
            field for field in nested
            if not re.search(rf"\.{re.escape(field)}\b", source_hash)
        )
        debt_errors: list[str] = []  # the L8d sibling-lane pins were settled by L8g (A41(2)) and removed at MERGE-L8
        if missing or unknown or redundant or nested_missing or debt_errors or cache_errors:
            print("check_broker_state_hash_coverage: "
                  f"missing={missing}, unknown_waivers={unknown}, redundant_waivers={redundant}",
                  file=sys.stderr)
            if nested_missing:
                print("check_broker_state_hash_coverage: missing nested fields="
                      + repr(nested_missing), file=sys.stderr)
            if debt_errors:
                print("check_broker_state_hash_coverage: pinned debt="
                      + repr(debt_errors), file=sys.stderr)
            if cache_errors:
                print("check_broker_state_hash_coverage: scheduler cache waivers="
                      + repr(cache_errors), file=sys.stderr)
            return 1
        print("check_broker_state_hash_coverage: "
              f"{len(generic)} generic members, {len(source)} source-adapter members, "
              f"{len(nested)} nested fields, {len(waivers)} waivers, "
              f"{len(SCHEDULER_CACHE_WAIVERS)} scheduler cache waivers, "
              f"{len(PINNED_HASH_DEBT)} pinned sibling-lane debts, OK")
        return 0
    except (OSError, ValueError) as error:
        print("check_broker_state_hash_coverage: " + str(error), file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
