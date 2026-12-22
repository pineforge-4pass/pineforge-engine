#!/usr/bin/env python3
"""Run a compiled PineForge strategy `.so` against an OHLCV bar feed and
emit `engine_trades.csv` in TradingView-compatible format.

This script is the user-facing piece of the reproducibility kit: given
the open-source runtime and the codegen-emitted `generated.cpp`, anyone
can compile a `strategy.so` (see `corpus/CMakeLists.txt`) and drive it
through this harness to regenerate the exact same `engine_trades.csv`
file shipped in the corpus.

It binds *only* the C ABI declared in `<pineforge/pineforge.h>` via
ctypes. There is no transpiler dependency. The struct layouts here are
mirrors of the C declarations and pinned by static_asserts in the
runtime library — if either side drifts, the runtime fails to link
rather than corrupting reads.

Usage examples
--------------

    # Single strategy (auto-finds strategy.so next to generated.cpp)
    python scripts/run_strategy.py corpus/basic/greedy

    # Custom OHLCV input
    python scripts/run_strategy.py corpus/basic/greedy \\
        --ohlcv corpus/data/derived/ohlcv_ETH-USDT-USDT_15m_window.csv

    # Don't overwrite engine_trades.csv if it already exists
    python scripts/run_strategy.py corpus/basic/greedy --no-overwrite

    # Read trades from a verified v1 report sink; keep the same CSV bytes.
    # Every probe prints one machine-greppable canary line,
    #   sink_canary: probe=<id> bytes=<n> records=<n> trades=<n> equity=<n> ok
    # (probe id = the strategy directory's basename); a sink that is absent,
    # empty or short prints the same fields with "FAIL <reason>" and fails
    # the probe.
    PINEFORGE_REPORT_SINK=1 python scripts/run_strategy.py corpus/basic/greedy

    # Test-only: keep the sink file of chosen probes as a sweep artifact.
    # The value is "all" or comma-separated probe ids; a sweep that wants five
    # artifacts names the first five probes of its own order. Each kept file
    # is announced as "sink_kept: probe=<id> path=<file>" and lives in
    # $TMPDIR; without the variable every sink file is unlinked at close.
    PINEFORGE_REPORT_SINK=1 PINEFORGE_KEEP_REPORT_SINK=greedy \\
        python scripts/run_strategy.py corpus/basic/greedy

    # All strategies (matches `bash scripts/run_corpus.sh`)
    for d in corpus/*/*/; do python scripts/run_strategy.py "$d"; done

    # Warm indicators on pre-window bars but suppress order execution
    # until the comparison window opens (prevents warmup-period trades
    # from polluting engine_trades.csv in strategies with early signals):
    python scripts/run_strategy.py corpus/basic/greedy \\
        --disable-trading-before-window

With a TradingView trade list (inputs.json::tv_trades_csv, default
strategy_dir/tv_trades.csv), the order gate usually starts on the loaded bar
before TV's first entry. A recorded served range can move it earlier to the
first loaded bar at or after the range start. It can also open at TV's first
computed bar when the feed starts there. _tv_entry_emit_window states the exact
rule. Trades are written inside the served range when recorded, or inside the
reference entry window otherwise.

An account in another currency needs the rate of the currency pair. Name a file
of the pair's daily closes in inputs.json, as
runtime_overrides.account_currency_fx_daily_close_json:
    {"timezone": "America/New_York", "trading_hours": "1700-1700",
     "closes": {"2026-01-05": 1.25, "2026-01-06": 1.26}}
As on TradingView, a close counts from the end of its day on, and a day that
began before the run's first bar is left out; until the first whole day has
ended the rate counts as 1. A pair whose day ends at 17:00 New York should name
its hours as above. A file with nothing but {"2026-01-05": 1.25} means days from
midnight to midnight UTC. account_currency_fx_series_json names a file of ready
points instead, which reach the engine as they are; daily_rate_points says how
to build them.

PINEFORGE_RUN_JSON_PROFILE=jailed excludes this driver before any run or
output staging: run_request_invalid, strategy_driver_no_jailed_route.
"""
from __future__ import annotations

import argparse
import base64
import codecs
import csv
import ctypes
import hashlib
import io
import json
import math
import os
import re
import struct
import sys
import tempfile
import time
import warnings
from bisect import bisect_right
from contextlib import ExitStack, contextmanager, suppress
from datetime import datetime, timedelta, timezone
from decimal import Decimal, ROUND_HALF_UP, localcontext
from pathlib import Path
from typing import NamedTuple

from parity_paths import (
    CORPUS_ENV,
    DERIVED_ENV,
    HARNESS_ENV,
    MARKET_FILE,
    UnitsError,
    corpus_market,
    corpus_of,
    resolve_paths,
)


_PARITY_PATHS = resolve_paths()
REPO_ROOT = _PARITY_PATHS.repo_root
HARNESS_DIR = _PARITY_PATHS.harness_dir
# The corpus ships a single committed feed (full-history 1m, Git LFS);
# the 15m chart feeds are derived from it locally. main() calls
# ensure_derived() only for a run that reads a derived feed
# (_reads_derived_feed): importing this module stays side-effect free for
# consumers that only want the ABI mirrors, and a run on its own feed
# (every benchmark slot) needs no corpus checkout.
import derive_corpus_feeds as _derive_corpus_feeds  # noqa: E402
from derive_corpus_feeds import (  # noqa: E402
    DERIVED_15M, DERIVED_15M_WINDOW, DERIVED_DIR, ensure_derived)
REFERENCE_OHLCV = DERIVED_15M_WINDOW
WARMUP_OHLCV = DERIVED_15M
DEFAULT_OHLCV = WARMUP_OHLCV


def _apply_parity_paths(paths) -> None:
    global _PARITY_PATHS, REPO_ROOT, HARNESS_DIR
    global DERIVED_DIR, DERIVED_15M, DERIVED_15M_WINDOW
    global REFERENCE_OHLCV, WARMUP_OHLCV, DEFAULT_OHLCV

    _PARITY_PATHS = paths
    REPO_ROOT = paths.repo_root
    HARNESS_DIR = paths.harness_dir
    DERIVED_DIR = paths.derived_workspace
    DERIVED_15M = DERIVED_DIR / "ohlcv_ETH-USDT-USDT_15m.csv"
    DERIVED_15M_WINDOW = (
        DERIVED_DIR / "ohlcv_ETH-USDT-USDT_15m_window.csv")
    REFERENCE_OHLCV = DERIVED_15M_WINDOW
    WARMUP_OHLCV = DERIVED_15M
    DEFAULT_OHLCV = WARMUP_OHLCV
    _derive_corpus_feeds.REPO_ROOT = paths.repo_root
    _derive_corpus_feeds.SOURCE_1M = (
        paths.corpus_root / "data" / "ohlcv_ETH-USDT-USDT_1m.csv")
    _derive_corpus_feeds.DERIVED_DIR = DERIVED_DIR
    _derive_corpus_feeds.DERIVED_15M = DERIVED_15M
    _derive_corpus_feeds.DERIVED_15M_WINDOW = DERIVED_15M_WINDOW
    _derive_corpus_feeds.DERIVATION_STAMP = (
        DERIVED_DIR / ".derive_corpus_feeds.version")


def _ensure_derived() -> None:
    ensure_derived()


def _path_selection_requested(args) -> bool:
    return (
        args.corpus_root is not None
        or args.derived_workspace is not None
        or args.harness_dir is not None
        or any(os.environ.get(name)
               for name in (CORPUS_ENV, DERIVED_ENV, HARNESS_ENV))
    )


# This exported set is also used by unbound jailed/stream consumers. Keep its
# historical membership: only the receipt-bound classifier may drop new keys.
_CORPUS_ARTIFACT_META_KEYS = frozenset({"expected_tier", "notes", "_comment"})
_VALIDATION_META_KEYS = frozenset({
    "tv_trades_csv_tz",
    "tv_trades_csv",
    "runtime_overrides",
    "strategy_overrides",
    "validation_overrides",
    "ohlcv_csv",
    "aux_security_ohlcv_csv",
    "aux_security_input_tf",
    "native_security_feeds",
    "ohlcv_start_ms",
    "script_tf",
    "input_tf",
    "chart_timezone",
})
# The pair of the second, finer auxiliary request.security feed (#1339). It
# stays out of the exported set above, whose membership is historical: the
# receipt-bound classifier below is the only one that drops these two keys.
_SECOND_AUX_FEED_META_KEYS = frozenset({
    "aux_security_finer_ohlcv_csv",
    "aux_security_finer_input_tf",
})
# The feed's inclusive end time in milliseconds since the epoch.
_FEED_END_META_KEYS = frozenset({"ohlcv_end_ms"})


def _is_corpus_metadata_key(key) -> bool:
    key = str(key)
    return (key.startswith("tv_") or key in _VALIDATION_META_KEYS
            or key in _CORPUS_ARTIFACT_META_KEYS
            or key in _SECOND_AUX_FEED_META_KEYS
            or key in _FEED_END_META_KEYS)


def corpus_input_values(params, *, declared_input_names=None) -> dict[str, str]:
    """Separate explicit metadata from Pine settings without dropping unknowns.

    Names are the literal ``inputs[].name`` values in the module's effective
    settings receipt, not Pine variable aliases. Without a binding, a
    metadata-spelled key might be a real input and cannot safely be discarded.
    Every other key reaches the native setter, including unrecognized keys.
    JSON booleans keep their lowercase spelling for the native setter.
    """
    if declared_input_names is None:
        if any(_is_corpus_metadata_key(key) for key in params):
            raise RuntimeError(
                "NEEDS declared Pine input binding from "
                "strategy_get_effective_settings before classifying corpus metadata")
        declared_input_names = ()
    declared = frozenset(declared_input_names)
    return {
        str(key): json.dumps(value) if isinstance(value, bool) else str(value)
        for key, value in params.items()
        if str(key) in declared or not _is_corpus_metadata_key(key)
    }


def _settings_receipt_bytes(lib, state) -> bytes:
    """Read the v1 settings receipt from the supplied strategy handle."""
    version = getattr(lib, "strategy_settings_api_version", None)
    getter = getattr(lib, "strategy_get_effective_settings", None)
    if version is None or getter is None:
        raise RuntimeError(
            "NEEDS strategy_get_effective_settings and "
            "strategy_settings_api_version for declared Pine input binding")
    version.argtypes = []
    version.restype = ctypes.c_uint32
    if version() != 1:
        raise RuntimeError("NEEDS settings API v1 for declared Pine input binding")
    getter.argtypes = [
        ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
        ctypes.POINTER(ctypes.c_size_t), ctypes.c_void_p, ctypes.c_size_t,
    ]
    getter.restype = ctypes.c_int
    required = ctypes.c_size_t()
    error = ctypes.create_string_buffer(1024)
    # PF_SETTINGS_BUFFER_TOO_SMALL=4 and PF_SETTINGS_OK=0, pineforge.h.
    status = getter(state, None, 0, ctypes.byref(required), error, len(error))
    if status != 4 or required.value == 0:
        raise RuntimeError(
            f"NEEDS declared Pine input receipt: size query returned {status}: "
            + error.value.decode("utf-8", "replace"))
    capacity = required.value
    receipt = ctypes.create_string_buffer(capacity)
    status = getter(state, receipt, capacity, ctypes.byref(required), error, len(error))
    if (status != 0 or required.value > capacity
            or required.value != len(receipt.value) + 1):
        raise RuntimeError(
            f"NEEDS declared Pine input receipt: read returned {status}: "
            + error.value.decode("utf-8", "replace"))
    return receipt.value


def declared_pine_input_names(lib, state) -> frozenset[str]:
    """Read the existing v1 settings receipt; a missing binding is never empty."""
    receipt = _settings_receipt_bytes(lib, state)
    try:
        rows = json.loads(receipt.decode("utf-8"))["inputs"]
        if (not isinstance(rows, list)
                or any(not isinstance(row, dict)
                       or not isinstance(row.get("name"), str) for row in rows)):
            raise ValueError("inputs must list literal descriptor names")
        return frozenset(row["name"] for row in rows)
    except (ValueError, TypeError, KeyError) as error:
        raise RuntimeError("NEEDS valid declared Pine input receipt") from error

# >>> fingerprint helpers (DUPLICATED verbatim in scripts/run_strategy.py;
#     scripts/ is .dockerignore'd so this cannot be a shared module.
#     scripts/fingerprint_self_test.py asserts both copies stay identical.)
try:
    from importlib import metadata as _ilmd
except ImportError:  # pragma: no cover
    _ilmd = None

# Canonical strategy() defaults: the member defaults of
# source::PineStrategyConfig (include/pineforge/source/pine_adapter.hpp),
# which a generated constructor fills and hands to configure_pine_strategy.
# The constructor declares only what the script (or, for Pine v6, TradingView's
# default) sets -- a script that omits process_orders_on_close or
# close_entries_rule leaves them to the struct -- so this seed supplies the
# rest. KEEP IN SYNC with PineStrategyConfig.
STRATEGY_SEED = {
    "initial_capital": 1000000.0,
    "process_orders_on_close": False,
    "default_qty_type": "fixed",
    "default_qty_value": 1.0,
    "pyramiding": 1,
    "commission_type": "percent",
    "commission_value": 0.0,
    "slippage": 0,
    "close_entries_rule": "FIFO",
}

_QTY_TYPE = {"FIXED": "fixed", "PERCENT_OF_EQUITY": "percent_of_equity", "CASH": "cash"}
_COMM_TYPE = {"PERCENT": "percent", "CASH_PER_ORDER": "cash_per_order",
              "CASH_PER_CONTRACT": "cash_per_contract"}

# PineStrategyConfig member -> provenance key: the generated constructor's
# `cfg.<member> = <value>;` lines (pineforge-codegen since R4-C).
_CFG_FIELD_KEY = {
    "initial_capital": "initial_capital",
    "process_orders_on_close": "process_orders_on_close",
    "default_qty_type": "default_qty_type",
    "default_qty_value": "default_qty_value",
    "pyramiding": "pyramiding",
    "commission_type": "commission_type",
    "commission_value": "commission_value",
    "slippage": "slippage",
    "close_entries_rule_any": "close_entries_rule",
}
_QTY_TYPE_INDEX = {0: "fixed", 1: "percent_of_equity", 2: "cash"}
_COMM_TYPE_INDEX = {0: "percent", 1: "cash_per_order", 2: "cash_per_contract"}
_CFG_DECL_RE = re.compile(r"\bPineStrategyConfig\s+(\w+)\s*(?:\{\s*\}|\(\s*\))?\s*;")

# Pre-R4-C generated.cpp ctor member write -> provenance key.
_STRAT_FIELD_KEY = {
    "initial_capital_": "initial_capital",
    "process" + "_orders_on_close_": "process_orders_on_close",
    "default_qty_type_": "default_qty_type",
    "default_qty_value_": "default_qty_value",
    "pyramiding_": "pyramiding",
    "commission_type_": "commission_type",
    "commission_value_": "commission_value",
    "slippage_": "slippage",
    "close_entries_rule_any_": "close_entries_rule",
}

_INPUT_RE = re.compile(
    r'get_input_(\w+)\(\s*"((?:[^"\\]|\\.)*)"\s*,\s*((?:[^();]|\([^()]*\))*?)\s*\)')

# Canonical primary-feed identity. Hash the numeric BarC values in source-row
# order, before any validation-only start/end slicing. The domain prefix makes
# the byte contract versioned and prevents cross-domain hash reuse.
SOURCE_FEED_CANONICALIZATION = "pf-ohlcv-barc-le-v1"
_SOURCE_FEED_HASH_PREFIX = b"pineforge:ohlcv:barc-le:v1\0"
_SOURCE_FEED_RECORD = struct.Struct("<5dq")


def _new_source_feed_hasher():
    h = hashlib.sha256()
    h.update(_SOURCE_FEED_HASH_PREFIX)
    return h


def _update_source_feed_hash(h, row) -> None:
    h.update(_SOURCE_FEED_RECORD.pack(*row))


def _ctor_body(cpp_text: str) -> str:
    """Return the GeneratedStrategy constructor body, or '' if not found.

    Scoping to the ctor is load-bearing: set_strategy_override() also contains
    `initial_capital_ = std::stod(value);` lines that must NOT be parsed as
    defaults. The member-init list (`_ta_ema_1(5)`) has no `=` so it cannot
    false-match the field regex."""
    m = re.search(r"GeneratedStrategy\s*\([^)]*\)\s*(?::[^{]*)?\{", cpp_text)
    if not m:
        return ""
    i = m.end() - 1  # index of the opening '{'
    depth = 0
    for j in range(i, len(cpp_text)):
        c = cpp_text[j]
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                return cpp_text[i + 1:j]
    return ""


def _coerce_scalar(rhs: str):
    rhs = rhs.strip()
    if rhs in ("true", "false"):
        return rhs == "true"
    if re.fullmatch(r"[+-]?\d+", rhs):
        return int(rhs)
    try:
        f = float(rhs)
        return f if (f == f and f not in (float("inf"), float("-inf"))) else rhs
    except ValueError:
        return rhs


def _unwrap_std_string(expr: str) -> str:
    """Codegen wraps string input defaults as std::string("..."); unwrap to the
    inner literal so the recorded default is the value, not the C++ expression."""
    m = re.fullmatch(r'std::string\((.*)\)', expr.strip(), re.DOTALL)
    return m.group(1).strip() if m else expr


def _strategy_value(key: str, rhs: str):
    """One declared strategy() value as the provenance spells it. The generated
    constructor stores PineStrategyConfig's enum members as int
    (`static_cast<int>(QtyType::FIXED)`); a pre-R4-C one assigned the enum."""
    rhs = rhs.strip()
    cast = re.fullmatch(r"static_cast<\s*\w+\s*>\((.*)\)", rhs, re.DOTALL)
    if cast:
        rhs = cast.group(1).strip()
    if key in ("default_qty_type", "commission_type"):
        names, index = ((_QTY_TYPE, _QTY_TYPE_INDEX) if key == "default_qty_type"
                        else (_COMM_TYPE, _COMM_TYPE_INDEX))
        value = _coerce_scalar(rhs)
        if isinstance(value, int) and not isinstance(value, bool):
            return index.get(value, rhs)
        return names.get(rhs.split("::")[-1], rhs)
    if key == "close_entries_rule":
        return "ANY" if _coerce_scalar(rhs) is True else "FIFO"
    return _coerce_scalar(rhs)


def parse_strategy_params(cpp_text: str) -> dict:
    """Parse strategy() header defaults from the constructor body only: the
    PineStrategyConfig the generated constructor fills (`cfg.<member> = ...;`),
    or a pre-R4-C constructor's member writes (`<member>_ = ...;`)."""
    out: dict = {}
    body = _ctor_body(cpp_text)
    decl = _CFG_DECL_RE.search(body)
    if decl:
        field = re.compile(r"\b" + re.escape(decl.group(1)) + r"\.(\w+)\s*=\s*([^;]+);")
        for fld, rhs in field.findall(body):
            key = _CFG_FIELD_KEY.get(fld)
            if key:
                out[key] = _strategy_value(key, rhs)
    for fld, rhs in re.findall(r"(\w+_)\s*=\s*([^;]+);", body):
        key = _STRAT_FIELD_KEY.get(fld)
        if key:
            out[key] = _strategy_value(key, rhs)
    return out


def effective_strategy(cpp_text: str, overrides: dict | None) -> dict:
    """Canonical seed -> ctor-parsed defaults -> user overrides (string wins)."""
    s = dict(STRATEGY_SEED)
    s.update(parse_strategy_params(cpp_text))
    for k, v in (overrides or {}).items():
        s[k] = v
    return s


def parse_inputs(cpp_text: str) -> dict:
    """Parse every get_input_*("title", default) call; dedup by title (first wins)."""
    out: dict = {}
    for typ, title, dflt in _INPUT_RE.findall(cpp_text):
        if title in out:
            continue
        d = _unwrap_std_string(dflt.strip())
        if d.startswith('"') and d.endswith('"') and len(d) >= 2:
            val = d[1:-1]
        elif typ == "source":
            val = d
        else:
            val = _coerce_scalar(d)
        out[title] = {"type": typ, "default": val}
    return out


def effective_inputs(cpp_text: str, inputs_applied: dict | None) -> dict:
    """All declared inputs with {type, default, value}; value = override or default.
    Applied inputs with no matching declaration are appended best-effort."""
    applied = inputs_applied or {}
    out: dict = {}
    for title, meta in parse_inputs(cpp_text).items():
        out[title] = {
            "type": meta["type"],
            "default": meta["default"],
            "value": applied.get(title, meta["default"]),
        }
    for title, v in applied.items():
        if title not in out:
            out[title] = {"type": "unknown", "default": None, "value": v}
    return out


def _sha256_file(path) -> str | None:
    try:
        h = hashlib.sha256()
        with open(path, "rb") as f:
            for chunk in iter(lambda: f.read(65536), b""):
                h.update(chunk)
        return h.hexdigest()
    except OSError:
        return None


def _codegen_version() -> str:
    if _ilmd is None:
        return "unknown"
    try:
        return _ilmd.version("pineforge-codegen")
    except MemoryError:
        raise
    except Exception:
        return "unknown"


def build_provenance(engine: dict, cpp_path, transpiled: bool,
                     inputs_applied: dict, overrides_applied: dict,
                     runtime: dict | None, *, source_feed_sha256: str) -> dict:
    if not isinstance(source_feed_sha256, str) or not re.fullmatch(
            r"[0-9a-f]{64}", source_feed_sha256):
        raise ValueError("source_feed_sha256 must be a lowercase SHA-256 hex digest")
    cpp_text = ""
    cpp_sha = None
    if cpp_path:
        cpp_sha = _sha256_file(cpp_path)
        try:
            with open(cpp_path, "r", encoding="utf-8", errors="replace") as f:
                cpp_text = f.read()
        except OSError:
            cpp_text = ""
    return {
        "engine": engine,
        "feed": {
            "canonicalization": SOURCE_FEED_CANONICALIZATION,
            "source_values_sha256": source_feed_sha256,
        },
        "codegen": {
            "version": _codegen_version(),
            "generated_cpp_sha256": cpp_sha,
            "transpiled_from_pine": bool(transpiled),
        },
        "strategy": effective_strategy(cpp_text, overrides_applied),
        "inputs": effective_inputs(cpp_text, inputs_applied),
        "applied": {
            "inputs": dict(inputs_applied or {}),
            "overrides": dict(overrides_applied or {}),
        },
        "runtime": runtime or {},
    }


# Product accepted-type domain for exact Python integers: JavaScript
# Number.MAX/MIN_SAFE_INTEGER (= ±(2**53 - 1)). Rejecting larger exact ints
# guarantees unique lossless integer identity across generic ECMAScript
# consumers. This is not a claim that every such magnitude must round as
# binary64 — e.g. float(2**53) is exactly representable and remains legal
# on the float path, while exact int(2**53) is deliberately outside the
# product integer domain. Out-of-domain provenance yields no fingerprint
# under existing callers (exception → fingerprint None / skipped).
# Booleans are handled separately (bool subclasses int).
_JS_MAX_SAFE_INTEGER = 9007199254740991
_JS_MIN_SAFE_INTEGER = -9007199254740991


def _canonical_json_number(num: float) -> str:
    """Serialize a finite IEEE-754 float via ECMAScript NumberToString.

    Matches ECMAScript NumberToString (RFC 8785 / JCS numeric form):
    integral values have no trailing ``.0``, ``±0`` is ``0``, and
    scientific notation uses ES exponent thresholds (``e`` when the
    exponent is < -6 or >= 21). Non-finite values raise ValueError.
    Float subclasses are normalized via base ``float.__float__`` first so
    hooks such as ``__float__``/``__abs__``/comparisons/``__repr__`` cannot
    alter the underlying binary64 value used for math and emission.
    """
    # Plain built-in float: ignore subclass __float__/__abs__/__lt__/...
    num = float.__float__(num)
    if not math.isfinite(num):
        raise ValueError(
            "non-finite numbers are not permitted in fingerprint JSON")
    if num == 0.0:
        return "0"
    negative = num < 0
    r = repr(abs(num))
    if "e" in r or "E" in r:
        mant, exp_s = r.lower().split("e")
        exp = int(exp_s)
        if "." in mant:
            whole, frac = mant.split(".")
            digits_raw = whole + frac
            n = exp + len(whole)
        else:
            digits_raw = mant
            n = exp + len(digits_raw)
    else:
        if "." in r:
            whole, frac = r.split(".")
            digits_raw = whole + frac
            n = len(whole)
        else:
            digits_raw = r
            n = len(digits_raw)
    # Leading-zero strip adjusts n so value = int(digits)*10^(n-k) holds.
    lead = len(digits_raw) - len(digits_raw.lstrip("0"))
    digits = digits_raw.lstrip("0") or "0"
    if digits != "0":
        n -= lead
    while len(digits) > 1 and digits[-1] == "0":
        digits = digits[:-1]
    k = len(digits)
    sign = "-" if negative else ""
    if 0 < n <= 21:
        if k <= n:
            return sign + digits + ("0" * (n - k))
        return sign + digits[:n] + "." + digits[n:]
    if -6 < n <= 0:
        return sign + "0." + ("0" * (-n)) + digits
    exp = n - 1
    exp_s = f"+{exp}" if exp >= 0 else str(exp)
    if k == 1:
        return sign + digits + "e" + exp_s
    return sign + digits[0] + "." + digits[1:] + "e" + exp_s


def _reject_unpaired_surrogates(s: str, *, what: str) -> None:
    """Fail closed on unpaired UTF-16 surrogates (invalid I-JSON / UTF-8)."""
    for ch in s:
        cp = ord(ch)
        if 0xD800 <= cp <= 0xDFFF:
            raise ValueError(
                f"unpaired UTF-16 surrogate in fingerprint JSON {what}")


def _canonical_json_string(s: str) -> str:
    """Serialize a string in RFC 8785 / JCS string form.

    JSON control characters, quotes, and backslashes are escaped; valid
    Unicode (including non-ASCII, emoji, and U+2028/U+2029) is emitted as
    raw code points (not ``ensure_ascii`` ``\\uXXXX`` escapes). Unpaired
    surrogates raise ValueError rather than producing invalid I-JSON.
    Str subclasses are normalized via base ``str.__str__`` first so
    ``__str__``/``__iter__`` hooks cannot redirect iteration or emission.
    """
    # Plain built-in str: ignore subclass __str__/__iter__/...
    s = str.__str__(s)
    _reject_unpaired_surrogates(s, what="string")
    return json.dumps(s, ensure_ascii=False)


def _utf16_code_unit_key(s: str) -> bytes:
    """Object-key sort key matching JCS / ECMAScript UTF-16 code unit order.

    Str subclasses are normalized via base ``str.__str__`` first so
    ``__str__``/``__iter__``/``encode`` hooks cannot corrupt key order or
    hide unpaired surrogates.
    """
    # Plain built-in str: ignore subclass __str__/__iter__/encode hooks.
    s = str.__str__(s)
    _reject_unpaired_surrogates(s, what="object key")
    return s.encode("utf-16-be")


def _canonical_fingerprint_json(value) -> str:
    """Canonical JSON text for fingerprint token/digest bytes.

    Direct RFC 8785 / JCS-style canonical writer over the accepted Python
    value tree. The resulting UTF-8 token bytes are authoritative for
    ``digest``; verifiers should hash those bytes rather than assuming plain
    ``JSON.stringify`` is itself JCS (it does not sort keys or implement
    full JCS). Over values parsed under a JavaScript / IEEE-754 binary64
    number model, this matches a JCS direct encoder for the accepted types:
    - objects: each key is normalized once via base ``str.__str__`` to a
      plain built-in str; keys sorted by UTF-16 code unit order on those
      normalized names; no whitespace. Duplicate normalized names raise
      ValueError (fail closed — distinct str-subclass keys can override
      ``__eq__``/``__hash__`` so both coexist in a Python dict while
      ``str.__str__`` yields the same text; emitting both would produce
      duplicate JSON names that JS silently drops). Non-str keys raise
      TypeError. The retained original key is used only for value lookup.
    - arrays: element order preserved; no whitespace
    - numbers (float): ECMAScript NumberToString for every finite IEEE-754
      value after base ``float.__float__`` normalization (subclass hooks
      ignored); non-finite numbers raise ValueError
    - numbers (int): decimal digits only for exact integers inside the
      product safe-integer domain [-(2**53-1), 2**53-1]. This is a strict
      accepted-type policy guaranteeing unique lossless integer identity
      across generic ECMAScript consumers — not a claim that every larger
      individual value is unrepresentable as binary64. Exact integers
      outside the domain raise ValueError (e.g. int 2**53); isolated
      binary64 floats such as float(2**53) remain legal via the float path.
      Int subclasses (e.g. IntEnum) are normalized via base ``int.__index__``
      to a plain built-in int before domain checks and digit emission, so
      ``__index__``/``__int__``/comparison/``__str__``/``__repr__``/
      ``__format__`` hooks cannot change the value or bypass rejection.
      Booleans are not integers.
    - strings: JCS form — control/quote/backslash escapes, raw valid
      Unicode; unpaired surrogates raise ValueError. Str subclasses are
      normalized via base ``str.__str__`` so ``__str__``/``__iter__``/
      ``encode`` hooks cannot change emission, key order, or bypass
      surrogate rejection.
    - bools/null: ``true`` / ``false`` / ``null``
    """
    if value is None:
        return "null"
    if value is True:
        return "true"
    if value is False:
        return "false"
    if isinstance(value, str):
        return _canonical_json_string(value)
    if isinstance(value, int) and not isinstance(value, bool):
        # Plain built-in int via base slot: subclass __index__/__int__/
        # comparison hooks must not bypass domain checks or alter digits
        # (Python 3.9 IntEnum str was "Enum.NAME").
        value = int.__index__(value)
        if value < _JS_MIN_SAFE_INTEGER or value > _JS_MAX_SAFE_INTEGER:
            raise ValueError(
                "integers outside the JavaScript safe-integer range "
                f"[{_JS_MIN_SAFE_INTEGER}, {_JS_MAX_SAFE_INTEGER}] "
                "are not permitted in fingerprint JSON")
        return int.__repr__(value)
    if isinstance(value, float):
        return _canonical_json_number(value)
    if isinstance(value, list):
        return "[" + ",".join(
            _canonical_fingerprint_json(v) for v in value) + "]"
    if isinstance(value, dict):
        # Normalize each original key exactly once to a plain built-in str.
        # Distinct str subclasses can override __eq__/__hash__ so two keys
        # coexist while str.__str__ yields the same text; emit the
        # normalized name, look up values via the retained original key,
        # and fail closed on duplicate normalized names.
        items = []  # (normalized_key, original_key)
        seen_normalized = set()
        for k in value.keys():
            if not isinstance(k, str):
                raise TypeError(
                    "fingerprint JSON object keys must be str, "
                    f"got {type(k).__name__}")
            nk = str.__str__(k)
            if nk in seen_normalized:
                raise ValueError(
                    "duplicate fingerprint JSON object key after "
                    f"str normalization: {nk!r}")
            seen_normalized.add(nk)
            items.append((nk, k))
        parts = []
        for nk, orig in sorted(items, key=lambda ik: _utf16_code_unit_key(ik[0])):
            parts.append(
                _canonical_json_string(nk) + ":"
                + _canonical_fingerprint_json(value[orig]))
        return "{" + ",".join(parts) + "}"
    raise TypeError(
        f"fingerprint JSON cannot encode {type(value).__name__}")


def build_fingerprint(provenance: dict) -> dict:
    """Build ``{token, digest, provenance}`` for a provenance dict.

    ``token`` is base64 of the canonical UTF-8 JSON bytes; ``digest`` is
    ``sha256:`` + hex of those same bytes. Verifiers should treat the decoded
    token bytes as authoritative and hash them directly. Re-canonicalizing a
    decoded value tree requires an RFC 8785/JCS direct encoder with an
    IEEE-754 binary64 number model — default Python ``json.loads`` may yield
    ints outside the product integer domain for tokens such as ``1e20``
    (``100000000000000000000``). Project tests that rebuild from token text
    use ``json.loads(text, parse_int=float)``. Out-of-domain inputs raise
    here; existing callers yield no fingerprint (``None`` / skip).
    """
    canonical = _canonical_fingerprint_json(provenance)
    raw = canonical.encode("utf-8")
    return {
        "token": base64.b64encode(raw).decode("ascii"),
        "digest": "sha256:" + hashlib.sha256(raw).hexdigest(),
        "provenance": provenance,
    }
# <<< fingerprint helpers


def _fingerprint_strategy(cpp_path: Path, receipt: dict, overrides: dict) -> dict:
    """Resolve the existing fingerprint fields without assuming any defaults."""
    required = STRATEGY_SEED.keys() | overrides.keys()
    strategy = {}
    for row in receipt.get("overrides") or ():
        name = row.get("name")
        text = row.get("effective_value")
        if name not in required or not isinstance(text, str) or not text:
            continue
        # Even whole-valued doubles arrive as text in the receipt.
        value = float(text) if row.get("type") == "float" else _coerce_scalar(text)
        # Preserve an override's spelling in existing digests only when it
        # denotes the effective value, including a qualified enum or index.
        wire = overrides.get(name)
        options = row.get("options") or ()
        if wire is not None and (
                _coerce_scalar(wire) == value
                or (text in options and (wire.rsplit(".", 1)[-1].lower() == text.lower()
                                         or wire == str(options.index(text))))):
            value = wire
        strategy[name] = value

    if required - strategy.keys():
        with suppress(OSError):
            cpp = cpp_path.read_text(encoding="utf-8", errors="replace")
            # Comments and quoted examples are not constructor assignments.
            cpp = re.sub(r"""//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'""",
                         " ", cpp, flags=re.DOTALL)
            for name, value in parse_strategy_params(cpp).items():
                strategy.setdefault(name, value)
    missing = required - strategy.keys()
    if missing:
        raise ValueError("missing strategy settings in strategy_get_effective_settings "
                         "and generated.cpp: " + ", ".join(sorted(missing)))
    return strategy


# Timestamped quote->account FX is fingerprinted from the exact values passed
# through the C ABI, not merely from provider-file metadata.  The raw file hash
# remains useful provenance, while this canonical digest proves the effective
# broker input independently of JSON key order or whitespace.
ACCOUNT_CURRENCY_FX_CANONICALIZATION = "pf-account-currency-fx-i64-f64-le-v1"
_ACCOUNT_CURRENCY_FX_HASH_PREFIX = \
    b"pineforge:account-currency-fx:i64-f64-le:v1\0"
_ACCOUNT_CURRENCY_FX_RECORD = struct.Struct("<qd")


def _account_currency_fx_values_sha256(timestamps, rates) -> str:
    if len(timestamps) != len(rates) or not timestamps:
        raise ValueError(
            "account_currency_fx_series requires equal non-empty timestamp/rate arrays")
    h = hashlib.sha256()
    h.update(_ACCOUNT_CURRENCY_FX_HASH_PREFIX)
    previous_timestamp = None
    for raw_timestamp, raw_rate in zip(timestamps, rates):
        timestamp = int(raw_timestamp)
        rate = float(raw_rate)
        if previous_timestamp is not None and timestamp <= previous_timestamp:
            raise ValueError(
                "account_currency_fx_series timestamps must be strictly increasing")
        if not math.isfinite(rate) or rate <= 0.0:
            raise ValueError(
                "account_currency_fx_series rates must be positive and finite")
        h.update(_ACCOUNT_CURRENCY_FX_RECORD.pack(timestamp, rate))
        previous_timestamp = timestamp
    return h.hexdigest()


def _effective_account_currency_fx_scalar(run_kwargs: dict) -> float:
    metadata = run_kwargs.get("syminfo_metadata")
    raw_value = metadata.get("account_currency_fx", 1.0) \
        if isinstance(metadata, dict) else 1.0
    try:
        value = float(raw_value)
    except (TypeError, ValueError):
        return 1.0
    return value if math.isfinite(value) and value > 0.0 else 1.0


def build_runtime_provenance(run_kwargs: dict, trade_start_ms: int | None) -> dict:
    """Return the effective runtime settings that participate in a fingerprint."""
    fx_scalar = _effective_account_currency_fx_scalar(run_kwargs)
    fx_series = run_kwargs.get("account_currency_fx_series")
    fx_summary = None
    if fx_series:
        timestamps, rates = fx_series
        fx_summary = {
            "canonicalization": ACCOUNT_CURRENCY_FX_CANONICALIZATION,
            "effective_values_sha256":
                _account_currency_fx_values_sha256(timestamps, rates),
            "source_file_sha256": run_kwargs.get(
                "account_currency_fx_source_sha256") or "",
            "fallback_account_per_quote": fx_scalar,
            "points": len(timestamps),
            "first_effective_ms": int(timestamps[0]),
            "last_effective_ms": int(timestamps[-1]),
        }
    runtime = {
        "input_tf": run_kwargs.get("input_tf") or "",
        "script_tf": run_kwargs.get("script_tf") or "",
        "bar_magnifier": bool(run_kwargs.get("bar_magnifier")),
        "magnifier_samples": int(run_kwargs.get("magnifier_samples") or 4),
        "magnifier_distribution": run_kwargs.get("magnifier_distribution") or "ENDPOINTS",
        "chart_timezone": run_kwargs.get("chart_timezone") or "",
        "trade_start_ms": None if trade_start_ms is None else int(trade_start_ms),
        "account_currency_fx_scalar": fx_scalar,
        "account_currency_fx_series": fx_summary,
    }
    aux_path = run_kwargs.get("aux_security_ohlcv_csv")
    if aux_path is not None:
        runtime["aux_security_feed"] = {
            "input_tf": run_kwargs.get("aux_security_input_tf") or "",
            "source_path": str(Path(aux_path).resolve()),
            "source_file_sha256": run_kwargs.get(
                "aux_security_source_file_sha256") or "",
            "source_values_sha256": run_kwargs.get(
                "aux_security_source_feed_sha256") or "",
        }
    # The second, finer auxiliary feed, in the first feed's four fields. A run
    # without it carries no such entry, so its fingerprint is what it was.
    finer_path = run_kwargs.get("aux_security_finer_ohlcv_csv")
    if finer_path is not None:
        runtime["aux_security_finer_feed"] = {
            "input_tf": run_kwargs.get("aux_security_finer_input_tf") or "",
            "source_path": str(Path(finer_path).resolve()),
            "source_file_sha256": run_kwargs.get(
                "aux_security_finer_source_file_sha256") or "",
            "source_values_sha256": run_kwargs.get(
                "aux_security_finer_source_feed_sha256") or "",
        }
    native_feeds = run_kwargs.get("native_security_feeds")
    if native_feeds:
        # One entry per requested timeframe served by the exchange's own bars
        # (strategy_set_native_security_feed): the file identity resolved at
        # inputs time and, when the run supplied it, the parsed-values digest.
        runtime["native_security_feeds"] = {
            str(tf): {
                "source_path": str(Path(entry["path"]).resolve()),
                "source_file_sha256": entry.get("source_file_sha256") or "",
                "source_values_sha256": entry.get("source_values_sha256") or "",
            }
            for tf, entry in sorted(native_feeds.items())
        }
    tail = run_kwargs.get("ohlcv_tail_bar")
    if tail is not None:
        runtime["ohlcv_tail_bar"] = [int(tail[0])] + [float(x) for x in tail[1:]]
    if run_kwargs.get("magnifier_chart") is not None:
        runtime["magnifier_chart"] = run_kwargs["magnifier_chart"]
    calendar = _session_calendar_provenance(run_kwargs.get("syminfo_metadata"))
    if calendar is not None:
        runtime["session_calendar"] = calendar
    quote = run_kwargs.get("report_terminal_quote")
    if quote is not None:
        runtime["report_terminal_quote"] = {
            "time_ms": int(quote[0]),
            "close": float(quote[1]),
            "source_file_sha256": run_kwargs.get("report_terminal_quote_source_sha256") or "",
        }
    return runtime


def _session_calendar_provenance(metadata) -> dict | None:
    """The session calendar a run hands the Pine host (the "symbol_calendar_*"
    syminfo metadata _session_calendar_metadata writes): its day count and
    the sha256 of its days, one "open,close" line each; None without one."""
    if not isinstance(metadata, dict) or "symbol_calendar_days" not in metadata:
        return None
    days = int(metadata["symbol_calendar_days"])
    digest = hashlib.sha256()
    for index in range(days):
        open_ms = int(metadata[f"symbol_calendar_open:{index}"])
        close_ms = int(metadata[f"symbol_calendar_close:{index}"])
        digest.update(f"{open_ms},{close_ms}\n".encode("ascii"))
    return {"days": days, "sessions_sha256": digest.hexdigest()}


# --- ctypes mirror of <pineforge/pineforge.h> -------------------------
#
# Field order, types, and widths must match the C struct exactly. The
# runtime library has corresponding static_assert(sizeof(...) == ...) and
# offsetof checks in src/c_abi.cpp; if any of these structs drift, the
# library fails to compile.

class CachePolicyEntryC(ctypes.Structure):
    """Native C alignment; mirrors pf_cache_policy_entry_v1."""
    _fields_ = [("kind", ctypes.c_uint32),
                ("reserved", ctypes.c_uint32),
                ("capacity_bytes", ctypes.c_uint64)]


class CachePolicyC(ctypes.Structure):
    """Caller-owned entries are copied by strategy_set_cache_policy_v1."""
    _fields_ = [("struct_size", ctypes.c_uint32),
                ("version", ctypes.c_uint32),
                ("entry_count", ctypes.c_uint64),
                ("entries", ctypes.POINTER(CachePolicyEntryC)),
                ("reserved", ctypes.c_uint32 * 2)]


def apply_ledger_cache_policy(lib, state, capacity_bytes: int | None = None) -> None:
    """Replace policy with omitted/AUTO ledger or explicit finite byte entry.

    Other kinds use runtime defaults; no default-size literal is projected.
    Every request requires the runtime setter, including omission/AUTO.
    """
    if capacity_bytes is not None:
        if type(capacity_bytes) is not int:
            raise TypeError("ledger cache capacity must be integer bytes or None")
        if not 0 <= capacity_bytes <= (1 << 64) - 1:
            raise ValueError("ledger cache capacity is outside uint64")
    setter = getattr(lib, "strategy_set_cache_policy_v1", None)
    if setter is None:
        raise RuntimeError("ledger cache policy requires strategy_set_cache_policy_v1")
    setter.argtypes = [ctypes.c_void_p, ctypes.POINTER(CachePolicyC)]
    setter.restype = ctypes.c_int
    entries = ((CachePolicyEntryC * 1)(CachePolicyEntryC(
        kind=1, reserved=0, capacity_bytes=capacity_bytes))
        if capacity_bytes is not None else None)
    policy = CachePolicyC(struct_size=ctypes.sizeof(CachePolicyC), version=1,
                          entry_count=1 if entries is not None else 0, entries=entries)
    if setter(state, ctypes.byref(policy)) != 0:
        details = []
        for name in ("strategy_get_last_error_code", "strategy_get_last_error_args"):
            getter = getattr(lib, name, None)
            if getter is not None:
                getter.argtypes = [ctypes.c_void_p]
                getter.restype = ctypes.c_char_p
                details.append((getter(state) or b"").decode("utf-8", errors="replace"))
        raise RuntimeError("cache policy rejected: " + " ".join(details))


class BarC(ctypes.Structure):
    _fields_ = [
        ("open", ctypes.c_double),
        ("high", ctypes.c_double),
        ("low", ctypes.c_double),
        ("close", ctypes.c_double),
        ("volume", ctypes.c_double),
        ("timestamp", ctypes.c_int64),
    ]


class TradeTickC(ctypes.Structure):
    """Mirror of pf_trade_tick_t for historical -> realtime handoff."""
    _fields_ = [
        ("timestamp", ctypes.c_int64),
        ("sequence", ctypes.c_uint64),
        ("price", ctypes.c_double),
        ("quantity", ctypes.c_double),
    ]


class TradeC(ctypes.Structure):
    _fields_ = [
        ("entry_time", ctypes.c_int64),
        ("exit_time", ctypes.c_int64),
        ("entry_price", ctypes.c_double),
        ("exit_price", ctypes.c_double),
        ("pnl", ctypes.c_double),
        ("pnl_pct", ctypes.c_double),
        ("is_long", ctypes.c_int),
        ("max_runup", ctypes.c_double),
        ("max_drawdown", ctypes.c_double),
        ("qty", ctypes.c_double),
        ("commission", ctypes.c_double),
        ("entry_bar_index", ctypes.c_int32),
        ("exit_bar_index", ctypes.c_int32),
        # ABI v3: 1 on the range-end close of a position still open after the
        # final bar (TradingView's deep-backtest accounting; pineforge.h).
        ("open_at_end", ctypes.c_int32),
        ("entry_commission", ctypes.c_double),
    ]


class TradeStatsC(ctypes.Structure):
    """Mirror of pf_trade_stats_t (ABI v2)."""
    _fields_ = [
        ("num_trades", ctypes.c_int32), ("num_wins", ctypes.c_int32),
        ("num_losses", ctypes.c_int32), ("num_even", ctypes.c_int32),
        ("percent_profitable", ctypes.c_double),
        ("net_profit", ctypes.c_double), ("net_profit_pct", ctypes.c_double),
        ("gross_profit", ctypes.c_double), ("gross_profit_pct", ctypes.c_double),
        ("gross_loss", ctypes.c_double), ("gross_loss_pct", ctypes.c_double),
        ("profit_factor", ctypes.c_double),
        ("avg_trade", ctypes.c_double), ("avg_trade_pct", ctypes.c_double),
        ("avg_win", ctypes.c_double), ("avg_win_pct", ctypes.c_double),
        ("avg_loss", ctypes.c_double), ("avg_loss_pct", ctypes.c_double),
        ("ratio_avg_win_avg_loss", ctypes.c_double),
        ("largest_win", ctypes.c_double), ("largest_win_pct", ctypes.c_double),
        ("largest_loss", ctypes.c_double), ("largest_loss_pct", ctypes.c_double),
        ("commission_paid", ctypes.c_double),
        ("expectancy", ctypes.c_double),
        ("max_consecutive_wins", ctypes.c_int32), ("max_consecutive_losses", ctypes.c_int32),
        ("avg_bars_in_trade", ctypes.c_double), ("avg_bars_in_wins", ctypes.c_double),
        ("avg_bars_in_losses", ctypes.c_double),
    ]


class EquityStatsC(ctypes.Structure):
    """Mirror of pf_equity_stats_t (ABI v2)."""
    _fields_ = [
        ("max_equity_drawdown", ctypes.c_double), ("max_equity_drawdown_pct", ctypes.c_double),
        ("max_equity_runup", ctypes.c_double), ("max_equity_runup_pct", ctypes.c_double),
        ("buy_hold_return", ctypes.c_double), ("buy_hold_return_pct", ctypes.c_double),
        # The C field names. The JSON report keys of these two stay
        # sharpe_tv / sortino_tv (ADR-0001, "Deprecated public spellings").
        ("sharpe_monthly", ctypes.c_double), ("sortino_monthly", ctypes.c_double),
        ("sharpe_bar", ctypes.c_double), ("sortino_bar", ctypes.c_double),
        ("cagr", ctypes.c_double), ("calmar", ctypes.c_double),
        ("recovery_factor", ctypes.c_double), ("time_in_market_pct", ctypes.c_double),
        ("open_pl", ctypes.c_double),
    ]


class MetricsC(ctypes.Structure):
    """Mirror of pf_metrics_t (ABI v2)."""
    _fields_ = [("all", TradeStatsC), ("longs", TradeStatsC),
                ("shorts", TradeStatsC), ("equity", EquityStatsC)]


class EquityPointC(ctypes.Structure):
    """Mirror of pf_equity_point_t (ABI v2)."""
    _fields_ = [("time_ms", ctypes.c_int64), ("equity", ctypes.c_double),
                ("open_profit", ctypes.c_double)]


class SecurityDiagC(ctypes.Structure):
    _fields_ = [
        ("sec_id", ctypes.c_int),
        ("feed_count", ctypes.c_int64),
        ("eval_complete_count", ctypes.c_int64),
        ("eval_partial_count", ctypes.c_int64),
    ]


class TraceEntryC(ctypes.Structure):
    _fields_ = [
        ("timestamp", ctypes.c_int64),
        ("bar_index", ctypes.c_int32),
        ("name_id", ctypes.c_int32),
        ("value", ctypes.c_double),
    ]


class ReportC(ctypes.Structure):
    _fields_ = [
        ("total_trades", ctypes.c_int),
        ("trades", ctypes.POINTER(TradeC)),
        ("trades_len", ctypes.c_int),
        ("net_profit", ctypes.c_double),
        ("input_bars_processed", ctypes.c_int64),
        ("script_bars_processed", ctypes.c_int64),
        ("security_feeds_total", ctypes.c_int64),
        ("security_eval_complete_total", ctypes.c_int64),
        ("security_eval_partial_total", ctypes.c_int64),
        ("magnifier_sub_bars_total", ctypes.c_int64),
        ("magnifier_sample_ticks_total", ctypes.c_int64),
        ("input_tf_seconds", ctypes.c_int),
        ("script_tf_seconds", ctypes.c_int),
        ("script_tf_ratio", ctypes.c_int),
        ("needs_aggregation", ctypes.c_int),
        ("bar_magnifier_enabled", ctypes.c_int),
        ("security_diag", ctypes.POINTER(SecurityDiagC)),
        ("security_diag_len", ctypes.c_int),
        ("trace", ctypes.POINTER(TraceEntryC)),
        ("trace_len", ctypes.c_int),
        ("trace_names", ctypes.POINTER(ctypes.c_char_p)),
        ("trace_names_len", ctypes.c_int),
        ("metrics", MetricsC),
        ("equity_curve", ctypes.POINTER(EquityPointC)),
        ("equity_curve_len", ctypes.c_int64),  # int64 in the C header, NOT c_int
        ("broker_state_hash", ctypes.POINTER(ctypes.c_uint64)),
        ("broker_state_hash_len", ctypes.c_int64),
    ]


# ABI version this harness mirrors (PF_ABI_VERSION in pineforge.h).
# pf_report_t is CALLER-allocated: running an old .so against the v3
# ReportC mirror (or vice versa) silently corrupts memory, so the .so's
# pf_abi_version() export is asserted before any run. v3 appended
# pf_trade_t::open_at_end (TradeC above); v4 appended the live-runtime
# accessors and grew pf_report_t with the broker_state_hash array after
# equity_curve_len; v5 retains that layout and requires a 1.8.0 module rebuild.
# v6 appends limit_fill_penetration_ticks to pf_native_run_spec_v1 in 1.15.0
# without growing the C report/trade layouts.
# test_run_strategy_range_end.py pins this constant to the header's
# macro, because the campaign's verifier runs every probe through THIS
# harness and a stale guard here is a run-error on every slug. The
# range-end check on 2026-09-02 failed all 64 probes with the same
# mismatch: ".so reports 3, harness expects 2".
EXPECTED_PF_ABI = 10  # ABI 10, 2.0.0: order machine, native margin notice, pending order mirror.


def _check_abi(lib: ctypes.CDLL) -> None:
    try:
        lib.pf_abi_version.restype = ctypes.c_int
        abi = lib.pf_abi_version()
    except AttributeError:
        raise RuntimeError(
            "strategy .so predates pf_abi_version (ABI v1); rebuild it against "
            "the current pineforge runtime (pf_report_t grew).")
    if abi != EXPECTED_PF_ABI:
        raise RuntimeError(
            f"pineforge ABI mismatch: .so reports {abi}, harness expects "
            f"{EXPECTED_PF_ABI}; rebuild.")


class PfVersionC(ctypes.Structure):
    """Mirror of pf_version_t (returned by value from pf_version_get)."""
    _fields_ = [("major", ctypes.c_int), ("minor", ctypes.c_int),
                ("patch", ctypes.c_int), ("commit_sha", ctypes.c_char_p)]


class PfFieldDescC(ctypes.Structure):
    """Mirror of pf_field_desc_t (<pineforge/pending_order_mirror.hpp>): one
    row of the self-describing pf_pending_order_v1_t field table returned by
    strategy_pending_order_layout (ABI v4 live-runtime surface, task 7)."""
    _fields_ = [("name", ctypes.c_char_p), ("type", ctypes.c_char_p),
                ("offset", ctypes.c_uint32), ("size", ctypes.c_uint32)]


# C type spelling in a pf_field_desc_t row -> ctypes scalar. `char[N]` is
# handled separately (an N-byte c_char array).
_PF_FIELD_CTYPES = {
    "uint8_t": ctypes.c_uint8,
    "uint32_t": ctypes.c_uint32,
    "int32_t": ctypes.c_int32,
    "int64_t": ctypes.c_int64,
    "uint64_t": ctypes.c_uint64,
    "double": ctypes.c_double,
}
_PF_CHAR_ARRAY_RE = re.compile(r"^char\[(\d+)\]$")
PENDING_ORDER_STRUCT_VERSION = 1
# strategy_pending_order_fill_qty partition codes (pineforge.h, ABI v4 task 8).
FILL_QTY_PARTITIONS = {
    0: "EXPLICIT", 1: "FROZEN_PLACEMENT", 2: "DEFAULT_STOP_PLACEMENT", 3: "AT_FILL"}


def _nan_to_none(x: float) -> float | None:
    """NaN / inf sentinels -> None (JSON null); finite doubles unchanged."""
    x = float(x)
    return x if math.isfinite(x) else None


def _pending_order_layout(lib: ctypes.CDLL) -> list[tuple[str, str, int, int]]:
    """Read strategy_pending_order_layout() into [(name, type, offset, size)]."""
    count = ctypes.c_int(0)
    descs = lib.strategy_pending_order_layout(ctypes.byref(count))
    return [(descs[i].name.decode("ascii"), descs[i].type.decode("ascii"),
             int(descs[i].offset), int(descs[i].size)) for i in range(count.value)]


def build_pending_order_struct(layout: list[tuple[str, str, int, int]]) -> type:
    """Build the ctypes.Structure mirroring pf_pending_order_v1_t FROM THE
    RUNTIME'S OWN FIELD TABLE (strategy_pending_order_layout), never from a
    hand-typed field list: the mirror is append-only and generated from
    engine.hpp (scripts/gen_pending_order_mirror.py), so a reader typed by
    hand would silently desynchronise the first time intent row grows.
    Every ctypes offset/size is cross-checked against the table and a
    mismatch raises rather than mis-reading the book."""
    if not layout:
        raise RuntimeError("strategy_pending_order_layout returned no fields")
    fields = []
    for name, ctype, offset, size in layout:
        m = _PF_CHAR_ARRAY_RE.match(ctype)
        if m:
            ct = ctypes.c_char * int(m.group(1))
        elif ctype in _PF_FIELD_CTYPES:
            ct = _PF_FIELD_CTYPES[ctype]
        else:
            raise RuntimeError(
                f"strategy_pending_order_layout: field {name!r} has unknown C type "
                f"{ctype!r}; extend _PF_FIELD_CTYPES in run_strategy.py")
        if ctypes.sizeof(ct) != size:
            raise RuntimeError(
                f"strategy_pending_order_layout: field {name!r} ({ctype}) is {size} "
                f"bytes in the runtime but {ctypes.sizeof(ct)} in ctypes")
        fields.append((name, ct))
    if fields[0][0] != "struct_version" or fields[1][0] != "size":
        raise RuntimeError(
            "strategy_pending_order_layout: table must start with struct_version, size; "
            f"got {[f[0] for f in fields[:2]]}")
    cls = type("IntentRowV1", (ctypes.Structure,), {"_fields_": fields})
    for name, _ctype, offset, _size in layout:
        got = getattr(cls, name).offset
        if got != offset:
            raise RuntimeError(
                f"strategy_pending_order_layout: field {name!r} is at byte {offset} in the "
                f"runtime but ctypes placed it at {got} (natural alignment differs?)")
    last_name, _, last_off, last_size = layout[-1]
    if ctypes.sizeof(cls) < last_off + last_size:
        raise RuntimeError(
            f"strategy_pending_order_layout: sizeof(IntentRowV1) {ctypes.sizeof(cls)} < "
            f"end of {last_name!r} ({last_off + last_size})")
    return cls


def pending_order_to_dict(rec, layout: list[tuple[str, str, int, int]]) -> dict:
    """One pf_pending_order_v1_t record -> JSON-ready dict, in field order.
    char[N] -> str (up to the NUL); NaN/inf doubles -> None (JSON has no
    NaN; the engine's "not set" sentinel); EVERY uint64_t field (the
    *_hash64 digests, incarnation / *_incarnation, signal_close_mc_fill_seq,
    ...) -> 16-hex-digit string, because a uint64 is not a JS-safe number
    and a consumer must not silently round one; everything else (uint8_t /
    int32_t / int64_t / uint32_t / double) -> int/float."""
    out = {}
    for name, ctype, _offset, _size in layout:
        v = getattr(rec, name)
        if ctype.startswith("char["):
            out[name] = bytes(v).decode("utf-8", "replace")
        elif ctype == "double":
            out[name] = float(v) if math.isfinite(v) else None
        elif ctype == "uint64_t":
            out[name] = format(int(v), "016x")
        else:
            out[name] = int(v)
    return out


def engine_version(lib: ctypes.CDLL) -> dict:
    """Read engine version+sha from the .so (whole-archive exports). The
    fields are hasattr-guarded so an older .so degrades to blanks."""
    eng = {"version_string": "", "major": None, "minor": None,
           "patch": None, "commit_sha": ""}
    if hasattr(lib, "pf_version_string"):
        lib.pf_version_string.restype = ctypes.c_char_p
        s = lib.pf_version_string()
        eng["version_string"] = s.decode("utf-8", "replace") if s else ""
    if hasattr(lib, "pf_version_get"):
        lib.pf_version_get.restype = PfVersionC
        v = lib.pf_version_get()
        eng["major"], eng["minor"], eng["patch"] = int(v.major), int(v.minor), int(v.patch)
        eng["commit_sha"] = v.commit_sha.decode("utf-8", "replace") if v.commit_sha else ""
    return eng


# --- Strategy harness --------------------------------------------------

def find_strategy_lib(strategy_dir: Path, so_name: str = "strategy.so") -> Path:
    """Resolve the compiled strategy library inside ``strategy_dir``.

    Prefers ``so_name`` when present, otherwise falls back to the
    platform-specific alternatives (.dylib / .so / .dll)."""
    so_path = strategy_dir / so_name
    if not so_path.exists():
        for alt in ("strategy.dylib", "strategy.so", "strategy.dll"):
            cand = strategy_dir / alt
            if cand.exists():
                return cand
    return so_path


def _load_account_currency_fx_series_json(path: Path):
    """Load a bar-grain effective-time FX series JSON.

    Accepted shapes (effective timestamps already resolved by the producer):
      {"timestamps_ms": [int, ...], "rates": [float, ...], ...}
      {"points": [{"t"|"timestamp_ms"|"timestamp": int, "rate"|"c2a1": float}, ...]}

    The points are handed on as they are: what a point means is the caller's.
    For TradingView's results build them as daily_rate_points does: one point
    for each daily bar of the pair, at the time that bar ends, and only for bars
    that began at or after the run's first bar.
    """
    raw_bytes = path.read_bytes()
    payload = json.loads(raw_bytes)
    points = []
    if isinstance(payload, dict) and isinstance(payload.get("timestamps_ms"), list)             and isinstance(payload.get("rates"), list):
        timestamps = payload["timestamps_ms"]
        rates = payload["rates"]
        if len(timestamps) != len(rates) or not timestamps:
            raise ValueError(
                f"account_currency_fx_series_json timestamps/rates mismatch: {path}")
        for ts, rate in zip(timestamps, rates):
            try:
                t_ms = int(ts)
                r = float(rate)
            except (TypeError, ValueError) as exc:
                raise ValueError(
                    f"invalid account-currency FX series point {ts!r}: {rate!r}"
                ) from exc
            if isinstance(rate, bool) or not math.isfinite(r) or r <= 0.0:
                raise ValueError(
                    f"invalid account-currency FX series rate {ts!r}: {rate!r}")
            points.append((t_ms, r))
    elif isinstance(payload, dict) and isinstance(payload.get("points"), list):
        if not payload["points"]:
            raise ValueError(
                f"account_currency_fx_series_json points must be non-empty: {path}")
        for item in payload["points"]:
            if not isinstance(item, dict):
                raise ValueError(
                    f"invalid account-currency FX series point {item!r}: {path}")
            raw_t = item.get("t", item.get("timestamp_ms", item.get("timestamp")))
            raw_r = item.get("rate", item.get("c2a1"))
            try:
                t_ms = int(raw_t)
                r = float(raw_r)
            except (TypeError, ValueError) as exc:
                raise ValueError(
                    f"invalid account-currency FX series point {item!r}"
                ) from exc
            if isinstance(raw_r, bool) or not math.isfinite(r) or r <= 0.0:
                raise ValueError(
                    f"invalid account-currency FX series rate {item!r}")
            points.append((t_ms, r))
    else:
        raise ValueError(
            "account_currency_fx_series_json must contain timestamps_ms+rates "
            f"or points[]: {path}")
    points.sort()
    if any(points[i][0] <= points[i - 1][0] for i in range(1, len(points))):
        raise ValueError(
            f"account_currency_fx_series_json timestamps must be strictly increasing: {path}")
    return (
        ([point[0] for point in points], [point[1] for point in points]),
        hashlib.sha256(raw_bytes).hexdigest(),
    )


def daily_rate_points(days, first_bar_ms):
    """Build the rate curve of a Pine run from the daily bars of the currency pair.

    TradingView: "The rate on a bar is the closing price of the pair's last
    daily bar that had ended when the bar opened. A daily bar of the pair that
    began before the run's first bar isn't there. Until the first whole one has
    ended, the rate counts as 1 and strategy.convert_to_account() gives na."

    ``days`` holds ``(begin_ms, end_ms, close)`` for each daily bar, oldest
    first. Returns the times and the rates that
    strategy_set_account_currency_fx_series takes. If no bar is left, the curve
    is one point later than any run: a conversion is na before the first point
    of a curve, but gives its amount back when there is no curve.
    """
    points = [(end, close) for begin, end, close in days if begin >= first_bar_ms]
    points = points or [(_JS_MAX_SAFE_INTEGER, 1.0)]
    return [end for end, _ in points], [close for _, close in points]


def _first_bar_ms(opens, metadata):
    """The open of the run's first bar: the first of ``opens`` or, with a
    declared series_origin_ms, the first at or after it. inf if there is none."""
    origin = 0.0
    with suppress(TypeError, ValueError):
        origin = float((metadata or {}).get(SERIES_ORIGIN_KEY, 0))
    if not 0 < origin < math.inf:  # the engine ignores such an origin
        origin = -math.inf
    return next((opened for opened in opens if opened >= origin), math.inf)


def _daily_bar_hours(payload: dict, path: Path):
    """The pair's zone, and the minutes of its day at which a daily bar begins and ends."""
    from zoneinfo import ZoneInfo
    try:
        clock = re.fullmatch(r"([0-9]{2})([0-5][0-9])-([0-9]{2})([0-5][0-9])",
                             payload["trading_hours"])
        begin, end = (int(clock[i]) * 60 + int(clock[i + 1]) for i in (1, 3))
        zone = ZoneInfo(payload["timezone"])
        if begin >= 1440 or end > 1440:
            raise ValueError(payload["trading_hours"])
    except (KeyError, OSError, TypeError, ValueError) as exc:
        raise ValueError(
            'account_currency_fx_daily_close_json needs "timezone": "America/New_York" and '
            f'"trading_hours": "1700-1700", or the like, beside "closes": {path}') from exc
    return zone, begin, end or 1440


def _load_account_currency_fx_daily_closes(path: Path, begins: "list | None" = None):
    """Load the pair's daily closes, each at the time its bar ends.

    In ``{"YYYY-MM-DD": close}`` every day runs from midnight to midnight UTC,
    as it does for a pair that trades around the clock. A pair whose day ends at
    17:00 New York should name its hours: ``{"timezone": "America/New_York",
    "trading_hours": "1700-1700", "closes": {"YYYY-MM-DD": close}}``. The date is
    then the day on which the bar ends there: Monday's begins on Sunday at 17:00.

    ``begins`` receives the time each bar begins. Strategy.run needs it to leave
    out the bars that began before the run (daily_rate_points).
    """
    raw_bytes = path.read_bytes()

    def reject_duplicate_keys(pairs):
        obj = {}
        for key, value in pairs:
            if key in obj:
                raise ValueError(
                    f"duplicate account-currency FX date {key!r}: {path}")
            obj[key] = value
        return obj

    payload = json.loads(raw_bytes, object_pairs_hook=reject_duplicate_keys)
    zone, begin, end = timezone.utc, 0, 1440
    if isinstance(payload, dict) and "closes" in payload:
        zone, begin, end = _daily_bar_hours(payload, path)
        payload = payload["closes"]
    if not isinstance(payload, dict) or not payload:
        raise ValueError(
            f"account_currency_fx_daily_close_json must contain a non-empty object: {path}")
    points = []
    for day, raw_rate in payload.items():
        try:
            date = datetime.strptime(str(day), "%Y-%m-%d").replace(
                tzinfo=zone)
            rate = float(raw_rate)
        except (TypeError, ValueError) as exc:
            raise ValueError(f"invalid account-currency FX point {day!r}: {raw_rate!r}") from exc
        if isinstance(raw_rate, bool) or not math.isfinite(rate) or rate <= 0.0:
            raise ValueError(f"invalid account-currency FX rate {day!r}: {raw_rate!r}")
        effective_ms = int((date + timedelta(minutes=end)).timestamp() * 1000)
        began = date + timedelta(days=0 if begin < end else -1, minutes=begin)
        points.append((effective_ms, rate, int(began.timestamp() * 1000)))
    points.sort()
    if any(points[i][0] <= points[i - 1][0] for i in range(1, len(points))):
        raise ValueError(f"duplicate account-currency FX dates: {path}")
    if begins is not None:
        begins.extend(point[2] for point in points)
    return (
        ([point[0] for point in points], [point[1] for point in points]),
        hashlib.sha256(raw_bytes).hexdigest(),
    )


# The lane template's quantity step, as the case runner hands it to every
# case of a lane that declares one (inputs_run_kwargs: syminfo.mincontract).
LANE_QTY_STEP_ENV = "PINEFORGE_VERIFY_QTY_STEP"
# TradingView's session calendar for the lane's symbol, named by the case
# runner (with its sha256) for a lane whose TradingView calendar is not its
# feed's (inputs_run_kwargs, _session_calendar_metadata).
SESSION_CALENDAR_ENV = "PINEFORGE_RUN_SESSION_CALENDAR"
SESSION_CALENDAR_SHA256_ENV = "PINEFORGE_RUN_SESSION_CALENDAR_SHA256"
SESSION_CALENDARS_ENV = "PINEFORGE_RUN_SESSION_CALENDARS"
SESSION_CALENDAR_SCHEMA = "pineforge-symbol-calendar/v1"


def load_session_calendar(path: Path) -> tuple[str, list[tuple[int, int]]]:
    """A ``pineforge-symbol-calendar/v1`` document's symbol and session days
    (scripts/symbol_calendar.py writes them), checked: the schema and a
    nonempty list of ascending days, each opening before it closes and
    closing no later than the next one opens."""
    return _validate_session_calendar(json.loads(Path(path).read_text(encoding="utf-8")), path)


def _validate_session_calendar(doc, path: Path) -> tuple[str, list[tuple[int, int]]]:
    if not isinstance(doc, dict) or doc.get("schema") != SESSION_CALENDAR_SCHEMA:
        raise ValueError(f"{path}: not a {SESSION_CALENDAR_SCHEMA} document")
    sessions = [(int(o), int(c)) for o, c in doc.get("sessions") or []]
    if not sessions:
        raise ValueError(f"{path}: the calendar holds no session day")
    for index, (o, c) in enumerate(sessions):
        if not o < c or (index + 1 < len(sessions) and c > sessions[index + 1][0]):
            raise ValueError(f"{path}: session day {index} is out of order")
    return str(doc.get("symbol") or ""), sessions


def _pinned_calendar(env, symbol: str | None):
    """Match a listing exactly in the run's {symbol: {path, sha256}} map."""
    raw = str(env.get(SESSION_CALENDARS_ENV) or "").strip()
    if not raw or not symbol:
        return None
    pins = json.loads(raw)
    if not isinstance(pins, dict):
        raise ValueError(f"{SESSION_CALENDARS_ENV} must be a symbol map")
    if symbol not in pins:
        return None
    pin = pins[symbol]
    label = f"{SESSION_CALENDARS_ENV}[{symbol}]"
    if not isinstance(pin, dict) or not pin.get("path") or not pin.get("sha256"):
        raise ValueError(f"{label} requires path and sha256")
    path = Path(pin["path"]).resolve()
    data = path.read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    if digest != str(pin["sha256"]).strip().lower():
        raise ValueError(f"{label} sha256 {digest} != {pin['sha256']}")
    name, sessions = _validate_session_calendar(json.loads(data.decode("utf-8")), path)
    if name != symbol:
        raise ValueError(f"{label} is {name}'s calendar, expected {symbol}")
    return sessions, digest


def _calendar_symbols_match(run: str, calendar: str) -> bool:
    if ":" in run and ":" in calendar:
        return run == calendar
    return run.rsplit(":", 1)[-1] == calendar.rsplit(":", 1)[-1]


def _session_calendar_metadata(env, tickerid: str | None, chart_symbol: str | None = None) -> dict:
    """The syminfo metadata that carries TradingView's session calendar for
    the chart's symbol to the Pine host (PineStrategyHost::set_symbol_calendar,
    "symbol_calendar_*" keys), when ``SESSION_CALENDAR_ENV`` names one: the
    number of days, then each day's open and close in epoch ms. Empty without
    it. The file is held to ``SESSION_CALENDAR_SHA256_ENV`` when that is set,
    and a calendar of another symbol than the run's is refused.

    TradingView reads the bar after the current one from that calendar --
    time("", "", -1), session.islastbar, session.islastbar_regular -- and
    OANDA:XAUUSD's holds sessions its feed has no bar in (the 17:00-18:00 ET
    hour, Good Friday, the rest of an early-close day); a lane whose
    calendar is its feed's (NASDAQ:US_EQ_A, NYSE:US_EQ_B, NSE:NIFTY: every session
    day the same) is given none and keeps reading the feed."""
    value = str(env.get(SESSION_CALENDAR_ENV) or "").strip()
    run_symbol = tickerid or chart_symbol
    pinned = _pinned_calendar(env, run_symbol)
    if pinned is not None:
        if value:
            raise ValueError(f"{SESSION_CALENDARS_ENV} duplicates {SESSION_CALENDAR_ENV}")
        sessions, _ = pinned
    elif not value:
        return {}
    else:
        path = Path(value).resolve()
        if not path.is_file():
            raise FileNotFoundError(f"{SESSION_CALENDAR_ENV} names no file: {path}")
        expected = str(env.get(SESSION_CALENDAR_SHA256_ENV) or "").strip().lower()
        if expected and _sha256_file(path) != expected:
            raise ValueError(
                f"{SESSION_CALENDAR_ENV} sha256 {_sha256_file(path)} != "
                f"{SESSION_CALENDAR_SHA256_ENV} {expected}")
        symbol, sessions = load_session_calendar(path)
        if run_symbol and symbol and not _calendar_symbols_match(str(run_symbol), symbol):
            raise ValueError(f"{SESSION_CALENDAR_ENV} is {symbol}'s calendar, the run is {run_symbol}")
    metadata = {"symbol_calendar_days": float(len(sessions))}
    for index, (open_ms, close_ms) in enumerate(sessions):
        metadata[f"symbol_calendar_open:{index}"] = float(open_ms)
        metadata[f"symbol_calendar_close:{index}"] = float(close_ms)
    return metadata


def _strategy_override_text(value) -> str:
    """Spell boolean strategy overrides as the generated setter expects."""
    if isinstance(value, bool):
        return "true" if value else "false"
    return str(value)


class LotGridError(ValueError):
    """Invalid declared lot, with the same failure contract as the image."""

    run_failure_code = "lot_grid_rejected"
    run_failure_args = "{}"


def inputs_run_kwargs(params, strategy_dir: Path, default_ohlcv: Path,
                      default_chart_tz: str = "", env=None, *,
                      chart_symbol: str | None = None) -> tuple[Path, dict]:
    """Resolve per-probe ``inputs.json`` metadata into the OHLCV path and the
    keyword arguments for :meth:`Strategy.run`.

    This is the single source of truth for how harnesses honour
    ``ohlcv_csv`` / ``input_tf`` / ``script_tf`` / ``ohlcv_start_ms`` /
    ``aux_security_ohlcv_csv`` / ``aux_security_input_tf`` /
    ``chart_timezone`` / ``runtime_overrides`` — ``main()`` below and
    ``scripts/crossvalidate_metrics.py`` both consume it, so a probe that
    runs under one harness runs identically under the other. ``params``
    itself must still be passed to ``Strategy.run(params=...)`` so Pine
    ``input()`` values reach ``strategy_set_input``. ``runtime_overrides``
    accepts ``qty_step`` and ``mincontract`` flat or under ``syminfo_metadata``:
    each a positive finite JSON number or null (not declared), anything else
    raises ``ValueError``; given both ways, the flat step and the nested
    minimum are used. ``env`` (default ``os.environ``) supplies the one lane
    fact the case runner hands every run, the lane template's quantity step
    (``LANE_QTY_STEP_ENV``): a positive finite decimal, optionally with an
    exponent, used for ``syminfo.mincontract`` when none is declared.
    """
    if not isinstance(params, dict):
        params = {}
    # Per-probe inputs.json::ohlcv_csv override wins over the caller default.
    if "ohlcv_csv" in params:
        _csv_val = str(params["ohlcv_csv"])
        ohlcv_path = (Path(_csv_val) if _csv_val.startswith("/")
                      else (strategy_dir / _csv_val)).resolve()
    else:
        ohlcv_path = Path(default_ohlcv).resolve()
    aux_csv_present = "aux_security_ohlcv_csv" in params
    aux_tf_present = "aux_security_input_tf" in params
    aux_security_ohlcv_csv = None
    aux_security_input_tf = None
    aux_security_source_file_sha256 = None
    if aux_csv_present or aux_tf_present:
        aux_csv_value = str(params.get("aux_security_ohlcv_csv") or "")
        aux_tf_value = str(params.get("aux_security_input_tf") or "")
        if not aux_csv_value or not aux_tf_value:
            raise ValueError(
                "aux_security_ohlcv_csv and aux_security_input_tf must be set together")
        aux_security_ohlcv_csv = (
            Path(aux_csv_value) if aux_csv_value.startswith("/")
            else strategy_dir / aux_csv_value
        ).resolve()
        if not aux_security_ohlcv_csv.is_file():
            raise FileNotFoundError(
                "auxiliary request.security OHLCV export not found: "
                f"{aux_security_ohlcv_csv}")
        aux_security_input_tf = aux_tf_value
        aux_security_source_file_sha256 = _sha256_file(
            aux_security_ohlcv_csv)
        if aux_security_source_file_sha256 is None:
            raise OSError(
                "cannot hash auxiliary request.security OHLCV export: "
                f"{aux_security_ohlcv_csv}")
    # ``aux_security_finer_ohlcv_csv`` / ``aux_security_finer_input_tf``: the
    # second auxiliary feed (strategy_set_aux_security_finer_feed), for the
    # request.security calls whose timeframe is finer than the first feed's
    # (a "5S" call beside a "1" feed). The same pair, resolved and hashed the
    # same way, and read only beside the first feed's pair. The engine judges
    # the two timeframes against each other (strictly finer, a divisor).
    finer_csv_present = "aux_security_finer_ohlcv_csv" in params
    finer_tf_present = "aux_security_finer_input_tf" in params
    aux_security_finer_ohlcv_csv = None
    aux_security_finer_input_tf = None
    aux_security_finer_source_file_sha256 = None
    if finer_csv_present or finer_tf_present:
        finer_csv_value = str(params.get("aux_security_finer_ohlcv_csv") or "")
        finer_tf_value = str(params.get("aux_security_finer_input_tf") or "")
        if not finer_csv_value or not finer_tf_value:
            raise ValueError(
                "aux_security_finer_ohlcv_csv and aux_security_finer_input_tf "
                "must be set together")
        if aux_security_ohlcv_csv is None:
            raise ValueError(
                "aux_security_finer_ohlcv_csv needs aux_security_ohlcv_csv: "
                "the second auxiliary feed is read only beside the first")
        aux_security_finer_ohlcv_csv = (
            Path(finer_csv_value) if finer_csv_value.startswith("/")
            else strategy_dir / finer_csv_value
        ).resolve()
        if not aux_security_finer_ohlcv_csv.is_file():
            raise FileNotFoundError(
                "second auxiliary request.security OHLCV export not found: "
                f"{aux_security_finer_ohlcv_csv}")
        aux_security_finer_input_tf = finer_tf_value
        aux_security_finer_source_file_sha256 = _sha256_file(
            aux_security_finer_ohlcv_csv)
        if aux_security_finer_source_file_sha256 is None:
            raise OSError(
                "cannot hash second auxiliary request.security OHLCV export: "
                f"{aux_security_finer_ohlcv_csv}")
    # ``native_security_feeds``: {"D": "<csv>", ...} -- the exchange's own
    # bars of one higher timeframe each, served to the request.security
    # evaluators that request exactly that timeframe (TradingView's daily bar
    # on an intraday CME / NASDAQ / NSE chart is the settlement or official
    # close, which no aggregate of the chart feed reproduces). Paths resolve
    # like ``aux_security_ohlcv_csv``; each file is hashed here so the run can
    # refuse a file that changed between metadata resolution and execution.
    native_security_feeds = None
    if "native_security_feeds" in params:
        raw_feeds = params.get("native_security_feeds")
        if raw_feeds in (None, "", {}):
            raw_feeds = {}
        if not isinstance(raw_feeds, dict):
            raise ValueError(
                "native_security_feeds must map a timeframe to an OHLCV export path")
        native_security_feeds = {}
        for raw_tf, raw_path in raw_feeds.items():
            tf = str(raw_tf or "").strip()
            path_value = str(raw_path or "")
            if not tf or not path_value:
                raise ValueError(
                    "native_security_feeds entries need a timeframe and a path")
            feed_path = (
                Path(path_value) if path_value.startswith("/")
                else strategy_dir / path_value
            ).resolve()
            if not feed_path.is_file():
                raise FileNotFoundError(
                    f"native request.security OHLCV export not found for {tf}: "
                    f"{feed_path}")
            feed_sha = _sha256_file(feed_path)
            if feed_sha is None:
                raise OSError(
                    f"cannot hash native request.security OHLCV export: {feed_path}")
            native_security_feeds[tf] = {
                "path": feed_path,
                "source_file_sha256": feed_sha,
            }
    # Per-probe chart tz override wins over the caller default. Empty
    # string is honoured (engine UTC fast path).
    if "chart_timezone" in params:
        chart_tz = str(params.get("chart_timezone") or "")
    else:
        chart_tz = default_chart_tz or ""
    ohlcv_start_ms: int | None = None
    if "ohlcv_start_ms" in params:
        try:
            ohlcv_start_ms = int(params["ohlcv_start_ms"])
        except (TypeError, ValueError):
            ohlcv_start_ms = None
    runtime_overrides = params.get("runtime_overrides") or {}
    if not isinstance(runtime_overrides, dict):
        runtime_overrides = {}
    strategy_overrides = params.get("strategy_overrides") or {}
    if not isinstance(strategy_overrides, dict):
        strategy_overrides = {}
    try:
        magnifier_samples = int(runtime_overrides.get("magnifier_samples", 4) or 4)
    except (TypeError, ValueError):
        magnifier_samples = 4
    syminfo_metadata = runtime_overrides.get("syminfo_metadata")
    if not isinstance(syminfo_metadata, dict):
        syminfo_metadata = None

    def _num(v):
        try:
            return float(v)
        except (TypeError, ValueError):
            return None

    def _lot(value, name):
        # A lot key (#716): a positive finite JSON number, or null (not declared).
        if value is None:
            return None
        try:
            valid = type(value) in (int, float) and value > 0 and math.isfinite(value)
        except OverflowError:  # A JSON integer outside the engine's double range.
            valid = False
        if not valid:
            raise LotGridError(f"runtime_overrides.{name} must be a positive finite number")
        return float(value)

    nested = syminfo_metadata or {}
    flat_minimum = _lot(runtime_overrides.get("mincontract"), "mincontract")
    nested_minimum = _lot(nested.get("mincontract"), "syminfo_metadata.mincontract")
    flat_step = _lot(runtime_overrides.get("qty_step"), "qty_step")
    nested_step = _lot(nested.get("qty_step"), "syminfo_metadata.qty_step")
    # syminfo.mincontract is a fact of the market. The case gives it, or the
    # case runner hands the market's number to each of its cases in
    # PINEFORGE_VERIFY_QTY_STEP; a corpus names it in its market file
    # (_take_corpus_minimum). Without any of them nothing is declared: a case's
    # own qty_step is no minimum, although TradingView's smallest contract was
    # the quantity step on every symbol read so far
    # (tests/fixtures/syminfo_mincontract). Generated code reads the number
    # through get_syminfo_metadata("mincontract").
    lane_text = (os.environ if env is None else env).get(LANE_QTY_STEP_ENV)
    # A lane hint is plain ASCII decimal text, not Python's float syntax.
    lane_step = None
    if isinstance(lane_text, str) and re.fullmatch(
        r"\+?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?", lane_text
    ):
        lane_step = float(lane_text)
    # Precedence: flat step, then nested; nested minimum, then flat, then lane.
    qty_step = nested_step if flat_step is None else flat_step
    minimum = flat_minimum if nested_minimum is None else nested_minimum
    if minimum is None and lane_step is not None and math.isfinite(lane_step) and lane_step > 0.0:
        minimum = lane_step
    for key, value in (("qty_step", qty_step), ("mincontract", minimum)):
        if value is not None:
            syminfo_metadata = dict(syminfo_metadata or {})
            syminfo_metadata[key] = value
    calendar = _session_calendar_metadata(os.environ if env is None else env,
                                          runtime_overrides.get("tickerid"), chart_symbol)
    if calendar:
        syminfo_metadata = dict(syminfo_metadata or {})
        syminfo_metadata.update(calendar)

    fx_series = None
    fx_day_begins = None
    fx_source_sha256 = None
    fx_series_json = runtime_overrides.get(
        "account_currency_fx_series_json")
    fx_daily_json = runtime_overrides.get(
        "account_currency_fx_daily_close_json")
    if fx_series_json and fx_daily_json:
        raise ValueError(
            "runtime_overrides may set only one of "
            "account_currency_fx_series_json or "
            "account_currency_fx_daily_close_json")
    if fx_series_json:
        fx_path = Path(str(fx_series_json))
        if not fx_path.is_absolute():
            fx_path = (strategy_dir / fx_path).resolve()
        fx_series, fx_source_sha256 = \
            _load_account_currency_fx_series_json(fx_path)
    elif fx_daily_json:
        fx_path = Path(str(fx_daily_json))
        if not fx_path.is_absolute():
            fx_path = (strategy_dir / fx_path).resolve()
        fx_day_begins = []
        fx_series, fx_source_sha256 = \
            _load_account_currency_fx_daily_closes(fx_path, fx_day_begins)

    kwargs = dict(
        strategy_overrides=strategy_overrides or None,
        chart_timezone=chart_tz,
        syminfo_timezone=str(runtime_overrides.get("timezone") or "") or None,
        syminfo_session=str(runtime_overrides.get("session") or "") or None,
        syminfo_type=str(runtime_overrides.get("type") or "") or None,
        syminfo_strings={
            k: str(runtime_overrides.get(k))
            for k in ("ticker", "tickerid", "currency", "basecurrency",
                      "description", "volumetype", "session_legs",
                      "regular_hours", "extended_hours")
            if runtime_overrides.get(k)
        } or None,
        syminfo_metadata=syminfo_metadata,
        syminfo_mintick=_num(runtime_overrides.get("mintick")),
        syminfo_pointvalue=_num(runtime_overrides.get("pointvalue")),
        account_currency_fx_series=fx_series,
        account_currency_fx_source_sha256=fx_source_sha256,
        input_tf=str(params.get("input_tf") or "") or None,
        script_tf=str(params.get("script_tf") or "") or None,
        ohlcv_start_ms=ohlcv_start_ms,
        bar_magnifier=None if (mag := runtime_overrides.get("bar_magnifier")) is None else bool(mag),
        magnifier_samples=magnifier_samples,
        magnifier_distribution=str(runtime_overrides.get(
            "magnifier_distribution", "ENDPOINTS") or "ENDPOINTS"),
        magnifier_volume_weighted=bool(
            runtime_overrides.get("magnifier_volume_weighted", False)),
    )
    if fx_day_begins is not None:
        kwargs["account_currency_fx_day_begins"] = fx_day_begins
    if aux_security_ohlcv_csv is not None:
        kwargs["aux_security_ohlcv_csv"] = aux_security_ohlcv_csv
        kwargs["aux_security_input_tf"] = aux_security_input_tf
        kwargs["aux_security_source_file_sha256"] = \
            aux_security_source_file_sha256
    if aux_security_finer_ohlcv_csv is not None:
        kwargs["aux_security_finer_ohlcv_csv"] = aux_security_finer_ohlcv_csv
        kwargs["aux_security_finer_input_tf"] = aux_security_finer_input_tf
        kwargs["aux_security_finer_source_file_sha256"] = \
            aux_security_finer_source_file_sha256
    if native_security_feeds:
        kwargs["native_security_feeds"] = native_security_feeds
    return ohlcv_path, kwargs


def _reads_derived_feed(params, strategy_dir: Path, ohlcv: Path,
                        emit_window_ohlcv: Path | None) -> bool:
    """Whether a run reads a feed under corpus/data/derived/, the files
    ensure_derived() materializes from the corpus 1m feed: its chart feed
    (inputs.json ``ohlcv_csv``, else ``ohlcv``), an auxiliary or native
    request.security feed, or ``emit_window_ohlcv`` -- each path resolved
    as inputs_run_kwargs resolves it."""
    if not isinstance(params, dict):
        params = {}

    def at(value) -> Path:
        text = str(value)
        return Path(text) if text.startswith("/") else strategy_dir / text

    feeds = [at(params["ohlcv_csv"]) if "ohlcv_csv" in params else ohlcv]
    if params.get("aux_security_ohlcv_csv"):
        feeds.append(at(params["aux_security_ohlcv_csv"]))
    if params.get("aux_security_finer_ohlcv_csv"):
        feeds.append(at(params["aux_security_finer_ohlcv_csv"]))
    native_feeds = params.get("native_security_feeds")
    if isinstance(native_feeds, dict):
        feeds += [at(path) for path in native_feeds.values() if path]
    if emit_window_ohlcv is not None:
        feeds.append(emit_window_ohlcv)
    derived = DERIVED_DIR.resolve()
    return any(derived in feed.resolve().parents for feed in feeds)



# --- pinned request data of other symbols (lane XSYM-D) ---------------------
#
# A case that pins external data for a probe sets the RUNNER environment
# PINEFORGE_REQUESTS_ROOT=<dir>, holding <dir>/<slug>/requests.json
# (pineforge-probe-requests/v1) and <dir>/<slug>/files/<sha256> -- workflow
# docs/xsym-requests.md, "The environment contract". The frozen verifier
# (the external verifier that defines this contract) names each probe's
# build directory ``bd = BUILD / slug`` (:1695) and hands ``str(bd)`` to this
# script (:1593-1596, :1614-1617) through ``_run_timed`` (:190-193), whose
# subprocess.run passes no env=, so the variable reaches this process and the
# probe is the basename of the strategy directory. Only that probe's own
# manifest and files are read: never another slug's directory, and never the
# case-wide PINEFORGE_PINE_LIBRARIES (a library the manifest pins is verified
# by its sha here and read by the transpiler, not by this harness). With the
# variable unset, or no manifest for the probe, nothing here runs.
REQUESTS_ROOT_ENV = "PINEFORGE_REQUESTS_ROOT"
REQUESTS_SCHEMA = "pineforge-probe-requests/v1"
_REQUESTS_FEED_BASE_COLUMNS = (
    "timestamp", "time_close", "open", "high", "low", "close", "volume")
_REQUESTS_RECORDED_COLUMNS = ("chart_open_ms", "value")
_REQUESTS_RECORDED_FUNCTIONS = ("earnings", "dividends", "splits", "financial")
_REQUESTS_RECORDED_FIELDS = {
    "earnings": ("actual", "estimate", "standardized"),
    "dividends": ("gross", "net"),
    "splits": ("denominator", "numerator"),
}
_REQUESTS_FINANCIAL_PERIODS = ("FQ", "FY", "FH", "TTM")
_REQUESTS_SHA256 = re.compile(r"^[0-9a-f]{64}$")
_REQUESTS_SAFE_NAME = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$")
_REQUESTS_EXTRA_COLUMN = re.compile(r"^[a-z][a-z0-9_]{0,63}$")
_REQUESTS_IMPORT_PATH = re.compile(r"^[A-Za-z0-9_]+/[A-Za-z0-9_]+/[1-9][0-9]{0,3}$")
_REQUESTS_LIBRARY_ID = re.compile(r"^PUB;[0-9a-f]{32}$")
_REQUESTS_LIBRARY_VERSION = re.compile(r"^[1-9][0-9]{0,3}\.[0-9]{1,3}$")
_REQUESTS_FINANCIAL_ID = re.compile(r"^[A-Z][A-Z0-9_]{0,95}$")
_REQUESTS_TIMEFRAME = re.compile(r"^(?:[1-9][0-9]{0,4}|[1-9][0-9]{0,3}[DWMS])$")
_REQUESTS_MAX_SYMBOL = 256
_REQUESTS_MAX_ENTRIES = 256
# The four setters the manifest's data is installed through (pineforge.h).
_REQUESTS_EXPORTS = (
    "strategy_set_symbol_feed", "strategy_set_symbol_feed_column",
    "strategy_set_symbol_facts", "strategy_set_recorded_series")


class RequestsManifestError(ValueError):
    """A probe's requests manifest, or a file it names, this build refuses."""


def _requests_refuse(label: str, message: str):
    raise RequestsManifestError(f"{label}: {message}")


def _requests_object(value, what: str, label: str) -> dict:
    if not isinstance(value, dict):
        _requests_refuse(label, f"{what} must be an object")
    return value


def _requests_exact_keys(value: dict, keys: tuple, what: str, label: str) -> None:
    if sorted(value) != sorted(keys):
        _requests_refuse(
            label, f"{what} must carry exactly {{{', '.join(keys)}}}, got "
                   f"{{{', '.join(value)}}}")


def _requests_sha(value, what: str, label: str) -> str:
    if not isinstance(value, str) or not _REQUESTS_SHA256.match(value):
        _requests_refuse(label, f"{what} must be a lowercase 64-hex sha256")
    return value


def _requests_text(value, what: str, label: str, *, limit: int = 512,
                   nullable: bool = False):
    if value is None and nullable:
        return None
    if not isinstance(value, str) or len(value) > limit or "\x00" in value:
        _requests_refuse(label, f"{what} must be a string of at most {limit} characters")
    return value


def _requests_symbol(value, what: str, label: str) -> str:
    if (not isinstance(value, str) or not value or len(value) > _REQUESTS_MAX_SYMBOL
            or any(ord(c) < 0x20 for c in value)):
        _requests_refuse(label, f"{what} {value!r} must be a non-empty symbol string")
    return value


def _requests_array(value, what: str, label: str) -> list:
    if not isinstance(value, list) or len(value) > _REQUESTS_MAX_ENTRIES:
        _requests_refuse(label, f"{what} must be an array of at most "
                                f"{_REQUESTS_MAX_ENTRIES} entries")
    return value


def _requests_int(value) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _requests_recorded_key(key, label: str, where: str) -> dict:
    """The parts of a recorded key, or a refusal: the key grammar of
    workflow campaign/src/probe-requests.mjs formatRecordedKey, round-trip
    canonical (``<fn>|<symbol>|<field-or-id>|<period-or->|gaps_*|lookahead_*``)."""
    if not isinstance(key, str):
        _requests_refuse(label, f"{where} key must be a string")
    parts = key.split("|")
    if len(parts) != 6:
        _requests_refuse(label, f"{where} key {key!r} must have six '|'-separated parts")
    fn, symbol, field, period, gaps_part, lookahead_part = parts
    gaps = re.match(r"^gaps_(on|off)$", gaps_part)
    lookahead = re.match(r"^lookahead_(on|off)$", lookahead_part)
    if not gaps or not lookahead:
        _requests_refuse(label, f"{where} key {key!r} must end gaps_<on|off>|lookahead_<on|off>")
    if fn not in _REQUESTS_RECORDED_FUNCTIONS:
        _requests_refuse(label, f"{where} key {key!r} names no recorded function")
    _requests_symbol(symbol, f"{where} key symbol", label)
    if fn == "financial":
        if not _REQUESTS_FINANCIAL_ID.match(field):
            _requests_refuse(label, f"{where} key {key!r} names no financial id")
        if period not in _REQUESTS_FINANCIAL_PERIODS:
            _requests_refuse(label, f"{where} key {key!r} names no financial period")
        if lookahead.group(1) != "off":
            _requests_refuse(label, f"{where} key {key!r}: request.financial takes no lookahead")
    else:
        if field not in _REQUESTS_RECORDED_FIELDS[fn]:
            _requests_refuse(label, f"{where} key {key!r} names no {fn} field")
        if period != "-":
            _requests_refuse(label, f"{where} key {key!r}: {fn} takes no period")
    return {"fn": fn, "symbol": symbol, "field": field,
            "period": None if period == "-" else period,
            "gaps": gaps.group(1), "lookahead": lookahead.group(1)}


def validate_probe_requests(document, label: str = "requests manifest") -> list[dict]:
    """Hold a parsed manifest to pineforge-probe-requests/v1 (the refusals of
    the workflow's validateProbeRequests) and return the files it names:
    ``[{"sha256", "role": "feed"|"recorded"|"library", "ref"}]``."""
    doc = _requests_object(document, "requests manifest", label)
    if doc.get("schemaVersion") != REQUESTS_SCHEMA:
        _requests_refuse(label, f"unsupported schema {doc.get('schemaVersion')!r} "
                                f"(this build reads {REQUESTS_SCHEMA})")
    _requests_exact_keys(doc, ("schemaVersion", "probe", "window", "symbols", "feeds",
                               "recorded", "libraries"), "requests manifest", label)
    probe = _requests_object(doc["probe"], "probe", label)
    _requests_exact_keys(probe, ("probeId", "slug", "symbol", "timeframe", "strategySha256"),
                         "probe", label)
    _requests_text(probe["probeId"], "probe.probeId", label)
    if not isinstance(probe["slug"], str) or not _REQUESTS_SAFE_NAME.match(probe["slug"]):
        _requests_refuse(label, "probe.slug is not a safe input name")
    _requests_symbol(probe["symbol"], "probe.symbol", label)
    if not isinstance(probe["timeframe"], str) or not _REQUESTS_TIMEFRAME.match(probe["timeframe"]):
        _requests_refuse(label, f"probe.timeframe {probe['timeframe']!r} is not canonical")
    _requests_sha(probe["strategySha256"], "probe.strategySha256", label)
    window = _requests_object(doc["window"], "window", label)
    _requests_exact_keys(window, ("fromMs", "toMs"), "window", label)
    if (not _requests_int(window["fromMs"]) or not _requests_int(window["toMs"])
            or window["fromMs"] < 0 or window["toMs"] <= window["fromMs"]):
        _requests_refuse(label, "window must be {fromMs, toMs} epoch milliseconds with "
                                "fromMs < toMs")
    symbols = _requests_object(doc["symbols"], "symbols", label)
    if len(symbols) > _REQUESTS_MAX_ENTRIES:
        _requests_refuse(label, f"symbols must name at most {_REQUESTS_MAX_ENTRIES} strings")
    for requested, entry in symbols.items():
        _requests_symbol(requested, "symbols key", label)
        where = f"symbols[{requested!r}]"
        _requests_object(entry, where, label)
        _requests_exact_keys(entry, ("canonical", "valid", "facts", "factsSha256"), where, label)
        if not isinstance(entry["valid"], bool):
            _requests_refuse(label, f"{where}.valid must be a boolean")
        _requests_sha(entry["factsSha256"], f"{where}.factsSha256", label)
        if entry["valid"]:
            _requests_symbol(entry["canonical"], f"{where}.canonical", label)
            facts = _requests_object(entry["facts"], f"{where}.facts", label)
            fact_keys = ("type", "timezone", "session", "currency", "mintick")
            for field in ("tradingHours", "regularHours", "extendedHours", "pointvalue"):
                if field in facts:
                    fact_keys += (field,)
            _requests_exact_keys(facts, fact_keys, f"{where}.facts", label)
            for field in ("type", "timezone", "session", "currency"):
                _requests_text(facts[field], f"{where}.facts.{field}", label, limit=128)
            if "tradingHours" in facts:
                _requests_text(facts["tradingHours"], f"{where}.facts.tradingHours", label, limit=128)
            for field in ("regularHours", "extendedHours"):
                if field in facts:  # may name many early closes
                    _requests_text(facts[field], f"{where}.facts.{field}", label, limit=65536)
            for field in ("mintick", "pointvalue"):
                if field not in facts:
                    continue
                value = facts[field]
                if (isinstance(value, bool) or not isinstance(value, (int, float))
                        or not _requests_finite(value) or value <= 0):
                    _requests_refuse(label, f"{where}.facts.{field} must be a positive finite number")
        elif entry["canonical"] is not None or entry["facts"] is not None:
            _requests_refuse(label, f"{where} is invalid, so its canonical and facts must be null")

    def valid_symbol(value, where):
        _requests_symbol(value, where, label)
        if not isinstance(symbols.get(value), dict) or symbols[value].get("valid") is not True:
            _requests_refuse(label, f"{where} {value!r} is not a valid entry of symbols")

    files: list[dict] = []
    feed_keys = set()
    for index, raw in enumerate(_requests_array(doc["feeds"], "feeds", label)):
        where = f"feeds[{index}]"
        feed = _requests_object(raw, where, label)
        _requests_exact_keys(feed, ("symbol", "timeframe", "sha256", "bytes", "columns",
                                    "provenanceSha256"), where, label)
        valid_symbol(feed["symbol"], f"{where}.symbol")
        if not isinstance(feed["timeframe"], str) or not _REQUESTS_TIMEFRAME.match(feed["timeframe"]):
            _requests_refuse(label, f"{where}.timeframe {feed['timeframe']!r} is not canonical")
        _requests_sha(feed["sha256"], f"{where}.sha256", label)
        _requests_sha(feed["provenanceSha256"], f"{where}.provenanceSha256", label)
        if not _requests_int(feed["bytes"]) or feed["bytes"] < 1:
            _requests_refuse(label, f"{where}.bytes must be a positive integer")
        columns = feed["columns"]
        if (not isinstance(columns, list) or not 7 <= len(columns) <= 32
                or tuple(columns[:7]) != _REQUESTS_FEED_BASE_COLUMNS):
            _requests_refuse(label, f"{where}.columns must start "
                                    f"{','.join(_REQUESTS_FEED_BASE_COLUMNS)}")
        extras = columns[7:]
        if (any(not isinstance(n, str) or not _REQUESTS_EXTRA_COLUMN.match(n)
                or n in _REQUESTS_FEED_BASE_COLUMNS for n in extras)
                or len(set(extras)) != len(extras)):
            _requests_refuse(label, f"{where}.columns extras must be distinct lowercase names")
        key = (feed["symbol"], feed["timeframe"])
        if key in feed_keys:
            _requests_refuse(label, f"{where} repeats the feed {feed['symbol']}@{feed['timeframe']}")
        feed_keys.add(key)
        files.append({"sha256": feed["sha256"], "role": "feed",
                      "ref": f"{feed['symbol']}@{feed['timeframe']}"})
    recorded_keys = set()
    for index, raw in enumerate(_requests_array(doc["recorded"], "recorded", label)):
        where = f"recorded[{index}]"
        entry = _requests_object(raw, where, label)
        _requests_exact_keys(entry, ("key", "sha256", "columns", "provenanceSha256"), where, label)
        parsed = _requests_recorded_key(entry["key"], label, where)
        valid_symbol(parsed["symbol"], f"{where} key symbol")
        if entry["key"] in recorded_keys:
            _requests_refuse(label, f"{where} repeats the key {entry['key']}")
        recorded_keys.add(entry["key"])
        _requests_sha(entry["sha256"], f"{where}.sha256", label)
        _requests_sha(entry["provenanceSha256"], f"{where}.provenanceSha256", label)
        if entry["columns"] != list(_REQUESTS_RECORDED_COLUMNS):
            _requests_refuse(label, f"{where}.columns must be {list(_REQUESTS_RECORDED_COLUMNS)}")
        files.append({"sha256": entry["sha256"], "role": "recorded", "ref": entry["key"]})
    imports = {}
    for index, raw in enumerate(_requests_array(doc["libraries"], "libraries", label)):
        where = f"libraries[{index}]"
        lib = _requests_object(raw, where, label)
        _requests_exact_keys(lib, ("import", "id", "version", "access", "sha256", "licenseLine",
                                   "requires", "provenanceSha256"), where, label)
        if not isinstance(lib["import"], str) or not _REQUESTS_IMPORT_PATH.match(lib["import"]):
            _requests_refuse(label, f"{where}.import must be <user>/<name>/<version>")
        if lib["import"] in imports:
            _requests_refuse(label, f"{where} repeats the import {lib['import']}")
        if not isinstance(lib["id"], str) or not _REQUESTS_LIBRARY_ID.match(lib["id"]):
            _requests_refuse(label, f"{where}.id must be a PUB;<32 hex> publication id")
        if (not isinstance(lib["version"], str) or not _REQUESTS_LIBRARY_VERSION.match(lib["version"])
                or lib["version"].split(".")[0] != lib["import"].split("/")[2]):
            _requests_refuse(label, f"{where}.version must be the served <major>.<minor> "
                                    "of the imported major")
        if not isinstance(lib["access"], str) or not lib["access"].startswith("open"):
            _requests_refuse(label, f"{where}.access {lib['access']!r} is not an open script access")
        _requests_sha(lib["sha256"], f"{where}.sha256", label)
        _requests_sha(lib["provenanceSha256"], f"{where}.provenanceSha256", label)
        _requests_text(lib["licenseLine"], f"{where}.licenseLine", label, nullable=True)
        requires = lib["requires"]
        if (not isinstance(requires, list)
                or any(not isinstance(p, str) or not _REQUESTS_IMPORT_PATH.match(p) for p in requires)
                or len(set(requires)) != len(requires) or lib["import"] in requires):
            _requests_refuse(label, f"{where}.requires must be distinct import paths other "
                                    "than its own")
        imports[lib["import"]] = lib
        files.append({"sha256": lib["sha256"], "role": "library", "ref": lib["import"]})
    for lib in imports.values():
        for path in lib["requires"]:
            if path not in imports:
                _requests_refuse(label, f"library {lib['import']} requires {path}, which the "
                                        "manifest does not pin")
    return files


def _requests_finite(value) -> bool:
    try:
        return math.isfinite(value)
    except OverflowError:  # an integer past a double
        return False


def _requests_stamp(text: str) -> int:
    """An epoch-millisecond field: an integer an int64 holds (ctypes would
    wrap a larger one silently)."""
    value = int(text)
    if not -(1 << 63) <= value < (1 << 63):
        raise ValueError("stamp out of range")
    return value


def _trade_start_timestamp(value):
    if value is None:
        return None
    try:
        stamp = _requests_stamp(value)
    except (TypeError, ValueError, OverflowError):
        pass
    else:
        # Conversion must not turn a switch or a fraction into a timestamp.
        if not isinstance(value, bool) and (isinstance(value, str) or stamp == value):
            return stamp
    raise ValueError(f"trade_start_time_ms: {_OHLCV_TIMESTAMP_ERROR}")


def _requests_float(text: str, *, empty_is_nan: bool) -> float:
    if text == "" or text == "NaN":
        if empty_is_nan:
            return math.nan
        raise ValueError("empty value")
    return float(text)


def _requests_rows(file, columns, label: str, what: str):
    """How many rows a pinned file holds, and the fields of each, read line by
    line. The whole text and the header are checked before any row."""
    decoder = codecs.getincrementaldecoder("utf-8")()
    lines, last = 0, b"\n"
    file.seek(0)
    try:
        while piece := file.read(_CSV_PIECE):
            decoder.decode(piece)
            lines += piece.count(b"\n")
            last = piece[-1:]
        decoder.decode(b"", True)
    except UnicodeDecodeError:
        _requests_refuse(label, f"{what} is not UTF-8")
    if last != b"\n":
        lines += 1
    file.seek(0)
    rows = (line.rstrip(b"\n").decode("utf-8").split(",") for line in file)
    if next(rows, None) != list(columns):
        _requests_refuse(label, f"{what} header is not {','.join(columns)}")
    return lines - 1, rows


def _parse_requests_feed(file, columns: list, label: str, ref: str):
    """A feed file's bars, closes and named columns, strictly: the header is
    the manifest's columns, every row has one field per column, the stamps
    are integers, the prices finite; an empty (or NaN) volume or extra value
    is a value the symbol does not publish."""
    count, rows = _requests_rows(file, columns, label, f"feed {ref}")
    bars = (BarC * count)()
    close_ms = (ctypes.c_int64 * count)()
    extras = [(name, (ctypes.c_double * count)()) for name in columns[7:]]
    for row_index, fields in enumerate(rows):
        if len(fields) != len(columns):
            _requests_refuse(label, f"feed {ref} row {row_index + 1} has {len(fields)} fields, "
                                    f"not {len(columns)}")
        try:
            timestamp = _requests_stamp(fields[0])
            closes_at = _requests_stamp(fields[1])
            open_, high, low, close = (_requests_float(v, empty_is_nan=False)
                                       for v in fields[2:6])
            volume = _requests_float(fields[6], empty_is_nan=True)
            values = [_requests_float(v, empty_is_nan=True) for v in fields[7:]]
        except ValueError:
            _requests_refuse(label, f"feed {ref} row {row_index + 1} does not parse")
        if not all(math.isfinite(v) for v in (open_, high, low, close)):
            _requests_refuse(label, f"feed {ref} row {row_index + 1} carries a non-finite price")
        bars[row_index].open = open_
        bars[row_index].high = high
        bars[row_index].low = low
        bars[row_index].close = close
        bars[row_index].volume = volume
        bars[row_index].timestamp = timestamp
        close_ms[row_index] = closes_at
        for (_, array), value in zip(extras, values):
            array[row_index] = value
    return bars, close_ms, count, extras


def _parse_requests_tape(file, label: str, ref: str):
    count, rows = _requests_rows(file, _REQUESTS_RECORDED_COLUMNS, label,
                                 f"recorded series {ref}")
    open_ms = (ctypes.c_int64 * count)()
    values = (ctypes.c_double * count)()
    for row_index, fields in enumerate(rows):
        if len(fields) != 2:
            _requests_refuse(label, f"recorded series {ref} row {row_index + 1} has "
                                    f"{len(fields)} fields, not 2")
        try:
            open_ms[row_index] = _requests_stamp(fields[0])
            values[row_index] = _requests_float(fields[1], empty_is_nan=True)
        except ValueError:
            _requests_refuse(label, f"recorded series {ref} row {row_index + 1} does not parse")
    return open_ms, values, count


def load_probe_requests(strategy_dir: Path, environ=None) -> dict | None:
    """The probe's pinned request data, verified and parsed, or None.

    None when PINEFORGE_REQUESTS_ROOT is unset or holds no manifest for this
    probe (the basename of ``strategy_dir``). Otherwise the manifest is held
    to its schema and to this probe, every file it names is read from the
    probe's own ``files/`` and verified against its sha256 (and a feed
    against its byte count), and the feeds, recorded series and symbol facts
    are parsed for installation. Any refusal raises RequestsManifestError,
    naming the manifest and what it refuses.
    """
    env = os.environ if environ is None else environ
    root_text = env.get(REQUESTS_ROOT_ENV)
    if not root_text:
        return None
    slug = Path(strategy_dir).name
    probe_dir = Path(root_text) / slug
    manifest_path = probe_dir / "requests.json"
    if not manifest_path.is_file():
        return None
    label = str(manifest_path)
    try:
        with ExitStack() as opened:
            return _read_probe_requests(probe_dir, manifest_path, slug, label, env, opened)
    except RequestsManifestError:
        raise
    except (OSError, ValueError, TypeError, OverflowError, RecursionError) as error:
        # A manifest the schema cannot even walk -- JSON nested past the
        # recursion limit, a number past a double, an unreadable file -- is
        # refused by name like any other.
        _requests_refuse(label, f"requests manifest cannot be read "
                                f"({type(error).__name__}: {error})")


def _read_probe_requests(probe_dir: Path, manifest_path: Path, slug: str,
                         label: str, env, opened: ExitStack) -> dict:
    manifest_bytes = manifest_path.read_bytes()
    try:
        document = json.loads(manifest_bytes.decode("utf-8"))
    except (UnicodeDecodeError, ValueError):
        _requests_refuse(label, "requests manifest is not valid UTF-8 JSON")
    files = validate_probe_requests(document, label)
    if document["probe"]["slug"] != slug:
        _requests_refuse(label, f"probe.slug {document['probe']['slug']!r} is not this "
                                f"probe's {slug!r}")
    contents = {}
    for entry in files:
        sha = entry["sha256"]
        if sha in contents:
            continue
        path = probe_dir / "files" / sha
        if not path.is_file():
            _requests_refuse(label, f"{entry['role']} {entry['ref']} names files/{sha}, which "
                                    "is missing")
        # The file stays open, so the rows come from the bytes hashed here.
        file = contents[sha] = opened.enter_context(path.open("rb"))
        hasher = hashlib.sha256()
        while piece := file.read(_CSV_PIECE):
            hasher.update(piece)
        if hasher.hexdigest() != sha:
            _requests_refuse(label, f"{entry['role']} {entry['ref']}: files/{sha} does not "
                                    "hash to its name")
    feeds = []
    for feed in document["feeds"]:
        ref = f"{feed['symbol']}@{feed['timeframe']}"
        file = contents[feed["sha256"]]
        size = file.seek(0, os.SEEK_END)
        if size != feed["bytes"]:
            _requests_refuse(label, f"feed {ref} is {size} bytes, the manifest says "
                                    f"{feed['bytes']}")
        bars, close_ms, count, extras = _parse_requests_feed(file, feed["columns"], label, ref)
        feeds.append({"symbol": feed["symbol"], "timeframe": feed["timeframe"],
                      "sha256": feed["sha256"], "bytes": feed["bytes"],
                      "columns": list(feed["columns"][7:]), "bars": count,
                      "bar_array": bars, "close_ms": close_ms, "extras": extras})
    recorded = []
    for entry in document["recorded"]:
        open_ms, values, count = _parse_requests_tape(contents[entry["sha256"]], label,
                                                      entry["key"])
        recorded.append({"key": entry["key"], "sha256": entry["sha256"], "rows": count,
                         "open_ms": open_ms, "values": values})
    symbols = []
    for requested in sorted(document["symbols"]):
        entry = document["symbols"][requested]
        facts = []
        binding = {"symbol": requested, "valid": entry["valid"],
                   "facts_sha256": entry["factsSha256"], "facts": facts}
        if entry["valid"]:
            facts.append(("canonical", entry["canonical"]))
            facts.append(("valid", "true"))
            for field in ("type", "timezone", "session", "currency"):
                facts.append((field, entry["facts"][field]))
            for field, name in (("trading_hours", "tradingHours"),
                                ("regular_hours", "regularHours"),
                                ("extended_hours", "extendedHours")):
                if name in entry["facts"]:
                    facts.append((field, entry["facts"][name]))
            facts.append(("mintick", repr(float(entry["facts"]["mintick"]))))
            if "pointvalue" in entry["facts"]:
                facts.append(("pointvalue", repr(float(entry["facts"]["pointvalue"]))))
            # The listing selects the dates. The feed keeps the requested spelling.
            calendar = _pinned_calendar(env, entry["canonical"])
            if calendar is not None:
                sessions, binding["calendar_sha256"] = calendar
                facts.append(("session_calendar", "".join(f"{o},{c}\n" for o, c in sessions)))
        else:
            facts.append(("valid", "false"))
        symbols.append(binding)
    libraries = [{"import": lib["import"], "sha256": lib["sha256"]}
                 for lib in document["libraries"]]
    return {"manifest": str(manifest_path),
            "manifest_sha256": hashlib.sha256(manifest_bytes).hexdigest(),
            "slug": slug, "probe_id": document["probe"]["probeId"],
            "chart_symbol": document["probe"]["symbol"],
            "window": dict(document["window"]),
            "feeds": feeds, "recorded": recorded, "symbols": symbols,
            "libraries": libraries}


def probe_requests_provenance(requests: dict) -> dict:
    """What the run was handed, for the run provenance: each (key, sha,
    bars), as the aux and native security feeds record theirs."""
    return {
        "manifest_path": requests["manifest"],
        "manifest_sha256": requests["manifest_sha256"],
        "slug": requests["slug"],
        "probe_id": requests["probe_id"],
        "window": requests["window"],
        "feeds": [{"symbol": f["symbol"], "timeframe": f["timeframe"],
                   "sha256": f["sha256"], "bytes": f["bytes"], "bars": f["bars"],
                   "columns": f["columns"]} for f in requests["feeds"]],
        "recorded": [{"key": r["key"], "sha256": r["sha256"], "rows": r["rows"]}
                     for r in requests["recorded"]],
        "symbols": [{k: s[k] for k in ("symbol", "valid", "facts_sha256", "calendar_sha256")
                     if k in s} for s in requests["symbols"]],
        "libraries": list(requests["libraries"]),
    }


def _with_run_failure_code(error: Exception, lib, state) -> Exception:
    """error, carrying the engine's run-failure code when the library reports
    one (strategy_get_last_error_code / _args, engine 1.4.0+):
    ``run_failure_code`` (str) and ``run_failure_args`` (the canonical JSON
    object text). The message and type are unchanged; the command line prints
    the code to stderr (see the __main__ block)."""
    if hasattr(lib, "strategy_get_last_error_code"):
        raw = lib.strategy_get_last_error_code(state)
        code = raw.decode("utf-8", "replace") if raw else ""
        if code:
            raw_args = (lib.strategy_get_last_error_args(state)
                        if hasattr(lib, "strategy_get_last_error_args") else None)
            error.run_failure_code = code
            error.run_failure_args = raw_args.decode("utf-8", "replace") if raw_args else "{}"
    return error


# The text of a failed run that reported neither a text nor a code
# (strategy_last_run_status 1 alone), as docker/run_json.py spells it.
RUN_STATUS_FAILED_TEXT = "the run did not complete and the engine reported no error"
REPORT_SINK_ENV = "PINEFORGE_REPORT_SINK"
# Test-only artifact switch of sink mode (_keep_report_sink): the sink file is
# otherwise unlinked at close.
KEEP_REPORT_SINK_ENV = "PINEFORGE_KEEP_REPORT_SINK"


def _new_harness_report_sink(lib, state, *, harness_dir=None):
    """Reuse run_json's v1 bindings, temporary owner and receipt verification."""
    selected_harness = resolve_paths(harness_dir=(
        HARNESS_DIR if harness_dir is None else harness_dir)).harness_dir
    if not selected_harness.is_dir():
        raise RuntimeError(
            f"report sink harness directory not found: {selected_harness}")
    docker_dir = str(selected_harness)
    if docker_dir not in sys.path:
        sys.path.insert(0, docker_dir)
    import run_json

    required = ("pf_report_sink_version", "strategy_set_report_sink_v1",
                "strategy_report_sink_receipt_v1")
    if any(not hasattr(lib, name) for name in required):
        raise RuntimeError(
            f"{REPORT_SINK_ENV}=1 requires the report sink ABI; rebuild the strategy library")
    run_json._bind_report_sink(lib)
    if int(lib.pf_report_sink_version()) != 1:
        raise RuntimeError("strategy library has an incompatible report sink ABI")
    return run_json._ReportSink(lib, state)


def _harness_sink_equity_count(lib, state) -> int:
    """Save the engine's E count while its handle is live, not from the sink."""
    from run_json import ReportSinkReceiptC

    receipt = ReportSinkReceiptC()
    receipt.struct_size, receipt.version = ctypes.sizeof(receipt), 1
    if (lib.strategy_report_sink_receipt_v1(state, ctypes.byref(receipt)) != 0
            or receipt.complete != 1 or receipt.count_e < 0):
        raise RuntimeError("the engine's report sink equity receipt is incomplete")
    return int(receipt.count_e)


# Each record holds running profit and the number of trades booked before entry.
_TRADE_TOTAL = struct.Struct("=d8x")


def _trade_total(totals, index):
    data = os.pread(totals.fileno(), _TRADE_TOTAL.size, index * _TRADE_TOTAL.size)
    if len(data) != _TRADE_TOTAL.size:
        raise RuntimeError(f"missing running profit for trade {index + 1}")
    return _TRADE_TOTAL.unpack(data)[0]


def _harness_sink_trade(record, totals=None) -> dict:
    trade = record.as_dict()
    number = trade.pop("n")
    if totals is not None:
        trade["_engine_total"] = _trade_total(totals, number - 1)
    trade["is_long"] = trade.pop("side") == "long"
    return trade


class _SinkRows:
    """Repeatable rows backed by the verified sink, with no retained history."""

    def __init__(self, sink, tag, decode, window=None, end_exclusive=False):
        self.sink, self.tag, self.decode = sink, tag, decode
        self.window, self.end_exclusive = window, end_exclusive
        self._length = sink.counts.get(tag, 0) if window is None else None

    def __iter__(self):
        time_key = "timestamp" if self.tag == "X" else "entry_time"
        count = 0
        for record in self.sink.records(self.tag):
            row = self.decode(record)
            # Only trade and trace rows carry a time; the broker-hash and
            # equity sinks decode to bare ints and are never windowed.
            if self.window is None:
                keep = True
            else:
                value = int(row[time_key])
                if self.end_exclusive:
                    keep = self.window[0] <= value < self.window[1]
                else:
                    keep = self.window[0] <= value <= self.window[1]
            if keep:
                count += 1
                yield row
        self._length = count

    def __len__(self):
        if self._length is None:
            self._length = sum(1 for _ in self)
        return self._length

    def __getitem__(self, index):
        if not isinstance(index, int):
            raise TypeError("sink rows support integer indexing only")
        if index < 0:
            index += len(self)
        for position, row in enumerate(self):
            if position == index:
                return row
        raise IndexError("sink row index out of range")


class _SinkReport(dict):
    """A report whose row views remain valid until close(), or context exit."""

    def __init__(self, values, sink, receipt_count_e: int, totals=None):
        super().__init__(values)
        self.sink = sink
        self.receipt_count_e = receipt_count_e
        self.totals = totals

    def close(self):
        try:
            self.sink.close()
        finally:
            if self.totals is not None:
                self.totals.close()

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc_value, traceback):
        self.close()


class _SinkTraceNames:
    """First-use trace names, deduplicated on disk rather than in a set."""

    def __init__(self, sink):
        self.sink = sink

    def __iter__(self):
        with tempfile.TemporaryFile("w+", encoding="ascii", newline="\n") as names:
            for record in self.sink.records("X"):
                name = record.as_dict()["name"]
                wire = json.dumps(name) + "\n"
                names.seek(0)
                if not any(line == wire for line in names):
                    names.seek(0, os.SEEK_END)
                    names.write(wire)
                    yield name


def _report_from_sink(report, sink, receipt_count_e: int, totals=None) -> dict:
    if any((report.trades, report.trades_len,
            report.equity_curve, report.equity_curve_len,
            report.trace, report.trace_len,
            report.broker_state_hash, report.broker_state_hash_len)):
        raise RuntimeError("a report with a sink must contain summary scalars only")
    # This reads scalars and any remaining native trace-name table only.
    result = _SinkReport(_report_to_dict(report), sink, receipt_count_e, totals)
    count = 0
    for record in sink.records("T"):
        count += 1
        trade = record.as_dict()
        if trade["n"] != count:
            raise RuntimeError("the report sink trade rows are out of report order")
        for field in ("entry_price", "exit_price", "qty", "pnl", "pnl_pct",
                      "max_runup", "max_drawdown", "commission"):
            if trade[field] is None:
                raise RuntimeError(f"non-finite report sink trade field: {field}")
    result["trades"] = _SinkRows(sink, "T", lambda row: _harness_sink_trade(row, totals))
    result["trace"] = _SinkRows(sink, "X", lambda record: record.as_dict())
    if not result["trace_names"] and sink.counts.get("X", 0):
        # X carries the name itself. Preserve first-use order when the native
        # summary omits the trace-name table along with its trace array.
        result["trace_names"] = _SinkTraceNames(sink)
    result["broker_state_hash"] = _SinkRows(
        sink, "H", lambda record: int(record.values[0], 16))
    result["equity_curve_time_ms"] = _SinkRows(
        sink, "E", lambda record: record.values[0])
    return result


def _probe_id(strategy_dir: Path) -> str:
    """The name a probe goes by in the sweep's lines: its directory's
    basename (the slug PINEFORGE_REQUESTS_ROOT uses), without whitespace so
    the canary line splits on spaces."""
    return "_".join(strategy_dir.name.split()) or "-"


def _keep_report_sink(probe: str, environ=None) -> bool:
    """Test-only artifact switch: does this probe keep its sink file at close?

    ``PINEFORGE_KEEP_REPORT_SINK=all`` keeps every probe's file; any other
    non-empty value is a comma-separated list of probe ids (_probe_id) and
    keeps exactly those probes' files. Probes run as separate processes and
    nothing is counted across them, so a sweep that wants five artifacts
    names the first five probes of its own order. Unset or empty: no file is
    kept, and close() unlinks every sink as it always does.
    """
    value = (os.environ if environ is None else environ).get(
        KEEP_REPORT_SINK_ENV, "").strip()
    return bool(value) and (
        value == "all" or probe in {part.strip() for part in value.split(",")})


def _sink_canary(probe: str, report: _SinkReport) -> None:
    """Prove this probe read a real, non-empty, complete sink, in one line.

    Prints ``sink_canary: probe=<id> bytes=<n> records=<n> trades=<n>
    equity=<n> ok`` on stdout. ``bytes`` is the sink's size now; ``records``
    and ``equity`` are the T and E rows a fresh strict reader (own offset,
    whole-file SHA-256 check) decodes now. T must equal ReportC.total_trades;
    E must equal receipt.count_e saved from the live engine, independently
    of the sink. Summary-only ReportC.equity_curve_len is zero with a sink.
    No E == script_bars_processed relation is asserted.

    This is Strategy.run's ordinary/observed sink path. Native selected
    windows have an anchor and separate E publication rules; Strategy.run
    does not admit them, and their E-to-bars relation is deliberately
    skipped here. CSV emit-window filtering leaves the full sink intact.
    A missing, non-regular, empty, unreadable or short sink prints these
    same fields with ``FAIL <reason>`` and raises RuntimeError. A run that
    never installed a sink prints no canary, so the sweep must match exactly
    one successful line to each probe it ran. Call before close() unlinks.
    """
    sink, trades = report.sink, int(report["total_trades"])
    size = records = equity = 0
    reason = None
    try:
        size = os.stat(sink.path).st_size
        if not os.path.isfile(sink.path):
            reason = "the sink path is not a regular file"
        elif size <= 0:
            reason = "the sink file is empty"
        else:
            counts = {"T": 0, "E": 0}
            for record in sink.records():
                if record.tag in counts:
                    counts[record.tag] += 1
            # Publish counts only after the strict pass checked its trailer.
            records, equity = counts["T"], counts["E"]
            if records != trades:
                reason = f"{records} T records decoded for {trades} trades"
            elif equity != report.receipt_count_e:
                reason = (f"{equity} E records decoded for "
                          f"{report.receipt_count_e} engine equity points")
    except Exception as error:
        reason = f"the sink cannot be read back: {error}"
    verdict = "ok" if reason is None else "FAIL " + " ".join(str(reason).split())
    print(f"sink_canary: probe={probe} bytes={size} records={records} "
          f"trades={trades} equity={equity} {verdict}")
    if sink.keep:
        print(f"sink_kept: probe={probe} path={sink.path}")
    if reason is not None:
        raise RuntimeError(f"sink canary failed for probe {probe}: {reason}")


def _run_failure_text(lib, state) -> str | None:
    """The error text of the run just made on state, or None when it succeeded.
    A run failed when the engine reports a text (strategy_get_last_error), a
    code (strategy_get_last_error_code, engine 1.4.0+) or a run status of 1
    (strategy_last_run_status), docker/run_json.py's rule: a script stopped by
    runtime.error("") fails instead of reading as a result. The text is "" for
    a coded failure without one, RUN_STATUS_FAILED_TEXT for a status alone.
    Each export is looked up with hasattr: an older library lacks them."""
    text = ""
    if hasattr(lib, "strategy_get_last_error"):
        raw = lib.strategy_get_last_error(state)
        text = raw.decode("utf-8", "replace") if raw else ""
    code = (lib.strategy_get_last_error_code(state)
            if hasattr(lib, "strategy_get_last_error_code") else None)
    status = (lib.strategy_last_run_status(state)
              if hasattr(lib, "strategy_last_run_status") else 0)
    if not (text or code or status == 1):
        return None
    return text if (text or code) else RUN_STATUS_FAILED_TEXT


def _engine_warnings(raw) -> list:
    """Read warning objects, preserving future codes and their argument objects."""
    try:
        doc = json.loads(raw.decode("utf-8") if isinstance(raw, bytes) else raw)
        if not isinstance(doc, list):
            return []
        warnings = [
            {"args": item["args"], "code": item["code"]}
            for item in doc
            if isinstance(item, dict) and isinstance(item.get("code"), str)
            and isinstance(item.get("args"), dict)
        ]
        # Non-finite numbers or excessive nesting must not break report encoding.
        json.dumps(warnings, allow_nan=False)
    except (TypeError, ValueError, AttributeError, RecursionError):
        return []
    return warnings


def _add_run_warnings(lib, state, diagnostics):
    # Read after report assembly, while the strategy still owns the text.
    # Warnings belong only to diagnostics, outside sink records and fingerprints.
    getter = getattr(lib, "strategy_get_run_warnings", None)
    if getter is None:
        return
    warnings = _engine_warnings(getter(state))
    coverage = [item for item in warnings if item["code"] == "history_tick_coverage"]
    if coverage:
        diagnostics["history_tick_coverage"] = coverage[0]["args"].get("rows")
        warnings = [item for item in warnings if item["code"] != "history_tick_coverage"]
    if warnings:
        diagnostics["warnings"] = warnings


class Strategy:
    """Thin ctypes wrapper around one strategy.so."""

    def __init__(self, so_path: Path):
        if not so_path.exists():
            raise FileNotFoundError(
                f"strategy library not found: {so_path}\n"
                f"hint: run `cmake --build build --target corpus_strategies` first"
            )
        self.lib = ctypes.CDLL(str(so_path))
        _check_abi(self.lib)
        self._setup_signatures()

    @property
    def declares_bar_magnifier(self) -> bool:
        """True when the script declares ``use_bar_magnifier = true``: its
        library exports ``strategy_declares_bar_magnifier`` returning 1."""
        return (hasattr(self.lib, "strategy_declares_bar_magnifier")
                and self.lib.strategy_declares_bar_magnifier() == 1)

    def corpus_inputs(self, params, state=None) -> dict[str, str]:
        """Bind metadata collisions to this module, optionally on its live state."""
        if not any(_is_corpus_metadata_key(key) for key in params):
            return corpus_input_values(params)
        if state is not None:
            return corpus_input_values(
                params, declared_input_names=declared_pine_input_names(self.lib, state))
        state = self.lib.strategy_create(b"{}")
        if not state:
            raise RuntimeError("NEEDS a strategy handle for declared Pine input binding")
        try:
            return self.corpus_inputs(params, state)
        finally:
            self.lib.strategy_free(state)

    def _setup_signatures(self) -> None:
        L = self.lib
        L.strategy_create.argtypes = [ctypes.c_char_p]
        L.strategy_create.restype = ctypes.c_void_p

        L.run_backtest_full.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(BarC), ctypes.c_int,
            ctypes.c_char_p, ctypes.c_char_p,
            ctypes.c_int, ctypes.c_int, ctypes.c_int,
            ctypes.POINTER(ReportC),
        ]
        L.run_backtest_full.restype = None

        L.strategy_free.argtypes = [ctypes.c_void_p]
        L.report_free.argtypes = [ctypes.POINTER(ReportC)]
        if hasattr(L, "strategy_set_trade_totals_fd_v1"):
            L.strategy_set_trade_totals_fd_v1.argtypes = [ctypes.c_void_p, ctypes.c_int]
            L.strategy_set_trade_totals_fd_v1.restype = ctypes.c_int
        if hasattr(L, "strategy_set_cache_policy_v1"):
            L.strategy_set_cache_policy_v1.argtypes = [
                ctypes.c_void_p, ctypes.POINTER(CachePolicyC)]
            L.strategy_set_cache_policy_v1.restype = ctypes.c_int
        if hasattr(L, "strategy_closed_trade_entry_incarnation"):
            L.strategy_closed_trade_entry_incarnation.argtypes = [
                ctypes.c_void_p, ctypes.c_int]
            L.strategy_closed_trade_entry_incarnation.restype = ctypes.c_uint64
        if hasattr(L, "strategy_get_last_error"):
            L.strategy_get_last_error.argtypes = [ctypes.c_void_p]
            L.strategy_get_last_error.restype = ctypes.c_char_p
        for name in ("strategy_get_last_error_code", "strategy_get_last_error_args"):
            if hasattr(L, name):
                getattr(L, name).argtypes = [ctypes.c_void_p]
                getattr(L, name).restype = ctypes.c_char_p
        if hasattr(L, "strategy_get_run_warnings"):
            L.strategy_get_run_warnings.argtypes = [ctypes.c_void_p]
            L.strategy_get_run_warnings.restype = ctypes.c_char_p
        if hasattr(L, "strategy_last_run_status"):  # read by _run_failure_text
            L.strategy_last_run_status.argtypes = [ctypes.c_void_p]
            L.strategy_last_run_status.restype = ctypes.c_int
        if hasattr(L, "strategy_stream_begin"):
            L.strategy_stream_begin.argtypes = [
                ctypes.c_void_p, ctypes.POINTER(BarC), ctypes.c_int,
                ctypes.c_char_p, ctypes.c_char_p]
            L.strategy_stream_begin.restype = ctypes.c_int
            L.strategy_stream_push_tick.argtypes = [
                ctypes.c_void_p, ctypes.POINTER(TradeTickC)]
            L.strategy_stream_push_tick.restype = ctypes.c_int
            L.strategy_stream_push_ticks.argtypes = [
                ctypes.c_void_p, ctypes.POINTER(TradeTickC), ctypes.c_int]
            L.strategy_stream_push_ticks.restype = ctypes.c_int
            L.strategy_stream_advance_time.argtypes = [
                ctypes.c_void_p, ctypes.c_int64]
            L.strategy_stream_advance_time.restype = ctypes.c_int
            L.strategy_stream_end.argtypes = [ctypes.c_void_p, ctypes.c_int]
            L.strategy_stream_end.restype = ctypes.c_int
            L.strategy_stream_fill_report.argtypes = [
                ctypes.c_void_p, ctypes.POINTER(ReportC)]
            L.strategy_stream_fill_report.restype = ctypes.c_int
        if hasattr(L, "strategy_set_input"):
            L.strategy_set_input.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p]
        if hasattr(L, "strategy_set_override"):
            L.strategy_set_override.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p]
        if hasattr(L, "strategy_set_trace_enabled"):
            L.strategy_set_trace_enabled.argtypes = [ctypes.c_void_p, ctypes.c_int]
        if hasattr(L, "strategy_set_trade_start_time"):
            L.strategy_set_trade_start_time.argtypes = [ctypes.c_void_p, ctypes.c_int64]
        if hasattr(L, "strategy_request_abort"):
            L.strategy_request_abort.argtypes = [ctypes.c_void_p]
            L.strategy_request_abort.restype = None
        if hasattr(L, "strategy_set_realtime_tail"):
            L.strategy_set_realtime_tail.argtypes = [
                ctypes.c_void_p, ctypes.c_int, ctypes.c_int]
            L.strategy_set_realtime_tail.restype = None
        if hasattr(L, "strategy_set_probe_suppress_tail_logic"):
            L.strategy_set_probe_suppress_tail_logic.argtypes = [
                ctypes.c_void_p, ctypes.c_int]
            L.strategy_set_probe_suppress_tail_logic.restype = None
        # ABI v4 live-runtime surface (task 4): force the intrabar path order
        # / read the last bar's dual-entry-stop arbitration winner. Older
        # .so builds may predate these exports -- hasattr-guarded like the
        # other live-runtime setters above.
        if hasattr(L, "strategy_set_path_order"):
            L.strategy_set_path_order.argtypes = [ctypes.c_void_p, ctypes.c_int]
            L.strategy_set_path_order.restype = None
        if hasattr(L, "strategy_last_bar_dual_entry_path"):
            L.strategy_last_bar_dual_entry_path.argtypes = [ctypes.c_void_p]
            L.strategy_last_bar_dual_entry_path.restype = ctypes.c_int
        # ABI v4 live-runtime surface (task 6): toggle per-script-bar
        # broker-state hash recording / read the final state's hash. Older
        # .so builds may predate these exports -- hasattr-guarded like the
        # other live-runtime setters above.
        if hasattr(L, "strategy_set_broker_state_hash_recording"):
            L.strategy_set_broker_state_hash_recording.argtypes = [
                ctypes.c_void_p, ctypes.c_int]
            L.strategy_set_broker_state_hash_recording.restype = None
        if hasattr(L, "strategy_broker_state_hash"):
            L.strategy_broker_state_hash.argtypes = [ctypes.c_void_p]
            L.strategy_broker_state_hash.restype = ctypes.c_uint64
        # ABI v4 live-runtime surface (task 7): the resting-order book through
        # the generated POD mirror (pf_pending_order_v1_t). The ctypes struct
        # is built from the runtime's own field table -- see
        # build_pending_order_struct -- so an appended field cannot
        # desynchronise this reader. Older .so builds predate the exports:
        # hasattr-guarded, IntentRowV1 stays None and --dump-book warns.
        self.pending_order_layout: list[tuple[str, str, int, int]] | None = None
        self.IntentRowV1: type | None = None
        if hasattr(L, "strategy_pending_order_layout"):
            L.strategy_pending_orders_len.argtypes = [ctypes.c_void_p]
            L.strategy_pending_orders_len.restype = ctypes.c_int
            L.strategy_pending_order_get.argtypes = [
                ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p, ctypes.c_size_t]
            L.strategy_pending_order_get.restype = ctypes.c_int
            L.strategy_pending_order_layout.argtypes = [ctypes.POINTER(ctypes.c_int)]
            L.strategy_pending_order_layout.restype = ctypes.POINTER(PfFieldDescC)
            self.pending_order_layout = _pending_order_layout(L)
            self.IntentRowV1 = build_pending_order_struct(self.pending_order_layout)
        # ABI v4 live-runtime surface (task 8): engine-computed derived order
        # values (fill qty / partition / close-only, level resolution,
        # effective levels) and the position scalars. hasattr-guarded like
        # the rest; has_order_derived gates the --dump-book enrichment.
        self.has_order_derived = hasattr(L, "strategy_pending_order_fill_qty")
        if self.has_order_derived:
            L.strategy_pending_order_fill_qty.argtypes = [
                ctypes.c_void_p, ctypes.c_int, ctypes.c_double,
                ctypes.POINTER(ctypes.c_double), ctypes.POINTER(ctypes.c_int),
                ctypes.POINTER(ctypes.c_int)]
            L.strategy_pending_order_fill_qty.restype = ctypes.c_int
            L.strategy_pending_order_level_resolved.argtypes = [ctypes.c_void_p, ctypes.c_int]
            L.strategy_pending_order_level_resolved.restype = ctypes.c_int
            L.strategy_pending_order_effective_levels.argtypes = [
                ctypes.c_void_p, ctypes.c_int, ctypes.POINTER(ctypes.c_double),
                ctypes.POINTER(ctypes.c_double), ctypes.POINTER(ctypes.c_double)]
            L.strategy_pending_order_effective_levels.restype = ctypes.c_int
            L.strategy_trail_best_price.argtypes = [ctypes.c_void_p]
            L.strategy_trail_best_price.restype = ctypes.c_double
            L.strategy_position_avg_price.argtypes = [ctypes.c_void_p]
            L.strategy_position_avg_price.restype = ctypes.c_double
            L.strategy_position_cycle_seq.argtypes = [ctypes.c_void_p]
            L.strategy_position_cycle_seq.restype = ctypes.c_int64
        # ABI v4 live-runtime surface (task 9): closed-trade id / exit-comment
        # / close-cause accessors (report-row scope, spans range-end rows
        # like strategy_closed_trade_entry_incarnation) and the position
        # size / equity / script-bars-processed scalars. Older .so builds
        # predate these exports -- hasattr-guarded like the rest.
        if hasattr(L, "strategy_closed_trade_entry_id"):
            L.strategy_closed_trade_entry_id.argtypes = [ctypes.c_void_p, ctypes.c_int]
            L.strategy_closed_trade_entry_id.restype = ctypes.c_char_p
            L.strategy_closed_trade_exit_id.argtypes = [ctypes.c_void_p, ctypes.c_int]
            L.strategy_closed_trade_exit_id.restype = ctypes.c_char_p
            L.strategy_closed_trade_exit_comment.argtypes = [ctypes.c_void_p, ctypes.c_int]
            L.strategy_closed_trade_exit_comment.restype = ctypes.c_char_p
        if hasattr(L, "strategy_closed_trade_close_cause"):
            L.strategy_closed_trade_close_cause.argtypes = [ctypes.c_void_p, ctypes.c_int]
            L.strategy_closed_trade_close_cause.restype = ctypes.c_int
        if hasattr(L, "strategy_position_size"):
            L.strategy_position_size.argtypes = [ctypes.c_void_p]
            L.strategy_position_size.restype = ctypes.c_double
        if hasattr(L, "strategy_current_equity"):
            L.strategy_current_equity.argtypes = [ctypes.c_void_p]
            L.strategy_current_equity.restype = ctypes.c_double
        if hasattr(L, "strategy_initial_capital"):
            L.strategy_initial_capital.argtypes = [ctypes.c_void_p]
            L.strategy_initial_capital.restype = ctypes.c_double
        if hasattr(L, "strategy_script_bars_processed"):
            L.strategy_script_bars_processed.argtypes = [ctypes.c_void_p]
            L.strategy_script_bars_processed.restype = ctypes.c_int64
        # ``strategy_set_chart_timezone`` lets the harness tell the engine
        # which IANA wall-clock zone Pine's ``hour`` / ``minute`` /
        # ``dayofweek`` (and the 1-arg function overloads) should produce.
        # Without it the engine stays on UTC and silently diverges by N
        # hours from a TV chart exported under a non-UTC tz. Older .so
        # files predate this export, so we hasattr-guard the wiring and
        # fall back to UTC for them.
        if hasattr(L, "strategy_set_chart_timezone"):
            L.strategy_set_chart_timezone.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
            L.strategy_set_chart_timezone.restype = None
        # Optional volume-weighted magnifier toggle. Older .so builds
        # may predate this export — hasattr-guarded so the rest of the
        # harness keeps working with the legacy ABI.
        if hasattr(L, "strategy_set_magnifier_volume_weighted"):
            L.strategy_set_magnifier_volume_weighted.argtypes = [
                ctypes.c_void_p, ctypes.c_int]
            L.strategy_set_magnifier_volume_weighted.restype = None
        # A script that declares strategy(..., use_bar_magnifier = true)
        # exports this (returning 1); every other library lacks it.
        if hasattr(L, "strategy_declares_bar_magnifier"):
            L.strategy_declares_bar_magnifier.argtypes = []
            L.strategy_declares_bar_magnifier.restype = ctypes.c_int
        # Symbol metadata plumbing (#19). Exchange tz / session feed
        # session.ismarket / time(session); the metadata setter injects
        # fundamental fields (shares_outstanding_*, target_price_*, ...).
        # Older .so builds predate these exports — hasattr-guarded.
        if hasattr(L, "strategy_set_syminfo_timezone"):
            L.strategy_set_syminfo_timezone.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
            L.strategy_set_syminfo_timezone.restype = None
        if hasattr(L, "strategy_set_syminfo_session"):
            L.strategy_set_syminfo_session.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
            L.strategy_set_syminfo_session.restype = None
        # syminfo.type ("forex"/"stock"/"crypto"/...) + the generic string
        # member setter (ticker/tickerid/currency/basecurrency/...). Older
        # .so builds predate these exports — hasattr-guarded like the rest.
        if hasattr(L, "strategy_set_syminfo_type"):
            L.strategy_set_syminfo_type.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
            L.strategy_set_syminfo_type.restype = None
        if hasattr(L, "strategy_set_syminfo_string"):
            L.strategy_set_syminfo_string.argtypes = [
                ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p]
            L.strategy_set_syminfo_string.restype = ctypes.c_int
        if hasattr(L, "strategy_set_syminfo_metadata"):
            L.strategy_set_syminfo_metadata.argtypes = [
                ctypes.c_void_p, ctypes.c_char_p, ctypes.c_double]
            L.strategy_set_syminfo_metadata.restype = None
        if hasattr(L, "strategy_set_account_currency_fx_series"):
            L.strategy_set_account_currency_fx_series.argtypes = [
                ctypes.c_void_p, ctypes.POINTER(ctypes.c_int64),
                ctypes.POINTER(ctypes.c_double), ctypes.c_int]
            L.strategy_set_account_currency_fx_series.restype = ctypes.c_int
        for name in ("strategy_set_aux_security_feed",
                     "strategy_set_aux_security_feed_borrowed_v1"):
            if hasattr(L, name):
                getattr(L, name).argtypes = [
                    ctypes.c_void_p, ctypes.POINTER(BarC), ctypes.c_int,
                    ctypes.c_char_p]
                getattr(L, name).restype = ctypes.c_int
        if hasattr(L, "strategy_set_aux_security_finer_feed"):
            L.strategy_set_aux_security_finer_feed.argtypes = [
                ctypes.c_void_p, ctypes.POINTER(BarC), ctypes.c_int,
                ctypes.c_char_p]
            L.strategy_set_aux_security_finer_feed.restype = ctypes.c_int
        if hasattr(L, "strategy_set_native_security_feed"):
            L.strategy_set_native_security_feed.argtypes = [
                ctypes.c_void_p, ctypes.c_char_p, ctypes.POINTER(BarC),
                ctypes.c_int]
            L.strategy_set_native_security_feed.restype = ctypes.c_int
        if hasattr(L, "strategy_set_symbol_feed"):
            L.strategy_set_symbol_feed.argtypes = [
                ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p,
                ctypes.POINTER(BarC), ctypes.POINTER(ctypes.c_int64), ctypes.c_int]
            L.strategy_set_symbol_feed.restype = ctypes.c_int
        if hasattr(L, "strategy_set_symbol_feed_column"):
            L.strategy_set_symbol_feed_column.argtypes = [
                ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p,
                ctypes.POINTER(ctypes.c_double), ctypes.c_int]
            L.strategy_set_symbol_feed_column.restype = ctypes.c_int
        if hasattr(L, "strategy_set_symbol_facts"):
            L.strategy_set_symbol_facts.argtypes = [
                ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p]
            L.strategy_set_symbol_facts.restype = ctypes.c_int
        if hasattr(L, "strategy_set_recorded_series"):
            L.strategy_set_recorded_series.argtypes = [
                ctypes.c_void_p, ctypes.c_char_p, ctypes.POINTER(ctypes.c_int64),
                ctypes.POINTER(ctypes.c_double), ctypes.c_int]
            L.strategy_set_recorded_series.restype = ctypes.c_int
        if hasattr(L, "strategy_set_syminfo_mintick"):
            L.strategy_set_syminfo_mintick.argtypes = [ctypes.c_void_p, ctypes.c_double]
            L.strategy_set_syminfo_mintick.restype = None
        if hasattr(L, "strategy_set_syminfo_pointvalue"):
            L.strategy_set_syminfo_pointvalue.argtypes = [ctypes.c_void_p, ctypes.c_double]
            L.strategy_set_syminfo_pointvalue.restype = None
        if hasattr(L, "pf_version_get"):
            L.pf_version_get.restype = PfVersionC
        if hasattr(L, "pf_version_string"):
            L.pf_version_string.restype = ctypes.c_char_p

    def _install_probe_requests(self, state, requests: dict) -> None:
        """Install a probe's pinned request data through the four symbol-data
        setters (lane XSYM-D): every symbol's facts, every feed with its named
        columns, every recorded series. A refusal names what was refused."""
        def refused(what: str):
            detail = ""
            if hasattr(self.lib, "strategy_get_last_error"):
                err_ptr = self.lib.strategy_get_last_error(state)
                if err_ptr:
                    detail = err_ptr.decode("utf-8", "replace")
            raise _with_run_failure_code(
                RuntimeError(f"engine rejected {what}" + (f": {detail}" if detail else "")),
                self.lib, state)
        for symbol in requests["symbols"]:
            for field, value in symbol["facts"]:
                if self.lib.strategy_set_symbol_facts(
                        state, symbol["symbol"].encode(), field.encode(),
                        str(value).encode()) != 0:
                    refused(f"symbol fact {symbol['symbol']}.{field}")
        for feed in requests["feeds"]:
            key, timeframe = feed["symbol"].encode(), feed["timeframe"].encode()
            if self.lib.strategy_set_symbol_feed(
                    state, key, timeframe, feed["bar_array"], feed["close_ms"],
                    feed["bars"]) != 0:
                refused(f"symbol feed {feed['symbol']}@{feed['timeframe']}")
            for name, values in feed["extras"]:
                if self.lib.strategy_set_symbol_feed_column(
                        state, key, timeframe, name.encode(), values, feed["bars"]) != 0:
                    refused(f"feed column {feed['symbol']}@{feed['timeframe']}.{name}")
        for series in requests["recorded"]:
            if self.lib.strategy_set_recorded_series(
                    state, series["key"].encode(), series["open_ms"], series["values"],
                    series["rows"]) != 0:
                refused(f"recorded series {series['key']}")

    def _install_magnifier_chart(self, state, chart: dict) -> None:
        """Supply the chart's own bars independently of the minutes and requests."""
        if not hasattr(self.lib, "strategy_set_recorded_series"):
            raise RuntimeError("strategy library lacks recorded chart support; rebuild it")
        path = Path(chart["path"])
        if _sha256_file(path) != chart["source_file_sha256"]:
            raise RuntimeError("daily chart changed after magnifier planning")
        bars, n, _ = _load_bars(path, ohlcv_start_ms=chart["first_ms"], ohlcv_end_ms=chart["last_ms"])
        stamps = (ctypes.c_int64 * n)(*(bar.timestamp for bar in bars))
        for field in ("open", "high", "low", "close", "volume"):
            values = (ctypes.c_double * n)(*(getattr(bar, field) for bar in bars))
            key = f"chart.{field}"
            if self.lib.strategy_set_recorded_series(state, key.encode(), stamps, values, n) != 0:
                raise _with_run_failure_code(RuntimeError(f"engine rejected {key}"), self.lib, state)

    def _probe_fill_qty(self, state, index: int, price: float) -> dict | None:
        """One strategy_pending_order_fill_qty probe -> {price, qty, close_only,
        partition, partition_name}; None when the order has no opening size
        (rc 1, an EXIT) or the price is not finite."""
        if price is None or not math.isfinite(price):
            return None
        qty = ctypes.c_double(float("nan"))
        close_only = ctypes.c_int(-1)
        partition = ctypes.c_int(-1)
        rc = self.lib.strategy_pending_order_fill_qty(
            state, index, float(price), ctypes.byref(qty),
            ctypes.byref(close_only), ctypes.byref(partition))
        if rc == 1:
            return None
        if rc != 0:
            raise RuntimeError(
                f"strategy_pending_order_fill_qty({index}, {price}) returned {rc}")
        return {
            "price": float(price),
            "qty": _nan_to_none(qty.value),
            "close_only": int(close_only.value),
            "partition": int(partition.value),
            "partition_name": FILL_QTY_PARTITIONS.get(int(partition.value), "?"),
        }

    def read_order_derived(self, state, index: int,
                           last_close: float | None = None) -> dict | None:
        """ABI v4 task 8: the engine-computed derived values of one resting
        order. ``level_resolved`` and ``effective_levels`` are the engine's
        reads verbatim (NaN -> None). ``fill_qty`` reports the engine-sized
        opening quantity at every finite effective STOP / LIMIT level the
        order itself carries (the prices a priced entry can fill at) and at
        ``last_close`` (the MARKET / gap-through proxy: the next open is
        unknown after a run, the last close is its best stand-in); None for
        an EXIT, which has no opening size. None when the .so predates the
        exports."""
        if not getattr(self, "has_order_derived", False):
            return None
        resolved = int(self.lib.strategy_pending_order_level_resolved(state, index))
        stop = ctypes.c_double(float("nan"))
        limit = ctypes.c_double(float("nan"))
        trail = ctypes.c_double(float("nan"))
        rc = self.lib.strategy_pending_order_effective_levels(
            state, index, ctypes.byref(stop), ctypes.byref(limit), ctypes.byref(trail))
        if rc != 0:
            raise RuntimeError(
                f"strategy_pending_order_effective_levels({index}) returned {rc}")
        levels = {
            "stop": _nan_to_none(stop.value),
            "limit": _nan_to_none(limit.value),
            "trail_activation": _nan_to_none(trail.value),
        }
        fill_qty: dict[str, dict] | None = {}
        for key, price in (("at_stop", levels["stop"]), ("at_limit", levels["limit"]),
                           ("at_last_close", last_close)):
            if price is None:
                continue
            probe = self._probe_fill_qty(state, index, price)
            if probe is None:      # rc 1: an EXIT -- no opening size at all
                fill_qty = None
                break
            fill_qty[key] = probe
        return {
            "level_resolved": resolved,
            "effective_levels": levels,
            "fill_qty": fill_qty,
        }

    def read_position_scalars(self, state) -> dict | None:
        """ABI v4 task 8: strategy_position_avg_price (None when flat),
        strategy_position_cycle_seq (0 when flat), strategy_trail_best_price
        (None until a position filled). None when the .so predates them."""
        if not getattr(self, "has_order_derived", False):
            return None
        return {
            "avg_price": _nan_to_none(self.lib.strategy_position_avg_price(state)),
            "cycle_seq": int(self.lib.strategy_position_cycle_seq(state)),
            "trail_best_price": _nan_to_none(self.lib.strategy_trail_best_price(state)),
        }

    def read_pending_orders(self, state, last_close: float | None = None) -> list[dict]:
        """Snapshot the live handle's resting-order book (ABI v4 task 7):
        strategy_pending_orders_len + one strategy_pending_order_get per
        order, each decoded through the layout-built IntentRowV1. Must be
        called while ``state`` is alive (run() does so before strategy_free).
        Empty list when the .so predates the exports (IntentRowV1 is
        None) -- callers that need to distinguish check that attribute.
        When the .so also exports the task-8 derived accessors each dict
        gains a ``derived`` sub-dict (read_order_derived; ``last_close`` is
        the fill-qty probe price for the MARKET / gap-through case)."""
        if self.IntentRowV1 is None or self.pending_order_layout is None:
            return []
        n = int(self.lib.strategy_pending_orders_len(state))
        book: list[dict] = []
        for i in range(n):
            rec = self.IntentRowV1()
            rc = self.lib.strategy_pending_order_get(
                state, i, ctypes.byref(rec), ctypes.sizeof(rec))
            if rc != 0:
                raise RuntimeError(f"strategy_pending_order_get({i}) returned {rc} (len={n})")
            if int(rec.struct_version) != PENDING_ORDER_STRUCT_VERSION:
                raise RuntimeError(
                    f"pending order {i}: struct_version {int(rec.struct_version)} != "
                    f"{PENDING_ORDER_STRUCT_VERSION}")
            if int(rec.size) != ctypes.sizeof(rec):
                raise RuntimeError(
                    f"pending order {i}: runtime size {int(rec.size)} != "
                    f"layout-built sizeof {ctypes.sizeof(rec)}")
            entry = pending_order_to_dict(rec, self.pending_order_layout)
            derived = self.read_order_derived(state, i, last_close)
            if derived is not None:
                entry["derived"] = derived
            book.append(entry)
        return book

    def run(self, bars_csv: Path, params: dict | None = None,
            *, trace_enabled: bool = False, trade_start_time_ms: int | None = None,
            realtime_tail_horizon: int | None = None,
            probe_suppress_tail: bool = False,
            path_order: str | None = None,
            broker_state_hash_recording: bool = False,
            dump_book: bool = False,
            strategy_overrides: dict | None = None,
            chart_timezone: str | None = None,
            syminfo_timezone: str | None = None,
            syminfo_session: str | None = None,
            syminfo_type: str | None = None,
            syminfo_strings: dict | None = None,
            syminfo_metadata: dict | None = None,
            syminfo_mintick: float | None = None,
            syminfo_pointvalue: float | None = None,
            account_currency_fx_series: "tuple | None" = None,
            account_currency_fx_day_begins: "list | None" = None,
            account_currency_fx_source_sha256: str | None = None,
            input_tf: str | None = None, script_tf: str | None = None,
            aux_security_ohlcv_csv: Path | None = None,
            aux_security_input_tf: str | None = None,
            aux_security_source_file_sha256: str | None = None,
            aux_security_finer_ohlcv_csv: Path | None = None,
            aux_security_finer_input_tf: str | None = None,
            aux_security_finer_source_file_sha256: str | None = None,
            native_security_feeds: dict | None = None,
            request_feed_before_ms: int | None = None,
            report_terminal_quote: tuple | None = None,
            report_terminal_quote_source_sha256: str | None = None,
            ohlcv_start_ms: int | None = None,
            ohlcv_end_ms: int | None = None,
            bar_magnifier: bool | None = None,  # None: as the script declares
            magnifier_samples: int = 4,
            magnifier_distribution: str = "ENDPOINTS",
            magnifier_volume_weighted: bool = False,
            preloaded_bars: "tuple | None" = None,
            probe_requests: dict | None = None,
            ohlcv_tail_bar: "tuple | None" = None,
            magnifier_chart: dict | None = None,
            chart_opens: "list | None" = None,
            on_report=None,
            loop_timing: dict | None = None,
            fingerprint_settings: dict | None = None) -> dict:
        """Read OHLCV from CSV, drive the engine, return a report dict.

        ``preloaded_bars`` (a ``(BarC[], n)`` tuple, already trimmed) lets a
        batch driver parse the shared feed ONCE and reuse it across every
        strategy/candidate — skipping the per-run CSV parse + ctypes array build
        that otherwise dominates wall time. When given, ``bars_csv`` /
        ``ohlcv_start_ms`` / ``ohlcv_end_ms`` are ignored (the caller has already
        sliced). Behaviour is otherwise identical to the CSV path.

        ``ohlcv_start_ms`` (when provided) trims the loaded OHLCV so the
        engine's first bar is at-or-after that timestamp. This is required
        for probes that pin matrix/array warmup depth to the user's TV
        chart history (e.g. ``var matrix<bool>`` accumulators, where
        feeding the full 6-month warmup CSV pre-fills the mask before the
        comparison window begins and the entry gate becomes a no-op).
        Mirrors the per-probe ``inputs.json::ohlcv_start_ms`` metadata
        the validator already honours.

        ``ohlcv_end_ms`` symmetrically drops bars after that timestamp
        (inclusive bound), letting validation tooling test alternate
        spans without a trimmed CSV copy.

        CSV-backed runs also return ``source_feed_sha256``: the canonical
        identity of the full parsed source tape before either bound is applied.
        Preloaded-bar callers retain their established return shape and do not
        receive an inferred identity for an already-sliced buffer.

        ``request_feed_before_ms`` (when given) ends every request.security
        feed this run installs -- the auxiliary feed, the finer auxiliary feed
        and each native feed -- before that timestamp: only the rows stamped
        earlier reach the engine (_load_aux_bars_snapshot), with no start
        bound. For a recorded served range, main() passes the end of its
        last included chart bar (_tv_served_range_ms).
        Each feed's identities still cover the whole file.

        ``ohlcv_tail_bar`` (when given) is one ``(timestamp, open, high,
        low, close, volume)`` input bar appended after the loaded bars when it
        is later than the last of them.

        ``magnifier_chart`` supplies the daily bars in the chart window.
        Only actual minutes contribute to the hourly path.

        ``account_currency_fx_series`` holds the times and the rates of a
        curve, which the engine gets as they are. With
        ``account_currency_fx_day_begins`` they are the ends and the closes of
        the pair's daily bars, which began at those times. The engine then gets
        the curve daily_rate_points builds from the run's first bar, and the
        returned dict carries it as ``account_currency_fx_series``.
        ``chart_opens`` lists the opens of the chart's bars when the input is
        finer; without it the input's first bar is the run's.

        ``on_report`` (when given) is invoked with the live ``ReportC``
        after the engine-error check and BEFORE ``report_free``, so
        callers can read report fields the summary dict does not carry
        (``metrics.equity``, the raw ``equity_curve``, ...).

        ``loop_timing`` (when given) receives ``engine_loop_seconds`` for
        the native call, outside the returned report dict.

        ``fingerprint_settings`` receives the effective settings receipt
        when available, before the handle that ran the strategy is freed.

        ``dump_book`` adds ``pending_orders`` -- the post-run resting-order
        book as a list of dicts (read_pending_orders, ABI v4 task 7), each
        carrying a ``derived`` sub-dict (fill qty / partition / close-only
        at every finite effective level and at the last close, level
        resolution, effective levels; ABI v4 task 8) -- and ``position``
        (avg_price, cycle_seq, trail_best_price) to the returned dict.
        Read-only: the run itself is unchanged. Omitted (not an empty list)
        when the .so predates the exports; ``derived`` / ``position`` are
        omitted when it predates only the task-8 accessors.

        With ``PINEFORGE_REPORT_SINK=1``, require the v1 sink ABI and return
        a context-managed dict whose trades, trace, broker hashes and equity
        timestamps are repeatable disk-backed views. Use ``with strat.run(...)
        as report:`` or call ``report.close()`` after consuming these views.
        The CLI closes each report, including a discarded emit-window rerun.
        ``on_report`` still sees the native report, which has summary scalars
        only in this mode. The sink is a named owner-only temporary file that
        every view re-opens by its real path (own offset), the same on Linux
        and macOS; close() unlinks it.
        """
        trade_start_time_ms = _trade_start_timestamp(trade_start_time_ms)
        source_feed_sha256 = None
        if preloaded_bars is not None:
            # Preserve the established (bars, n) contract. A future
            # fingerprinting caller using preloaded bars must supply the
            # source-tape identity through an explicit API rather than hashing
            # an already-sliced subset here.
            bars, n = preloaded_bars
        else:
            bars, n, source_feed_sha256 = _load_bars(
                bars_csv, ohlcv_start_ms=ohlcv_start_ms,
                ohlcv_end_ms=ohlcv_end_ms, library=self.lib)
        if ohlcv_tail_bar is not None:
            bars, n = _with_tail_bar(bars, n, ohlcv_tail_bar)
        if account_currency_fx_day_begins is not None:
            opens = chart_opens or (bars[i].timestamp for i in range(n))
            account_currency_fx_series = daily_rate_points(
                zip(account_currency_fx_day_begins, *account_currency_fx_series),
                _first_bar_ms(opens, syminfo_metadata))
        aux_requested = (aux_security_ohlcv_csv is not None
                         or aux_security_input_tf is not None)
        aux_bars = None
        aux_n = 0
        aux_source_feed_sha256 = None
        aux_source_file_sha256 = None
        if aux_requested:
            if aux_security_ohlcv_csv is None or not aux_security_input_tf:
                raise ValueError(
                    "aux_security_ohlcv_csv and aux_security_input_tf must be set together")
            if not hasattr(self.lib, "strategy_set_aux_security_feed"):
                raise RuntimeError(
                    "strategy library lacks auxiliary request.security feed support; rebuild it")
            (aux_bars, aux_n, aux_source_feed_sha256,
             aux_source_file_sha256) = _checked_aux_bars(
                 Path(aux_security_ohlcv_csv), request_feed_before_ms,
                 aux_security_source_file_sha256, library=self.lib)
        # The second, finer auxiliary feed: the same checks on its own pair,
        # and it is read only beside the first feed.
        finer_requested = (aux_security_finer_ohlcv_csv is not None
                           or aux_security_finer_input_tf is not None)
        finer_bars = None
        finer_n = 0
        finer_source_feed_sha256 = None
        finer_source_file_sha256 = None
        if finer_requested:
            if (aux_security_finer_ohlcv_csv is None
                    or not aux_security_finer_input_tf):
                raise ValueError(
                    "aux_security_finer_ohlcv_csv and aux_security_finer_input_tf "
                    "must be set together")
            if not aux_requested:
                raise ValueError(
                    "aux_security_finer_ohlcv_csv needs aux_security_ohlcv_csv: "
                    "the second auxiliary feed is read only beside the first")
            if not hasattr(self.lib, "strategy_set_aux_security_finer_feed"):
                raise RuntimeError(
                    "strategy library lacks second auxiliary request.security "
                    "feed support; rebuild it")
            (finer_bars, finer_n, finer_source_feed_sha256,
             finer_source_file_sha256, finer_has_source_rows) = _load_aux_bars_snapshot(
                 Path(aux_security_finer_ohlcv_csv),
                 before_ms=request_feed_before_ms, library=self.lib)
            if (aux_security_finer_source_file_sha256 is not None
                    and aux_security_finer_source_file_sha256
                    != finer_source_file_sha256):
                raise RuntimeError(
                    "second auxiliary request.security OHLCV export changed "
                    "after metadata resolution")
            # With the first feed still in use, zero finer bars leave a finer request at na.
            if not finer_has_source_rows:
                raise ValueError(
                    "second auxiliary request.security OHLCV export contains "
                    "no bars")
        native_feed_arrays = []
        native_feed_report = {}
        if native_security_feeds:
            if not hasattr(self.lib, "strategy_set_native_security_feed"):
                raise RuntimeError(
                    "strategy library lacks native request.security feed support; rebuild it")
            for tf, entry in sorted(native_security_feeds.items()):
                feed_path = Path(entry["path"])
                (feed_bars, feed_n, feed_values_sha256,
                 feed_file_sha256, _) = _load_aux_bars_snapshot(
                     feed_path, before_ms=request_feed_before_ms, library=self.lib)
                expected_sha = entry.get("source_file_sha256")
                if expected_sha is not None and expected_sha != feed_file_sha256:
                    raise RuntimeError(
                        "native request.security OHLCV export changed after "
                        f"metadata resolution: {tf}")
                if feed_n <= 0:
                    raise ValueError(
                        f"native request.security OHLCV export for {tf} contains no bars")
                native_feed_arrays.append((str(tf), feed_bars, feed_n))
                native_feed_report[str(tf)] = {
                    "path": str(feed_path.resolve()),
                    "source_file_sha256": feed_file_sha256,
                    "source_values_sha256": feed_values_sha256,
                }
        if probe_requests is not None:
            missing = [name for name in _REQUESTS_EXPORTS if not hasattr(self.lib, name)]
            if missing:
                raise RuntimeError(
                    "strategy library lacks the symbol-data request setters "
                    f"({', '.join(missing)}); rebuild it")
        params = params or {}
        params_json = json.dumps(params).encode()

        state = self.lib.strategy_create(params_json)
        report = ReportC()
        sink = None
        totals = None
        result_ready = False
        try:
            inputs = self.corpus_inputs(params, state)
            if os.environ.get(REPORT_SINK_ENV) == "1":
                sink = _new_harness_report_sink(self.lib, state)
            # Strategy-property overrides (commission/slippage/pyramiding/...)
            # via the per-strategy ``strategy_set_override`` export. Keys and
            # value grammar: codegen emit_top.py set_strategy_override —
            # e.g. commission_type "percent"/"cash_per_order"/"cash_per_contract",
            # commission_value/initial_capital/default_qty_value as decimals,
            # slippage/pyramiding as ints. Applied before any input/run call.
            if strategy_overrides and hasattr(self.lib, "strategy_set_override"):
                for okey, oval in strategy_overrides.items():
                    self.lib.strategy_set_override(
                        state, str(okey).encode(), _strategy_override_text(oval).encode())
            if trace_enabled and hasattr(self.lib, "strategy_set_trace_enabled"):
                self.lib.strategy_set_trace_enabled(state, 1)
            # ABI v4 live-runtime surface (task 6): per-script-bar
            # broker-state hash recording. Off by default, like trace.
            if (broker_state_hash_recording
                    and hasattr(self.lib, "strategy_set_broker_state_hash_recording")):
                self.lib.strategy_set_broker_state_hash_recording(state, 1)
            if trade_start_time_ms is not None and hasattr(self.lib, "strategy_set_trade_start_time"):
                self.lib.strategy_set_trade_start_time(state, _requests_stamp(trade_start_time_ms))
            # Live-runtime tail (ABI v4, spec §3.1): the last bar of this run
            # is a still-forming bar, not the chart's rightmost historical
            # bar. Off unless a horizon is given.
            if realtime_tail_horizon is not None and hasattr(self.lib, "strategy_set_realtime_tail"):
                self.lib.strategy_set_realtime_tail(state, 1, int(realtime_tail_horizon))
            # Live probe tail suppression (ABI v4, spec §3.2): the last bar of
            # this run only runs dispatch_bar()'s pre-on_bar broker steps and
            # returns, so the run's last-bar fills are the settled book's
            # fills against the forming bar and the post-run book is the
            # in-force book. Off unless requested.
            if probe_suppress_tail and hasattr(self.lib, "strategy_set_probe_suppress_tail_logic"):
                self.lib.strategy_set_probe_suppress_tail_logic(state, 1)
            # ABI v4 live-runtime surface: force this run's intrabar path
            # order (see strategy_set_path_order doc in pineforge.h). None
            # (default) leaves the engine on AUTO.
            if path_order is not None and hasattr(self.lib, "strategy_set_path_order"):
                _PATH_ORDER_INT = {"auto": 0, "high": 1, "low": 2}
                self.lib.strategy_set_path_order(
                    state, _PATH_ORDER_INT[str(path_order).lower()])
            # Wire chart TZ before the run so date builtins (hour/minute/
            # dayofweek + the 1-arg function overloads) land on the same
            # wall clock TV used at export time. Empty/None == leave the
            # engine on its UTC fast path. See validator/_runner.py for
            # the upstream pattern this mirrors.
            if chart_timezone and hasattr(self.lib, "strategy_set_chart_timezone"):
                self.lib.strategy_set_chart_timezone(state, str(chart_timezone).encode())
            # Plumb exchange tz / session / fundamental metadata into syminfo
            # (#19). Exchange tz feeds session.ismarket; for real-session
            # instruments the serving layer should ALSO pass it as
            # chart_timezone so the intraday-cap day rollover aligns.
            if syminfo_timezone and hasattr(self.lib, "strategy_set_syminfo_timezone"):
                self.lib.strategy_set_syminfo_timezone(state, str(syminfo_timezone).encode())
            if syminfo_session and hasattr(self.lib, "strategy_set_syminfo_session"):
                self.lib.strategy_set_syminfo_session(state, str(syminfo_session).encode())
            # Instrument class (syminfo.type). Unset keeps the engine's
            # "crypto" default byte-identical; per-symbol datasets pass
            # TV's value ("forex" for OANDA:EURUSD, "stock" for NASDAQ:US_EQ_A).
            if syminfo_type and hasattr(self.lib, "strategy_set_syminfo_type"):
                self.lib.strategy_set_syminfo_type(state, str(syminfo_type).encode())
            if syminfo_strings and hasattr(self.lib, "strategy_set_syminfo_string"):
                for skey, sval in syminfo_strings.items():
                    if sval is None or str(sval) == "":
                        continue
                    self.lib.strategy_set_syminfo_string(
                        state, str(skey).encode(), str(sval).encode())
            if syminfo_metadata and hasattr(self.lib, "strategy_set_syminfo_metadata"):
                for mkey, mval in syminfo_metadata.items():
                    try:
                        self.lib.strategy_set_syminfo_metadata(
                            state, str(mkey).encode(), float(mval))
                    except (TypeError, ValueError):
                        continue
            if report_terminal_quote is not None:
                quote_time, quote_close = report_terminal_quote
                if (isinstance(quote_time, bool) or not isinstance(quote_time, int)
                        or not 0 <= quote_time <= 9007199254740991
                        or not math.isfinite(quote_close) or quote_close <= 0):
                    raise ValueError("report_terminal_quote must be (epoch milliseconds, finite positive close)")
                if not hasattr(self.lib, "strategy_set_syminfo_metadata"):
                    raise RuntimeError("strategy library lacks report-only metadata support; rebuild it")
                self.lib.strategy_set_syminfo_metadata(
                    state, b"report_terminal_quote_time_ms", float(quote_time))
                self.lib.strategy_set_syminfo_metadata(
                    state, b"report_terminal_quote_close", float(quote_close))
            if account_currency_fx_series is not None:
                if not hasattr(self.lib, "strategy_set_account_currency_fx_series"):
                    raise RuntimeError(
                        "strategy library lacks timestamped account-currency FX support; rebuild it")
                fx_timestamps, fx_rates = account_currency_fx_series
                if len(fx_timestamps) != len(fx_rates) or not fx_timestamps:
                    raise ValueError(
                        "account_currency_fx_series requires equal non-empty timestamp/rate arrays")
                fx_timestamps_c = (ctypes.c_int64 * len(fx_timestamps))(
                    *[int(value) for value in fx_timestamps])
                fx_rates_c = (ctypes.c_double * len(fx_rates))(
                    *[float(value) for value in fx_rates])
                rc = self.lib.strategy_set_account_currency_fx_series(
                    state, fx_timestamps_c, fx_rates_c, len(fx_timestamps))
                if rc != 0:
                    raise ValueError(
                        "engine rejected account_currency_fx_series")
            if syminfo_mintick is not None and hasattr(self.lib, "strategy_set_syminfo_mintick"):
                self.lib.strategy_set_syminfo_mintick(state, float(syminfo_mintick))
            if syminfo_pointvalue is not None and hasattr(self.lib, "strategy_set_syminfo_pointvalue"):
                self.lib.strategy_set_syminfo_pointvalue(state, float(syminfo_pointvalue))
            if inputs and not hasattr(self.lib, "strategy_set_input"):
                raise RuntimeError("NEEDS strategy_set_input for supplied Pine inputs")
            if hasattr(self.lib, "strategy_set_input"):
                for key, value in inputs.items():
                    self.lib.strategy_set_input(
                        state,
                        key.encode(),
                        value.encode(),
                    )
            input_tf_b = (input_tf or "").encode()
            script_tf_b = (script_tf or "").encode()
            # Map magnifier_distribution string → enum int (must mirror
            # MagnifierDistribution in include/pineforge/magnifier.hpp and
            # PF_MAGNIFIER_* in include/pineforge/pineforge.h).
            _MAG_DIST_INT = {
                "UNIFORM": 0,
                "COSINE": 1,
                "TRIANGLE": 2,
                "ENDPOINTS": 3,
                "FRONT_LOADED": 4,
                "BACK_LOADED": 5,
                # Volume-weighted is a separate runtime toggle (see
                # strategy_set_magnifier_volume_weighted) but probe inputs
                # often spell it as a distribution; honour both spellings.
                "VOLUME_WEIGHTED": 3,  # falls back to ENDPOINTS for the t-grid
            }
            mag_dist_int = _MAG_DIST_INT.get(
                str(magnifier_distribution or "ENDPOINTS").upper(), 3)
            mag_on = int(self.declares_bar_magnifier if bar_magnifier is None else bool(bar_magnifier))
            mag_samples_int = int(magnifier_samples) if magnifier_samples else 4
            # VOLUME_WEIGHTED toggles a separate runtime knob; flip it
            # whenever the caller asked for that distribution OR set the
            # explicit ``magnifier_volume_weighted`` flag.
            vw_on = bool(magnifier_volume_weighted) or (
                str(magnifier_distribution or "").upper() == "VOLUME_WEIGHTED")
            if mag_on and vw_on and hasattr(self.lib, "strategy_set_magnifier_volume_weighted"):
                self.lib.strategy_set_magnifier_volume_weighted(state, 1)
            if aux_requested:
                # Lent as in the programs: aux_bars lives until the state is freed.
                lend = getattr(
                    self.lib, "strategy_set_aux_security_feed_borrowed_v1", None)
                rc = (lend or self.lib.strategy_set_aux_security_feed)(
                    state, aux_bars, aux_n,
                    str(aux_security_input_tf).encode())
                if rc != 0:
                    detail = ""
                    if hasattr(self.lib, "strategy_get_last_error"):
                        err_ptr = self.lib.strategy_get_last_error(state)
                        if err_ptr:
                            detail = err_ptr.decode("utf-8", "replace")
                    raise _with_run_failure_code(RuntimeError(
                        "engine rejected auxiliary request.security feed"
                        + (f": {detail}" if detail else "")), self.lib, state)
            if finer_requested:
                rc = self.lib.strategy_set_aux_security_finer_feed(
                    state, finer_bars, finer_n,
                    str(aux_security_finer_input_tf).encode())
                if rc != 0:
                    detail = ""
                    if hasattr(self.lib, "strategy_get_last_error"):
                        err_ptr = self.lib.strategy_get_last_error(state)
                        if err_ptr:
                            detail = err_ptr.decode("utf-8", "replace")
                    raise _with_run_failure_code(RuntimeError(
                        "engine rejected second auxiliary request.security feed"
                        + (f": {detail}" if detail else "")), self.lib, state)
            for feed_tf, feed_bars, feed_n in native_feed_arrays:
                rc = self.lib.strategy_set_native_security_feed(
                    state, feed_tf.encode(), feed_bars, feed_n)
                if rc != 0:
                    detail = ""
                    if hasattr(self.lib, "strategy_get_last_error"):
                        err_ptr = self.lib.strategy_get_last_error(state)
                        if err_ptr:
                            detail = err_ptr.decode("utf-8", "replace")
                    raise _with_run_failure_code(RuntimeError(
                        f"engine rejected native request.security feed {feed_tf}"
                        + (f": {detail}" if detail else "")), self.lib, state)
            if probe_requests is not None:
                self._install_probe_requests(state, probe_requests)
            if magnifier_chart is not None:
                self._install_magnifier_chart(state, magnifier_chart)
            set_totals = getattr(self.lib, "strategy_set_trade_totals_fd_v1", None)
            if set_totals is not None:
                totals = tempfile.TemporaryFile("w+b")
                status = set_totals(state, totals.fileno())
                if status != 0:
                    raise RuntimeError(f"engine rejected trade totals file (status {status})")
            t0 = time.perf_counter()
            self.lib.run_backtest_full(
                state, bars, n,
                input_tf_b, script_tf_b,  # empty -> auto-detect input_tf, default script_tf=input_tf
                mag_on, mag_samples_int, mag_dist_int,
                ctypes.byref(report),
            )
            loop_seconds = time.perf_counter() - t0
            if loop_timing is not None:
                loop_timing["engine_loop_seconds"] = loop_seconds
            failure = _run_failure_text(self.lib, state)
            if failure is not None:
                raise _with_run_failure_code(RuntimeError(
                    "pineforge engine rejected run" + (f": {failure}" if failure else "")
                ), self.lib, state)
            if on_report is not None:
                on_report(report)
            if sink is not None:
                sink.verify(self.lib, state, report)
                result = _report_from_sink(
                    report, sink, _harness_sink_equity_count(self.lib, state), totals)
            else:
                result = _report_to_dict(report)
            if hasattr(self.lib, "strategy_initial_capital"):
                result["initial_capital"] = self.lib.strategy_initial_capital(state)
            if totals is not None:
                expected = len(result["trades"]) * _TRADE_TOTAL.size
                actual = os.fstat(totals.fileno()).st_size
                if actual != expected:
                    raise RuntimeError(f"trade totals file has {actual} bytes, expected {expected}")
            incarnation_accessor = getattr(
                self.lib, "strategy_closed_trade_entry_incarnation", None)
            # ABI v4 (task 9): entry_id / exit_id / exit_comment / close_cause
            # are added to the JSON trade dicts ONLY -- never to
            # write_engine_trades_csv's fixed column layout, which the
            # corpus's engine_trades.csv is compared byte-for-byte against
            # (verify_corpus.py). A new CSV column would change that
            # committed byte layout for the flags-off identity task.
            entry_id_accessor = getattr(self.lib, "strategy_closed_trade_entry_id", None)
            exit_id_accessor = getattr(self.lib, "strategy_closed_trade_exit_id", None)
            exit_comment_accessor = getattr(
                self.lib, "strategy_closed_trade_exit_comment", None)
            close_cause_accessor = getattr(
                self.lib, "strategy_closed_trade_close_cause", None)
            # T already owns this metadata, including rows retired by the
            # ledger. Accessors are only meaningful for the array path.
            for i, trade in enumerate(result["trades"] if sink is None else ()):
                if totals is not None:
                    trade["_engine_total"] = _trade_total(totals, i)
                trade["entry_incarnation"] = (
                    int(incarnation_accessor(state, i))
                    if incarnation_accessor is not None else 0
                )
                # Default like entry_incarnation above: an older .so predating
                # these exports still gets the key, just with the same value
                # an unrecognised/absent close would report (empty string /
                # UNKNOWN), so callers need not special-case a missing key.
                if entry_id_accessor is not None:
                    ptr = entry_id_accessor(state, i)
                    trade["entry_id"] = ptr.decode("utf-8", "replace") if ptr else ""
                else:
                    trade["entry_id"] = ""
                if exit_id_accessor is not None:
                    ptr = exit_id_accessor(state, i)
                    trade["exit_id"] = ptr.decode("utf-8", "replace") if ptr else ""
                else:
                    trade["exit_id"] = ""
                if exit_comment_accessor is not None:
                    ptr = exit_comment_accessor(state, i)
                    trade["exit_comment"] = ptr.decode("utf-8", "replace") if ptr else ""
                else:
                    trade["exit_comment"] = ""
                trade["close_cause"] = (
                    int(close_cause_accessor(state, i))
                    if close_cause_accessor is not None else 0
                )
            if dump_book and self.IntentRowV1 is not None:
                last_close = float(bars[n - 1].close) if n else None
                result["pending_orders"] = self.read_pending_orders(state, last_close)
                position = self.read_position_scalars(state)
                if position is not None:
                    result["position"] = position
            if source_feed_sha256 is not None:
                result["source_feed_sha256"] = source_feed_sha256
            if aux_requested:
                result["aux_security_ohlcv_csv"] = str(
                    Path(aux_security_ohlcv_csv).resolve())
                result["aux_security_input_tf"] = str(
                    aux_security_input_tf)
                result["aux_security_source_file_sha256"] = (
                    aux_source_file_sha256 or "")
                result["aux_security_source_feed_sha256"] = (
                    aux_source_feed_sha256 or "")
            if finer_requested:
                result["aux_security_finer_ohlcv_csv"] = str(
                    Path(aux_security_finer_ohlcv_csv).resolve())
                result["aux_security_finer_input_tf"] = str(
                    aux_security_finer_input_tf)
                result["aux_security_finer_source_file_sha256"] = (
                    finer_source_file_sha256 or "")
                result["aux_security_finer_source_feed_sha256"] = (
                    finer_source_feed_sha256 or "")
                if finer_n == 0:
                    result["aux_security_finer_no_rows_before_end"] = True
            if account_currency_fx_day_begins is not None:
                result["account_currency_fx_series"] = account_currency_fx_series
            if native_feed_report:
                result["native_security_feeds"] = native_feed_report
            if probe_requests is not None:
                result["probe_requests"] = probe_requests_provenance(probe_requests)
            if report_terminal_quote is not None:
                result["report_terminal_quote"] = {
                    "time_ms": int(report_terminal_quote[0]),
                    "close": float(report_terminal_quote[1]),
                    "source_file_sha256": report_terminal_quote_source_sha256 or "",
                    "applied": _report_terminal_quote_applied(result, report_terminal_quote,
                                                               script_tf or input_tf or ""),
                }
            diagnostics = {}
            _add_run_warnings(self.lib, state, diagnostics)
            if diagnostics:
                result["diagnostics"] = diagnostics
            # Preserve the exact values sent on this live handle for provenance.
            # Fingerprinting must not reclassify on a fresh strategy instance.
            result["applied_inputs"] = dict(inputs)
            if fingerprint_settings is not None:
                fingerprint_settings.clear()
                with suppress(RuntimeError, ValueError, TypeError):
                    receipt = json.loads(_settings_receipt_bytes(self.lib, state).decode("utf-8"))
                    if isinstance(receipt, dict):
                        fingerprint_settings.update(receipt)
            result_ready = True
            return result
        finally:
            cleanup_ok = False
            try:
                try:
                    self.lib.report_free(ctypes.byref(report))
                finally:
                    self.lib.strategy_free(state)
                cleanup_ok = True
            finally:
                # A successful result owns the file until its consumer
                # finishes. On every failure, native cleanup precedes it.
                if sink is None or not (result_ready and cleanup_ok):
                    try:
                        if sink is not None:
                            sink.close()
                    finally:
                        if totals is not None:
                            totals.close()


def _report_terminal_quote_applied(report: dict, quote: tuple, script_tf: str) -> bool:
    times = report["equity_curve_time_ms"]
    if not (60 < _tf_seconds(script_tf) < 86400
            and report["bar_magnifier_enabled"] and times
            and times[-1] == int(quote[0])):
        return False
    found = False
    for row in report["trades"]:
        if row.get("open_at_end"):
            found = True
            if row["exit_time"] != int(quote[0]):
                return False
    return found


def _with_tail_bar(bars, n: int, tail: tuple):
    """``bars[:n]`` followed by the input bar ``tail`` -- ``(timestamp, open,
    high, low, close, volume)`` -- when it is later than the last of them
    (Strategy.run's ``ohlcv_tail_bar``); the bars unchanged otherwise."""
    tail_ts, tail_o, tail_h, tail_l, tail_c, tail_v = tail
    if n > 0 and int(tail_ts) <= int(bars[n - 1].timestamp):
        return bars, n
    extended = (BarC * (n + 1))()
    if n:
        ctypes.memmove(extended, bars, ctypes.sizeof(BarC) * n)
    extended[n] = BarC(float(tail_o), float(tail_h), float(tail_l), float(tail_c),
                       float(tail_v), int(tail_ts))
    return extended, n + 1


_OHLCV_TIMESTAMP = re.compile(r"[+-]?[0-9]+")
_OHLCV_BAR_DTYPE = [
    ("open", "<f8"), ("high", "<f8"), ("low", "<f8"),
    ("close", "<f8"), ("volume", "<f8"), ("timestamp", "<i8"),
]
_OHLCV_ROW = struct.Struct("5dq")  # one BarC, in this host's byte order
_OHLCV_PIECE_ROWS = 2048
_CSV_PIECE = 64 * 1024
_OHLCV_TIMESTAMP_ERROR = "expected a decimal integer timestamp in the signed 64-bit range"


def _parse_ohlcv_timestamp(cell: str | None) -> int:
    if cell is None or not _OHLCV_TIMESTAMP.fullmatch(cell.strip()):
        raise ValueError(_OHLCV_TIMESTAMP_ERROR)
    stamp = int(cell)
    if not -(2**63) <= stamp < 2**63:
        raise ValueError(_OHLCV_TIMESTAMP_ERROR)
    return stamp


class _OhlcvTimestampError(ValueError):
    pass


def _ohlcv_timestamp_at(cell: str | None, path: Path, line: int) -> int:
    try:
        return _parse_ohlcv_timestamp(cell)
    except ValueError:
        raise _OhlcvTimestampError(
            f"OHLCV CSV {path} line {line}: {_OHLCV_TIMESTAMP_ERROR}, got {cell!r}"
        ) from None


def _ohlcv_dict_rows(stream, path: Path):
    reader = csv.DictReader(stream)
    for row in reader:
        # DictReader may skip a blank record without updating its own count.
        yield row, _ohlcv_timestamp_at(row["timestamp"], path, reader.reader.line_num)


def _numpy_ohlcv(np, stream, *, timestamps_only: bool = False,
                 warn_empty: bool = False):
    """Read selected columns without routing timestamps through a float, in
    arrays of a few thousand rows. The last one is None, with the stream at its
    start again, when csv has to read the file instead."""
    header = next(csv.reader(stream), ())
    names = ("timestamp",) if timestamps_only else tuple(name for name, _ in _OHLCV_BAR_DTYPE)
    cols = tuple(header.index(name) for name in names)
    converters = {cols[-1]: _parse_ohlcv_timestamp}
    dtype = "<i8" if timestamps_only else _OHLCV_BAR_DTYPE
    more = True
    while more:
        rows = None
        try:
            with warnings.catch_warnings():
                # A row limit alone makes NumPy warn of a blank line.
                warnings.filterwarnings("ignore", message="Input line .* contained no data")
                if not warn_empty:
                    warnings.filterwarnings("ignore", message="loadtxt: input contained no data")
                rows = np.loadtxt(stream, delimiter=",", comments=None, quotechar='"', usecols=cols,
                                  dtype=dtype, converters=converters, ndmin=1,
                                  encoding="utf-8", max_rows=_OHLCV_PIECE_ROWS)
        except (ValueError, OverflowError):
            # Replay through csv: NumPy row indices omit blank lines, and csv also
            # handles quoted cells. Report an invalid timestamp's physical line.
            pass
        except TypeError as error:
            # NumPy before 1.23 cannot recognize quoted delimiters.
            if "unexpected keyword argument 'quotechar'" not in str(error):
                raise
        if rows is None:
            stream.seek(0)
        yield rows
        more = rows is not None and len(rows) == _OHLCV_PIECE_ROWS
        warn_empty = False  # only an empty file is worth a warning, not the end


def _ohlcv_timestamp_mask(np, stamps, start_ms, end_ms):
    keep = np.ones(len(stamps), dtype=bool)
    # Comparing int64 arrays with a bound outside int64 can promote to float.
    if ((start_ms is not None and start_ms >= 2**63)
            or (end_ms is not None and end_ms < -(2**63))):
        keep.fill(False)
        return keep
    if start_ms is not None and start_ms > -(2**63):
        keep &= stamps >= start_ms
    if end_ms is not None and end_ms < 2**63 - 1:
        keep &= stamps <= end_ms
    return keep


def _count_csv_rows(file, hasher=None) -> int:
    """Read a CSV file once ahead: how many rows follow its header, or 0 for a
    pipe, which can be read only once. A row is a line that is not blank; line
    ends between quotes make the count too high, never too low."""
    if not file.seekable():
        return 0
    lines, last = 0, b"\n"
    while piece := file.read(_CSV_PIECE):
        if hasher is not None:
            hasher.update(piece)
        found = piece.splitlines()
        lines += len(found) - found.count(b"")
        if found[0] and last not in b"\r\n":
            lines -= 1  # the rest of a line counted with the piece before
        last = piece[-1:]
    file.seek(0)
    return max(lines - 1, 0)


def _read_ohlcv(stream, path: Path, room: int, start_ms, end_ms, *,
                warn_empty: bool = False) -> tuple[ctypes.Array, int, str, bool]:
    """Read an open OHLCV CSV into one BarC[]: the bars inside the inclusive
    bounds, their number, the hash of every row's values, and whether there
    was any row. ``room`` is the number of rows, 0 when it is not known."""
    # NumPy parses the prices in bulk and packs BarC's layout directly. Only
    # the timestamp field uses a Python converter, keeping millisecond values
    # exact in the packed records and in the selection mask.
    try:
        import numpy as _np
    except ImportError:
        _np = None
    bounded = start_ms is not None or end_ms is not None
    size, used, found = ctypes.sizeof(BarC), 0, False
    # Bounds keep an unknown part of the rows, so their array grows as well.
    packed = bytearray(0 if bounded else room * size)
    hasher = _new_source_feed_hasher()
    replay = _np is None
    if _np is not None:
        for rows in _numpy_ohlcv(_np, stream, warn_empty=warn_empty):
            if rows is None:
                hasher, used, found, replay = _new_source_feed_hasher(), 0, False, True
                break
            hasher.update(memoryview(rows))
            found = found or len(rows) > 0
            if bounded:
                rows = rows[_ohlcv_timestamp_mask(_np, rows["timestamp"], start_ms, end_ms)]
            data = rows.tobytes()
            packed[used:used + len(data)] = data
            used += len(data)
    if replay:
        for row, ts in _ohlcv_dict_rows(stream, path):
            parsed = (float(row["open"]), float(row["high"]), float(row["low"]),
                      float(row["close"]), float(row["volume"]), ts)
            _update_source_feed_hash(hasher, parsed)
            found = True
            if start_ms is not None and ts < start_ms:
                continue
            if end_ms is not None and ts > end_ms:
                continue
            packed[used:used + size] = _OHLCV_ROW.pack(*parsed)
            used += size
    del packed[used:]
    count = used // size
    return (BarC * count).from_buffer(packed), count, hasher.hexdigest(), found


def _load_bars(csv_path: Path, *, ohlcv_start_ms: int | None = None,
               ohlcv_end_ms: int | None = None, library=None) -> tuple[ctypes.Array, int, str]:
    """Read OHLCV CSV (timestamp, open, high, low, close, volume) into BarC[].

    When ``ohlcv_start_ms`` is given, drop bars whose timestamp is below
    that bound. Used by probes that pin warmup depth to the user's TV
    chart history (per-probe ``inputs.json::ohlcv_start_ms`` metadata).
    ``ohlcv_end_ms`` symmetrically drops bars whose timestamp is above
    that bound (inclusive keep). The reader in ``library`` is tried first.

    Returns ``(effective_bars, effective_count, source_feed_sha256)``. The hash
    covers every parsed source row before either bound is applied.
    """
    with csv_path.open(newline="", encoding="utf-8") as f:
        read = _read_by_library(library, f, ohlcv_start_ms, ohlcv_end_ms) or _read_ohlcv(
            f, csv_path, _count_csv_rows(f.buffer), ohlcv_start_ms, ohlcv_end_ms,
            warn_empty=True)
    return read[:3]


def _load_aux_bars_snapshot(
        csv_path: Path, *,
        before_ms: int | None = None,
        snapshot: bytes | None = None, library=None) -> tuple[ctypes.Array, int, str, str, bool]:
    """Load auxiliary bars and both identities from one open file.

    The raw SHA and parsed ``BarC`` values must attest the same bytes. Opening
    the path once eliminates the hash-then-reopen window where a replacement
    file could be executed under the previous file's hash.

    ``before_ms`` (Strategy.run's ``request_feed_before_ms``), when given,
    keeps only the rows whose timestamp is before it; no start bound is
    applied. Both identities still cover every row of the file. The last
    result says whether the file held any rows before this cut was applied.
    """
    if snapshot is None and not csv_path.is_file():
        snapshot = csv_path.read_bytes()  # a pipe can be read only once
    file_hasher = hashlib.sha256()
    with (csv_path.open(newline="", encoding="utf-8-sig") if snapshot is None
          else io.TextIOWrapper(io.BytesIO(snapshot), newline="", encoding="utf-8-sig")) as f:
        if not f.buffer.read(1):
            raise ValueError(f"auxiliary request.security OHLCV export is empty: {csv_path}")
        f.buffer.seek(0)
        # ts < before as the inclusive ts <= before - 1, through the mask that
        # keeps an out-of-int64 bound exact.
        last_ms = None if before_ms is None else int(before_ms) - 1
        read = _read_by_library(library, f, None, last_ms, whole=file_hasher)
        if read is None:
            file_hasher = hashlib.sha256()
            read = _read_ohlcv(f, csv_path, _count_csv_rows(f.buffer, file_hasher), None, last_ms)
    return (*read[:3], file_hasher.hexdigest(), read[3])


def _checked_aux_bars(path: Path, before_ms, expected_sha256, *, snapshot=None, library=None):
    bars, count, feed_sha256, file_sha256, _ = _load_aux_bars_snapshot(
        path, before_ms=before_ms, snapshot=snapshot, library=library)
    if expected_sha256 is not None and expected_sha256 != file_sha256:
        raise RuntimeError(
            "auxiliary request.security OHLCV export changed after metadata resolution")
    if count <= 0:
        raise ValueError("auxiliary request.security OHLCV export contains no bars")
    return bars, count, feed_sha256, file_sha256


def _report_to_dict(r: ReportC) -> dict:
    trades = []
    for (opened, closed, entry, left, pnl, pnl_pct, is_long, runup, drawdown, qty, commission,
         entry_bar, exit_bar, open_at_end, entry_commission) in _trade_rows(r.trades, r.trades_len):
        trades.append({
            "entry_time": opened,
            "exit_time": closed,
            "entry_price": entry,
            "exit_price": left,
            "pnl": pnl,
            "pnl_pct": pnl_pct,
            "is_long": bool(is_long),
            "max_runup": runup,
            "max_drawdown": drawdown,
            "qty": qty,
            "commission": commission,
            "entry_commission": entry_commission,
            "entry_bar_index": entry_bar,
            "exit_bar_index": exit_bar,
            # Range-end close of a position still open after the final bar
            # (engine_orders.cpp record_range_end_close_trades). The CSV
            # writer marks the row's exit leg in the trailing
            # ``Engine range-end`` column so the grader can pair it with the
            # tape's own mark (write_engine_trades_csv).
            "open_at_end": bool(open_at_end),
        })
    trace_names: list[str] = []
    for i in range(r.trace_names_len):
        raw = r.trace_names[i]
        trace_names.append(raw.decode() if raw else "")
    trace = []
    for i in range(r.trace_len):
        e = r.trace[i]
        name = trace_names[e.name_id] if 0 <= e.name_id < len(trace_names) else ""
        trace.append({
            "timestamp": int(e.timestamp),
            "bar_index": int(e.bar_index),
            "name": name,
            "value": float(e.value),
        })
    # ABI v4 task 6: per-script-bar broker-state hash, empty unless the run
    # enabled broker_state_hash_recording. Python ints are arbitrary
    # precision, so these round-trip through json.dump exactly (unlike a
    # JS/JSON-Number consumer, which loses precision above 2**53).
    broker_state_hash = [int(r.broker_state_hash[i]) for i in range(r.broker_state_hash_len)]
    # Per-script-bar OPEN timestamps, cheap to carry alongside
    # broker_state_hash so a consumer (e.g. --broker-state-hash's JSON
    # output) can align each hash to a bar without a separate --trace-json
    # / equity-curve dump. equity_curve itself stays out of this dict (see
    # on_report's docstring); recording invariant: when
    # broker_state_hash_recording was on, broker_state_hash_len ==
    # equity_curve_len (both are appended once per dispatched script bar,
    # equity_curve unconditionally and broker_state_hash right after it).
    equity_curve_time_ms = _equity_times(r.equity_curve, r.equity_curve_len)
    return {
        "total_trades": int(r.total_trades),
        "net_profit": float(r.net_profit),
        "largest_win_pct": r.metrics.all.largest_win_pct,
        "largest_loss_pct": r.metrics.all.largest_loss_pct,
        "input_bars_processed": int(r.input_bars_processed),
        "script_bars_processed": int(r.script_bars_processed),
        "magnifier_sub_bars_total": int(r.magnifier_sub_bars_total),
        "magnifier_sample_ticks_total": int(r.magnifier_sample_ticks_total),
        "bar_magnifier_enabled": int(r.bar_magnifier_enabled),
        "trades": trades,
        "trace": trace,
        "trace_names": trace_names,
        "broker_state_hash": broker_state_hash,
        "equity_curve_time_ms": equity_curve_time_ms,
    }


# --- TradingView-compatible CSV writer --------------------------------

def _fmt_time_utc(ms: int) -> str:
    return datetime.fromtimestamp(ms / 1000, tz=timezone.utc).strftime("%Y-%m-%d %H:%M")


def _load_window_ms(csv_path: Path) -> tuple[int, int]:
    """Return first/last bar timestamps from an OHLCV CSV."""
    first: int | None = None
    last: int | None = None
    with csv_path.open(newline="", encoding="utf-8") as f:
        for _, ts in _ohlcv_dict_rows(f, csv_path):
            if first is None:
                first = ts
            last = ts
    if first is None or last is None:
        raise ValueError(f"empty OHLCV CSV: {csv_path}")
    return first, last


def _filter_trades_to_window(trades: list[dict] | _SinkRows,
                             window: tuple[int, int] | None,
                             *, end_exclusive: bool = False) -> list[dict] | _SinkRows:
    """Keep trades whose entry (fill) time lies inside ``window``.

    main() hands it the REPORT window. With a TV tape in use that is
    ``[first TV entry - one feed bar interval, last TV entry]`` — the bound
    trades have always been reported from — and not the wider emit window
    that gates the engine (_tv_entry_emit_window): the signal bar admitted
    ahead of a weekend / session gap places the first entry's order, whose
    fill on TV's first entry bar is reported; a fill on that signal bar
    itself, which TV did not report, lies before the bound on every gap
    tape and stays out; on a gapless feed the signal bar is one interval
    before the first entry and its fills are reported exactly as before.
    A tape whose inputs.json records the chart range TradingView served is cut at
    that range instead (_tv_served_range_ms). An explicit --emit-window-ohlcv /
    reference-feed window reports what it gates."""
    if window is None:
        return trades
    if isinstance(trades, _SinkRows):
        return _SinkRows(trades.sink, trades.tag, trades.decode, window, end_exclusive)
    start_ms, end_ms = window
    if end_exclusive:
        return [
            t for t in trades
            if start_ms <= int(t["entry_time"]) < end_ms
        ]
    return [
        t for t in trades
        if start_ms <= int(t["entry_time"]) <= end_ms
    ]


def _entered_before_tv(trades: list[dict] | _SinkRows, report_start_ms: int) -> int | None:
    """The earliest entry the engine filled before ``report_start_ms`` (TV's
    first entry less one bar interval), or None when it filled none.

    A run whose window opens on TradingView's first computed bar
    (_tv_entry_emit_window) is TradingView's run only while it does what
    TradingView did before its first entry: fill nothing. An entry there is
    one TradingView never had -- a script state that differs from TV's cold
    start (an indicator seeded otherwise, a rule the engine applies
    differently) -- and its position and P&L would carry into the trades
    that are reported, so main() runs such a probe again from the signal
    bar, as before. Reported rows start at ``report_start_ms`` either way."""
    return min((int(t["entry_time"]) for t in trades
                if int(t["entry_time"]) < report_start_ms), default=None)


def _filter_trace_to_window(trace: list[dict] | _SinkRows,
                            window: tuple[int, int] | None) -> list[dict] | _SinkRows:
    if window is None:
        return trace
    if isinstance(trace, _SinkRows):
        return _SinkRows(trace.sink, trace.tag, trace.decode, window)
    start_ms, end_ms = window
    return [
        e for e in trace
        if start_ms <= int(e["timestamp"]) <= end_ms
    ]


def _tv_metrics_path(strategy_dir: Path, meta: dict, tv_path: Path) -> Path:
    """Where the tape's metrics.json lives: ``tv_metrics_json`` from the
    probe's inputs.json when set (relative to ``strategy_dir``), else the
    ``metrics.json`` beside the tape — every producer writes the four files
    (strategy.pine, tv_trades.csv, metrics.json, meta.json) side by side."""
    name = str(meta.get("tv_metrics_json", "")).strip()
    if name:
        return strategy_dir / name
    return tv_path.parent / "metrics.json"


def _metrics_range_provenance(metrics: dict,
                              side: str | None = None) -> tuple[object, str | None]:
    """The tape's range record and its member name, or (None, None).

    The one place that knows how a metrics.json spells that record. The
    older records come first and are handed back as found. The ``range``
    record is handed back with its two sides also under the older records'
    names for them, so a reader takes one spelling whichever the tape has.

    With ``side`` (``requested`` or ``returned``): that side as found, and
    the key path it was read from. A side is ``{"from", "to"}`` in ms UTC
    and means the same in either record. Nothing else of a record is read:
    the runner does not judge coverage."""
    if not isinstance(metrics, dict):
        return None, None
    older = {"requested": "requestedRange", "returned": "returnedRange"}
    for member in ("rangeProvenance", "wsProvenance"):
        provenance = metrics.get(member)
        if isinstance(provenance, dict):
            if side is None:
                return provenance, member
            return provenance.get(older[side]), f"{member}.{older[side]}"
    record = metrics.get("range")
    if isinstance(record, dict):
        if side is None:
            return {**record, **{older[name]: record.get(name) for name in older}}, "range"
        return record.get(side), f"range.{side}"
    return None, None


def _tv_metrics_range_end(metrics: dict) -> tuple[int, str] | None:
    """TradingView's backtest range END from a tape's metrics.json, in ms,
    with the key it was read from: the ``to`` of the deep-backtest window,
    as 00:00 UTC of that date.

    Two spellings carry it. One records the exact requested
    window as ``rangeProvenance.requestedRange.to`` (ms
    UTC), identifying the requested date's
    00:00 UTC boundary; the other (ETH, US_EQ_A 15,
    EURUSD) carries only the date. They agree wherever both exist, and the
    integer is what TradingView actually saw, so it wins. None without a
    range (a hand-made metrics.json, or none)."""
    if not isinstance(metrics, dict):
        return None
    requested, key = _metrics_range_provenance(metrics, "requested")
    if isinstance(requested, dict):
        to_ms = requested.get("to")
        if isinstance(to_ms, int) and not isinstance(to_ms, bool):
            return int(to_ms), f"metrics.json {key}.to"
    to_date = str(metrics.get("to", "") or "").strip()
    if to_date:
        try:
            when = datetime.strptime(to_date, "%Y-%m-%d").replace(tzinfo=timezone.utc)
        except ValueError:
            return None
        return int(when.timestamp() * 1000), "metrics.json to"
    return None


def _tv_metrics_range_end_ms(metrics: dict) -> int | None:
    """The value half of _tv_metrics_range_end."""
    found = _tv_metrics_range_end(metrics)
    return None if found is None else found[0]


def _tv_tape_last_row_ms(tv_path: Path, meta: dict) -> int | None:
    """The latest ``Date and time`` over EVERY row of the tape — entries,
    exits and the row TV writes for a position still open at the range's
    end. None without rows. The fallback bound when metrics.json carries
    no range; see _load_tv_range_end_ms for why it is only a fallback."""
    tz_offset = _tv_tzinfo(meta)
    latest: int | None = None
    with tv_path.open(encoding="utf-8-sig") as f:
        for row in csv.DictReader(f):
            stamp = str(row.get("Date and time", "")).strip()
            if not stamp:
                continue
            ts = _parse_trade_dt(stamp, tz_offset)
            latest = ts if latest is None else max(latest, ts)
    return latest


def _tv_tape_marks_open_rows(strategy_dir: Path, meta: dict) -> bool:
    """True when the tape MARKS a position still open at the range's end:
    any row whose ``Signal`` is ``open`` (case- and space-insensitive).

    Two tape shapes appear in the campaign's tapes, and they print the range-end
    position differently. One shape (286 of the 305 ETH
    tapes; no marker in metrics.json beyond ``tapeChannel``) reports it as
    an ordinary closed trade — exit row on the last bar at its close, EMPTY
    Signal, counted in closedTrades — which is the shape the engine's
    ``open_at_end`` row emulates. The other shape (the
    grid-bot probes among them, with open lots at the range end;
    metrics.json without ``tapeChannel``) writes the
    same row with Signal "Open". TV nets commission on BOTH legs of that row
    exactly as it does on a close (synthetic XLM book: qty 0.1,
    entry 102.61, mark 166.39, 0.1% per leg: 6.378 - 0.0269 = 6.3511
    -> 6.35 at cents), so per-lot P&L is not the difference; the difference is
    only how the tape spells the row. Both shapes are measured the same
    way (_apply_range_end_regime); the marker is read for the run's log
    line, because the grader's pairing of the engine's marked rows
    (write_engine_trades_csv) with the tape's is what makes a marked tape
    grade as an unmarked one does. Read once per run; False without a
    tape or with a tape of no rows."""
    tv_name = str(meta.get("tv_trades_csv", "tv_trades.csv"))
    tv_path = strategy_dir / tv_name
    if not tv_path.exists():
        return False
    with tv_path.open(encoding="utf-8-sig") as f:
        for row in csv.DictReader(f):
            if str(row.get("Signal") or "").strip().lower() == "open":
                return True
    return False


def _tv_tape_range_record(strategy_dir: Path, meta: dict) -> dict | None:
    """The range record from the tape's metrics, if there is one."""
    tv_path = strategy_dir / str(meta.get("tv_trades_csv", "tv_trades.csv"))
    metrics_path = _tv_metrics_path(strategy_dir, meta, tv_path)
    if not metrics_path.is_file():
        return None
    try:
        with metrics_path.open(encoding="utf-8") as f:
            metrics = json.load(f)
    except (OSError, ValueError):
        return None
    record, _ = _metrics_range_provenance(metrics)
    return record if isinstance(record, dict) else None


def _tv_tape_has_exclusive_range_end(strategy_dir: Path, meta: dict) -> bool:
    """A range record with ``openTradeNumbers`` uses a half-open end."""
    record = _tv_tape_range_record(strategy_dir, meta)
    return record is not None and "openTradeNumbers" in record


def _tv_tape_has_range_end_rows(strategy_dir: Path, meta: dict) -> bool:
    """Whether the tape has a row for a position still open at the range's
    end, as the tape's own range metadata says: a list ``openTradeNumbers``
    names its marked rows (an empty list or null: none). Without that list
    the ``rangeMode`` says it. A ``trimmed-chart-window`` tape writes none:
    it is cut from a computation that ran past the range's end and keeps
    only the trades inside the range, so a position still open at the end
    closed after it and its trade is cut. A ``computation-chart-window``
    tape was computed up to the range's end and prints that position as its
    range-end row, as a tape without either field does."""
    record = _tv_tape_range_record(strategy_dir, meta)
    if record is None:
        return True
    if "openTradeNumbers" in record:
        marked = record["openTradeNumbers"]
        return isinstance(marked, list) and len(marked) > 0
    return record.get("rangeMode") != "trimmed-chart-window"


# The source _load_tv_range_end names when only a trade row gives the end.
_TAPE_LAST_ROW_SOURCE = "the tape's last row (metrics.json carries no range)"


def _load_tv_range_end(strategy_dir: Path, meta: dict) -> tuple[int, str] | None:
    """The END of TradingView's backtest range, ``to`` (00:00 UTC of that
    date), with where it was read from. _apply_range_end_regime uses ``to``
    as the inclusive feed bound unless the tape records ``openTradeNumbers``,
    in which case it uses ``to - 1``. The last fallback, a trade row's
    stamp, stays inclusive because it names a bar the tape used.

    Applied to every tape graded through its TV window
    (_apply_range_end_regime), whichever way the tape spells its range-end
    row.

    The returned end can equal the requested end under either convention,
    so that equality does not say whether the bar opening at that end is
    included.

    This bounds the feed the engine measures. The engine books a position
    still open after its FINAL bar as TradingView's range-end close
    (record_range_end_close_trades, engine_orders.cpp), so that final bar
    must be TV's last bar, not the feed's: a synthetic ETH feed continuing
    to a later session could end at 2200.00 rather than 2000.00;
    that is a different bar and a 10% price difference, and would fail
    exit/pnl against TV's Open row (review finding on the first cut of this
    change, 2026-09-02).

    The bound is the RANGE end, never the tape's last trade row. A first
    cut bounded the feed at the tape's latest stamp, and the full-population
    gate found a regression on a
    third-party ETH 15-minute strategy: cutting at its last closed trade
    removed a later entry. If the last close is inside a daily bar, the
    feed was cut mid-day, and the strategy gates entries on
    request.security(.., "D", close / ta.ema(close, 50), lookahead_on) —
    under the historical lookahead projection every chart bar in that day reads
    the daily bar's FINAL value. A synthetic partial day can give
    d_close 2000.00 < d_ema 2001.00 and no long; the complete day can
    instead give 2010.00 > 2002.00, admitting the entry that a full
    daily projection should see. Any probe with a lookahead_on HTF projection and a
    closed last trade inside the final HTF period is exposed the same way,
    and the four other near-range-end closed probes in that shard were
    byte-identical either way. Trades
    ENTERED after TV's last entry are still dropped by
    _filter_trades_to_window, unless inputs.json records the chart range
    TradingView served and they entered before its requested end edge
    (_tv_served_range_ms);
    the range end only decides which bars the
    strategy computes on and where a position still open at the end is
    marked.

    Source: the tape's metrics.json (_tv_metrics_path) —
    ``rangeProvenance.requestedRange.to`` (ms) when present, else ``to``
    (YYYY-MM-DD, UTC midnight). If metrics.json provides no end, use
    ``tv_served_range_ms.to`` from inputs.json. With neither end, the latest
    trade-list row (_tv_tape_last_row_ms) is the fallback.
    It is exact when that row marks the range end and can be early otherwise.
    None without a trade list, or when it has no rows and neither range is known."""
    tv_name = str(meta.get("tv_trades_csv", "tv_trades.csv"))
    tv_path = strategy_dir / tv_name
    if not tv_path.exists():
        return None
    metrics_path = _tv_metrics_path(strategy_dir, meta, tv_path)
    if metrics_path.is_file():
        try:
            with metrics_path.open(encoding="utf-8") as f:
                metrics = json.load(f)
        except (OSError, ValueError):
            metrics = None
        found = _tv_metrics_range_end(metrics)
        if found is not None:
            return found
    try:
        served_range = _tv_served_range_ms(meta)
    except ValueError:
        served_range = None
    if served_range is not None:
        return served_range[1], "inputs.json tv_served_range_ms.to (metrics.json carries no range)"
    last_row_ms = _tv_tape_last_row_ms(tv_path, meta)
    if last_row_ms is None:
        return None
    return last_row_ms, _TAPE_LAST_ROW_SOURCE


def _load_tv_range_end_ms(strategy_dir: Path, meta: dict) -> int | None:
    """The value half of _load_tv_range_end."""
    found = _load_tv_range_end(strategy_dir, meta)
    return None if found is None else found[0]


def _fmt_utc_ms(ms: int) -> str:
    return datetime.fromtimestamp(ms / 1000.0, tz=timezone.utc).strftime("%Y-%m-%d %H:%M UTC")


def _apply_range_end_regime(strategy_dir: Path, meta: dict, run_kwargs: dict) -> str:
    """End the measurement where TradingView's range ends: apply the feed
    bound (``run_kwargs["ohlcv_end_ms"]``) and return the one line main()
    logs. One regime for every tape (v5, 2026-09-03):

      -> keep a case's explicit ``ohlcv_end_ms``. Otherwise bound the feed
         at TradingView's range end (_load_tv_range_end: metrics.json
         ``rangeProvenance.requestedRange.to`` / ``to`` as 00:00 UTC,
         then inputs.json ``tv_served_range_ms.to``, then the last row of
         the trade list). A range record with ``openTradeNumbers`` uses
         [from, to); the other tapes keep the bar that opens at ``to``.
         WRITE the range-end close rows, each marked in the
         CSV's ``Engine range-end`` column (write_engine_trades_csv), unless
         the tape's range metadata says it has no such row
         (_tv_tape_has_range_end_rows). With no range and no rows, leave
         the feed as given.

    The tape's spelling of that row no longer picks a regime. The
    reference tape prints the range-end position as an ordinary
    closed trade (empty Signal, counted in closedTrades — the shape the
    engine's ``open_at_end`` row emulates); the date-only tape prints the
    same row with Signal "Open" (227 of the 396 reference ETH tapes). Under
    v4 a marked tape was measured as the baseline had measured it — feed
    unbounded three days past the range, the engine's marks withheld —
    because the canonical grader paired the baseline's post-range closes
    with TV's Open rows on entry time and counted the marks' cent rounding
    against pnlP90 (round 3, 2026-09-02). The grader now pairs the engine's
    marked rows with the tape's Open rows lot for lot, gates neither exit
    nor pnl on the pair and keeps both sides out of every aggregate
    (scripts/verify_corpus.py pair_range_end_marks), so the bounded run
    grades a marked tape the way it grades an unmarked one: the
    open lots of the grid-bot probes pair exactly (the XLM probe's
    marks agree with TV to the cent except for a FIFO lot-size split)
    and single-open-row probes A / B (one Open row each) grade 100% at every
    p90 = 0 (open-position comparison, 2026-09-02).

    Only called with a TV tape window in use; an explicit
    --emit-window-ohlcv / --no-trim-output run measures the feed it was
    given and writes every row."""
    marked = _tv_tape_marks_open_rows(strategy_dir, meta)
    spelling = ("tape marks its open rows (Signal 'Open')" if marked
                else "tape unmarked (channel-v1 shape)")
    rows = ("range-end close rows written, marked in the "
            f"'{ENGINE_RANGE_END_COLUMN}' column for the grader to pair")
    if run_kwargs.get("ohlcv_end_ms") is not None:
        return (
            f"{spelling} -> range-end regime: the probe's own ohlcv_end_ms "
            f"{_fmt_utc_ms(int(run_kwargs['ohlcv_end_ms']))} kept as the feed "
            f"bound, {rows}")
    found = _load_tv_range_end(strategy_dir, meta)
    if found is None:
        return (
            f"{spelling}, no range in metrics.json and no tape rows -> feed "
            f"unbounded, {rows}")
    range_end_ms, source = found
    run_kwargs["ohlcv_end_ms"] = range_end_ms
    if (source != _TAPE_LAST_ROW_SOURCE
            and _tv_tape_has_exclusive_range_end(strategy_dir, meta)):
        run_kwargs["ohlcv_end_ms"] = range_end_ms - 1
    return (
        f"{spelling} -> range-end regime: feed bounded at TV's range end "
        f"{_fmt_utc_ms(range_end_ms)} ({source}), {rows}")


def _trim_ohlcv_csv(ohlcv_path: Path, start_ms: int | None, end_ms: int | None) -> Path | None:
    """Write a copy of ``ohlcv_path`` holding only the bars inside
    ``[start_ms, end_ms]`` (either bound optional, both inclusive) to a
    temporary file and return its path; None when neither bound is set.
    The ctypes runner applies the same bounds in _load_bars; the container
    runner needs an already-trimmed CSV (M8 — feed the same trimmed feed
    downstream). The caller unlinks the file."""
    if start_ms is None and end_ms is None:
        return None
    out = None
    try:
        with ohlcv_path.open(newline="", encoding="utf-8") as fin, \
                tempfile.NamedTemporaryFile(mode="w", newline="", suffix=".csv",
                                            prefix="pf_ohlcv_", delete=False) as fout:
            out = Path(fout.name)
            r = csv.DictReader(fin)
            w = csv.DictWriter(fout, fieldnames=r.fieldnames)
            w.writeheader()
            for row in r:
                ts = _ohlcv_timestamp_at(row["timestamp"], ohlcv_path, r.reader.line_num)
                if start_ms is not None and ts < int(start_ms):
                    continue
                if end_ms is not None and ts > int(end_ms):
                    continue
                w.writerow(row)
    except BaseException:
        if out is not None:
            with suppress(OSError):
                out.unlink()
        raise
    return out


def format_trade_qty(qty: float) -> str:
    """Lot-faithful quantity text for the TV-alignable export.

    The previous ``f"{qty:g}"`` kept only 6 significant digits, so any
    quantity with more digits than that was silently rewritten on the way
    out: a synthetic OANDA:EURUSD lot of 654321.12 units (0.01 lot
    step) prints as ``654321``, 654321.78 as ``654322`` (rounded UP),
    54321.12 as ``54321.1``, and 1e6 as ``1e+06``. The ledger held
    the exact value; only the CSV lied, which put a spurious 0.01-0.5 unit
    "qty miss" on 1933/2708 entries of the EURUSD all-in probe and on
    other third-party entries while the fills themselves were exact.

    Eight decimals cover every lot step in use (1 share, 0.01 unit, 0.0001
    contract, satoshi-scale 1e-8) and absorb binary noise from
    floor(q/step)*step (0.30000000000000004 -> ``0.3``); trailing zeros are
    trimmed the way TradingView prints its ``Size (qty)`` column, so every
    value the old formatter rendered faithfully renders byte-identically.
    """
    if not math.isfinite(qty):
        return f"{qty:g}"
    text = f"{qty:.8f}".rstrip("0").rstrip(".")
    if text in ("", "-0", "-"):
        return "0"
    return text


# The trailing column of engine_trades.csv. Its value on the EXIT row of a
# trade the engine booked as its range-end close (``open_at_end``:
# engine_orders.cpp record_range_end_close_trades) is
# ENGINE_RANGE_END_OPEN; every other cell is empty. The grader
# (scripts/verify_corpus.py ENGINE_RANGE_END_COLUMN) pairs such a row with
# the tape's own mark of the same lot — the date-only tape's Signal "Open".
ENGINE_RANGE_END_COLUMN = "Engine range-end"
ENGINE_RANGE_END_OPEN = "open"
_ENGINE_TRADES_HEADER = [
    "Trade #", "Type", "Date and time", "Price", "Qty",
    "Net PnL", "Net PnL %",
    "Favorable excursion USD", "Adverse excursion USD",
    "Cumulative PnL", "Engine entry incarnation",
    ENGINE_RANGE_END_COLUMN,
]
# How many bits TradingView's own trade list keeps of each number.
_TV_NUMBER_BITS = {
    "Price": 32,
    "Qty": 64,
    "Net PnL": 32,
    "Net PnL %": 32,
    "Favorable excursion USD": 32,
    "Adverse excursion USD": 32,
    "Cumulative PnL": 32,
}
_TV_PERCENT_HEADER = [
    "Trade #", "Favorable excursion %", "Adverse excursion %", "Cumulative PnL %",
]
_TRADE_REASONS_HEADER = [
    "Trade #", "entry_id", "exit_id", "exit_comment", "close_cause",
]
_TRADE_REASON_FIELDS = ("entry_id", "exit_id", "exit_comment", "close_cause")


def _missing_trade_reason_fields(trades) -> list[str]:
    for trade in trades:
        missing = [field for field in _TRADE_REASON_FIELDS if field not in trade]
        if missing:
            return missing
    return []


def write_trade_reasons_csv(trades, path: Path) -> None:
    """Write one reason row for each trade in the engine CSV input order."""
    missing = _missing_trade_reason_fields(trades)
    if missing:
        raise RuntimeError(
            "error: --trade-reasons-csv requires report fields: "
            + ", ".join(missing))
    with path.open("w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(_TRADE_REASONS_HEADER)
        for n, trade in enumerate(trades, 1):
            w.writerow([n] + [trade[field] for field in _TRADE_REASON_FIELDS])


def _tv_number(value: float, bits: int) -> str:
    """Write a number the way TradingView's trade list does.

    It keeps 32 or 64 bits and has the fewest digits that read back as the
    same float, without an exponent. A number that is missing, or too large
    for its bits, is an empty cell.
    """
    if bits == 32:
        value = ctypes.c_float(value).value
    if not math.isfinite(value):
        return ""
    if value == 0:
        return "0"  # also for a negative zero
    text = repr(float(value))
    if bits == 32:
        # Nine digits always identify a 32-bit float, and six or fewer
        # come back from one unchanged.
        for digits in range(6, 10):
            text = f"{value:.{digits}g}"
            if ctypes.c_float(float(text)).value == value:
                break
    return format(Decimal(text).normalize(), "f")


class _PercentBases(NamedTuple):
    initial_capital: float
    pointvalue: float
    fx: float
    fx_series: tuple | None

    def entry_values(self, trades):
        """The converted entry value of each trade of a block, nan where nothing tells it."""
        # closed_trade_return_percent divides by the converted entry value
        # plus the entry fee. Only the former bought the position.
        values = [
            math.nan if not trade["entry_price"] or not trade["qty"]
            else trade["pnl"] / trade["pnl_pct"] * 100
            - (trade["entry_commission"] if "entry_commission" in trade else 0.0)
            if trade["pnl_pct"]
            else self.flat_entry_value(trade) if trade["pnl"] == 0 else math.nan
            for trade in trades]
        return [value if 0 < value < math.inf else -value if -math.inf < value < 0 else math.nan
                for value in values]

    def flat_entry_value(self, trade):
        # At break-even the return tells us nothing about the rate.
        rate = self.fx
        if self.fx_series is not None:
            times, rates = self.fx_series
            i = bisect_right(times, trade["entry_time"])
            rate = rates[i - 1] if i else 1.0
        return trade["entry_price"] * trade["qty"] * self.pointvalue * rate


def _engine_trade_texts(numbered, bases):
    """Three lists of trade sides and one row of percentages per trade, newest first."""
    numbers, trades, totals = zip(*reversed(numbered))

    def column(key):
        return [float(trade[key]) for trade in trades]

    # The price stands here twice, for the exit row and for the entry row.
    versions = zip(*(_trade_cells(name, values) for name, values in (
        ("Price", column("exit_price")), ("Price", column("entry_price")),
        ("Qty", column("qty")), ("Net PnL", column("pnl")), ("Net PnL %", column("pnl_pct")),
        ("Favorable excursion USD", column("max_runup")),
        # TV convention: adverse excursion is negative (or zero).
        ("Adverse excursion USD", [-value or 0.0 for value in column("max_drawdown")]),
        ("Cumulative PnL", list(map(float, totals))),
    )))
    # The rest is the same in every version: what stands before, between and behind the numbers.
    before, between, behind = [], [], []
    closings = _utc_minutes([trade["exit_time"] for trade in trades])
    openings = _utc_minutes([trade["entry_time"] for trade in trades])
    for number, trade, closed, opened in zip(numbers, trades, closings, openings):
        direction = "long" if trade["is_long"] else "short"
        mark = ENGINE_RANGE_END_OPEN if trade.get("open_at_end") else ""
        incarnation = max(0, int(trade.get("entry_incarnation", 0))) or ""
        before.append(f"{number},Exit {direction},{closed},")
        between.append(f",,{mark}\r\n{number},Entry {direction},{opened},")
        behind.append(f",{incarnation},\r\n")
    texts = ["".join([
        f"{first}{exit_price},{cells}{middle}{entry_price},{cells}{last}"
        for first, exit_price, cells, middle, entry_price, last in zip(
            before, exit_prices, map(",".join, zip(*others)), between, entry_prices, behind)])
        for exit_prices, entry_prices, *others in versions]
    entries = bases.entry_values(trades)
    favorable = _tv_numbers([t["max_runup"] / v * 100 for t, v in zip(trades, entries)], 32)
    adverse = _tv_numbers([-t["max_drawdown"] / v * 100 for t, v in zip(trades, entries)], 32)
    cumulative = (_tv_numbers([total / bases.initial_capital * 100 for total in totals], 32)
                  if math.isfinite(bases.initial_capital) else [""] * len(trades))
    texts.append("".join([f"{n},{up},{down},{net}\r\n"
                          for n, up, down, net in zip(numbers, favorable, adverse, cumulative)]))
    return texts


def _numbered_trades(trades):
    # Running profit deducts opening fees even for units that are still open.
    # Older libraries supply only the individual profits, so sum the listed rows.
    running = 0.0
    for number, trade in enumerate(trades, 1):
        if "_engine_total" in trade:
            running = trade["_engine_total"]
        else:
            running += trade["pnl"]
        yield number, trade, running


def _trade_csv_paths(path: Path) -> list[Path]:
    """Keep the comparison files beside their list, including renamed lists."""
    return [path, *(path.with_name(f"{path.stem}{name}.csv")
                    for name in ("_full", "_tv_digits", "_tv_percent"))]


def _tv_figures_path(path: Path) -> Path:
    return path.with_name(f"{path.stem}_tv_figures.json")


def _write_tv_figures(path, report):
    def rounded(value):
        if value is None or not math.isfinite(value):
            return None
        # Round the reported decimal, including an exact 5 in place thirteen.
        with localcontext() as context:
            context.rounding = ROUND_HALF_UP
            return format(Decimal(str(value)), ".12f")

    figures = {key: rounded(report.get(key)) for key in ("largest_win_pct", "largest_loss_pct")}
    _tv_figures_path(path).write_text(json.dumps(figures) + "\n", encoding="utf-8")


@contextmanager
def _trade_csv_files(path):
    with ExitStack() as files:
        streams = [files.enter_context(each.open("w", newline=""))
                   for each in _trade_csv_paths(path)]
        for stream in streams[:-1]:
            csv.writer(stream).writerow(_ENGINE_TRADES_HEADER)
        csv.writer(streams[-1]).writerow(_TV_PERCENT_HEADER)
        yield streams


def _write_sink_engine_trades_csv(trades, path, bases):
    """Fold forward, then emit formatted trade pairs backward in O(1) RAM.

    Store the *formatted* cumulative PnL of each kept trade. Subtracting PnL
    while walking backward would change floating-point rounding. The fixed
    width offset/length index and CSV pairs live only in temporary files.
    Exhausting the verified reader and staging every row precedes opening
    the destination, so a corrupt/truncated sink cannot publish a CSV.
    """
    # For each block of trades one offset, then where each file's text ends.
    index_record = struct.Struct("<5Q")
    with tempfile.TemporaryFile("w+b") as rows, tempfile.TemporaryFile("w+b") as offsets:
        count = 0
        for block in _trade_blocks(_numbered_trades(trades)):
            start, end, ends = rows.tell(), 0, []
            for version in _engine_trade_texts(block, bases):
                rows.write(version.encode("ascii"))
                end += len(version)
                ends.append(end)
            offsets.write(index_record.pack(start, *ends))
            count += 1
        rows.flush()
        offsets.flush()
        with _trade_csv_files(path) as streams:
            # The last block holds the newest trades.
            for index in range(count - 1, -1, -1):
                offsets.seek(index * index_record.size)
                offset, *ends = index_record.unpack(offsets.read(index_record.size))
                rows.seek(offset)
                versions = rows.read(ends[-1]).decode("ascii")
                for stream, start, end in zip(streams, (0, *ends), ends):
                    stream.write(versions[start:end])


def write_engine_trades_csv(trades: list[dict] | _SinkRows, path: Path, *,
                            initial_capital=None, pointvalue=1.0, fx=1.0, fx_series=None) -> None:
    """Emit one row per trade *side* (exit then entry) in reverse-chronological
    order — byte-for-byte alignable with TradingView's `trades.csv` export.

    Two lists with the same rows and columns go beside it: ``<name>_full.csv``
    with the report's full digits, and ``<name>_tv_digits.csv`` with the digits
    TradingView's own list shows (_tv_number). The running profit is added in
    full and rounded once, when it is written. ``<name>_tv_percent.csv``
    gives the two excursions and the running profit as percentages, once per trade.

    Excursion columns use TradingView's export convention: favorable excursion
    is a non-negative total-USD run-up, adverse excursion is emitted as a
    NEGATIVE total-USD drawdown (synthetic example: -250.00). The engine ABI's
    `max_drawdown` stays positive — that mirrors Pine's
    `strategy.*trades.max_drawdown` accessors — so the sign flip happens only
    here, in the CSV export.

    A trade flagged ``open_at_end`` (the engine's range-end close of a
    position still open after the final bar) is written like any other
    trade — TradingView's reference tape reports that position as an
    ordinary closed trade whose exit row is the last bar at its close with
    an EMPTY Signal (synthetic NYSE:US_EQ_B daily example: Exit short @ 26.00),
    so the row must look like every other exit for the verifier to pair
    it — with one addition: its exit row says so in the trailing
    ``Engine range-end`` column (ENGINE_RANGE_END_OPEN, "open"), the
    engine's counterpart of the date-only tape's Signal "Open". The grader
    pairs the two marks of one lot and gates neither exit nor pnl on them
    (verify_corpus.py pair_range_end_marks); every other cell of the column
    is empty, and readers keyed by column name (verify_corpus.parse_trades,
    the lab's loaders) are untouched by it. The registry's projection of
    this CSV (campaign lib-results.mjs parseEngineTrades / airflow
    registry.py parse_engine_trades) pins the header and the field count:
    both parsers accept this 12-column header and the 11-column one
    engines before it wrote, project the cell as ``rangeEnd`` (blank ->
    null, "open" -> "open") and reject any other spelling, so the column
    is a bump of that contract on both sides, not a free addition."""
    capital = float(initial_capital or 0)
    bases = _PercentBases(capital if capital > 0 and math.isfinite(capital) else math.nan,
                          pointvalue, fx, fx_series)
    if isinstance(trades, _SinkRows):
        _write_sink_engine_trades_csv(trades, path, bases)
        return
    numbered = list(_numbered_trades(trades))
    with _trade_csv_files(path) as streams:
        # The last block holds the newest trades.
        for end in range(len(numbered), 0, -_TRADES_IN_A_BLOCK):
            block = numbered[max(0, end - _TRADES_IN_A_BLOCK):end]
            for stream, version in zip(streams, _engine_trade_texts(block, bases)):
                stream.write(version)



def _tv_tzinfo(meta: dict):
    """Resolve the TV export tz to a tzinfo. Fixed aliases (utc/utc_plus_8/
    asia_taipei) OR any IANA name (DST-aware, e.g. America/New_York) so the
    emit-window for a DST-bearing exchange is computed correctly."""
    from datetime import timedelta
    name = str(meta.get("tv_trades_csv_tz", "")).strip()
    low = name.lower()
    fixed = {"utc_plus_8": 8, "asia_taipei": 8, "utc": 0}
    if low in fixed:
        return timezone(timedelta(hours=fixed[low]))
    if "/" in name:
        try:
            from zoneinfo import ZoneInfo
            return ZoneInfo(name)
        except Exception:
            pass
    return timezone(timedelta(hours=8))


def _parse_trade_dt(s: str, tz) -> int:
    return int(datetime.strptime(s, "%Y-%m-%d %H:%M").replace(tzinfo=tz).timestamp() * 1000)


def _load_tv_entry_span(strategy_dir: Path, meta: dict) -> tuple[int, int] | None:
    """TradingView's first and last entry time (UTC ms) on the tape named by
    ``meta["tv_trades_csv"]`` (tv_trades.csv by default; rows stamped in
    ``tv_trades_csv_tz``, _tv_tzinfo). None without a tape or without an
    Entry row — the emit window then falls back to the reference feed's
    span, as it always has."""
    tv_name = str(meta.get("tv_trades_csv", "tv_trades.csv"))
    tv_path = strategy_dir / tv_name
    if not tv_path.exists():
        return None
    tz_offset = _tv_tzinfo(meta)
    entries: list[int] = []
    with tv_path.open(encoding="utf-8-sig") as f:
        reader = csv.DictReader(f)
        for row in reader:
            if str(row.get("Type", "")).startswith("Entry"):
                entries.append(_parse_trade_dt(row["Date and time"], tz_offset))
    if not entries:
        return None
    return min(entries), max(entries)


def _tv_served_range_ms(meta: dict) -> tuple[int, int] | None:
    """The chart range TradingView served for the tape, in UTC epoch
    ms: inputs.json ``tv_served_range_ms`` (``{"from", "to"}``), the record
    the grader reads under the same rule (scripts/verify_corpus.py
    _tv_served_range_ms). None when none is recorded.

    With a TV tape in use, main() writes every engine trade that entered
    from this range's start through its last included bar, so the
    grader can count one TradingView never had there, before TV's first entry
    or after its last. Without the record, trades are written from TV's first
    entry less one bar interval through its last entry (_tv_entry_emit_window),
    as before. The range start can widen the engine's gate; the re-run from
    the signal bar does not read it.
    Its ``to`` bounds the feed when neither an explicit bound nor a metrics
    end applies.
    Request feeds keep rows before ``from``. Their exclusive cutoff is
    ``to`` for a half-open range or ``to`` plus the chart interval for an
    inclusive range, when that interval is known. The chart feed keeps
    its own bound (_apply_range_end_regime).
    A malformed record raises ValueError, and main() refuses the run."""
    if "tv_served_range_ms" not in meta:
        return None
    span = meta["tv_served_range_ms"]
    if isinstance(span, dict):
        lo, hi = span.get("from"), span.get("to")
        if type(lo) is int and type(hi) is int and lo <= hi:
            return lo, hi
    raise ValueError("tv_served_range_ms requires integer from <= to "
                     f"in UTC milliseconds; got {span!r}")


def _feed_timestamps(csv_path: Path, *, ohlcv_start_ms: int | None = None,
                     ohlcv_end_ms: int | None = None) -> list[int]:
    """The chart feed's bar timestamps as the engine will see them: the CSV's
    rows inside ``[ohlcv_start_ms, ohlcv_end_ms]`` (either bound optional,
    both inclusive) in file order — the selection _load_bars makes for the
    ctypes runner and _trim_ohlcv_csv for the container."""
    try:
        import numpy as _np
    except ImportError:
        _np = None
    start_ms = int(ohlcv_start_ms) if ohlcv_start_ms is not None else None
    end_ms = int(ohlcv_end_ms) if ohlcv_end_ms is not None else None
    out: list[int] = []
    with csv_path.open(newline="", encoding="utf-8") as f:
        if _np is not None:
            # _load_bars already warns about an empty feed for the run.
            for ts in _numpy_ohlcv(_np, f, timestamps_only=True):
                if ts is None:
                    out.clear()
                    break
                out.extend(ts[_ohlcv_timestamp_mask(_np, ts, start_ms, end_ms)].tolist())
            else:
                return out

        for _, ts_row in _ohlcv_dict_rows(f, csv_path):
            if start_ms is not None and ts_row < start_ms:
                continue
            if end_ms is not None and ts_row > end_ms:
                continue
            out.append(ts_row)
    return out


def _tv_first_bar(strategy_dir: Path, meta: dict) -> tuple[int, str] | None:
    """TradingView's first computed chart bar for the tape (UTC ms), with
    where it was read: metrics.json ``rangeProvenance.returnedRange.from``,
    or the same field of the other provenance record that
    _metrics_range_provenance reads. The ``range`` record carries the same
    bar as ``range.returned.from``.

    TradingView's deep backtest in a recorded reference run computes the
    script from the first chart bar at or after the requested ``from`` and
    from no earlier bar, and records that bar's open as
    ``returnedRange.from``. Pinned by recorded reference tapes
    (tests/fixtures/run_harness_window): a script reads bar_index 0 on it
    (diagnostic probes on BINANCE:ETHUSDT.P 15,
    OANDA:EURUSD / OANDA:XAUUSD / CME_MINI:ES1! 15 at UTC midnight;
    NYSE:US_EQ_B 15 and NSE:NIFTY 15 at their session opens;
    BINANCE:BTCUSDT 1D and OANDA:XAUUSD 1D at their daily stamps -- each
    equal to its returnedRange.from), and a command on a bar before it never
    runs: a stop, a limit and two market entries placed before the first bar
    yield no trade (the controls exercise each order kind).

    None for a tape without it: the date-only reference records no returned range
    (and its deep backtest computes bars before ``from``: an entry filled
    one bar before the range start is exported), a hand-made metrics.json,
    or none."""
    tv_name = str(meta.get("tv_trades_csv", "tv_trades.csv"))
    tv_path = strategy_dir / tv_name
    metrics_path = _tv_metrics_path(strategy_dir, meta, tv_path)
    if not metrics_path.is_file():
        return None
    try:
        with metrics_path.open(encoding="utf-8") as f:
            metrics = json.load(f)
    except (OSError, ValueError):
        return None
    returned, key = _metrics_range_provenance(metrics, "returned")
    first = returned.get("from") if isinstance(returned, dict) else None
    if isinstance(first, bool) or not isinstance(first, int):
        return None
    return int(first), f"metrics.json {key}.from"


def _tv_display_start(strategy_dir: Path, meta: dict,
                      served_range: tuple[int, int] | None) -> int | None:
    """The list starts at midnight UTC, independently of the first calculation."""
    record = _tv_tape_range_record(strategy_dir, meta) or {}
    requested = record.get("requestedRange")
    start = requested.get("from") if isinstance(requested, dict) else None
    if type(start) is not int:
        returned = record.get("returnedRange")
        start = returned.get("from") if isinstance(returned, dict) else None
    if served_range is not None:
        start = served_range[0]
    if type(start) is not int:
        return None
    return start - start % 86_400_000


# The engine's syminfo metadata keys of the two warm-up contexts
# (docker/README.md, "Instrument metadata").
SERIES_ORIGIN_KEY = "series_origin_ms"
CHART_EMA_WARMUP_KEY = "chart_ema_na_warmup"
SECURITY_RANGE_START_KEY = "security_range_start_na_warmup"


class SeriesOriginPlan(NamedTuple):
    """What main() declares to the engine as the reference series' origin
    (_series_origin_plan)."""
    declared: bool           # the driver wrote series_origin_ms
    detail: str              # the one line main() logs
    metadata: dict | None    # the run's syminfo metadata, in the order it is applied


def _series_origin_plan(metadata: dict | None, tv_first_bar: tuple[int, str] | None,
                        feed_ts: list[int], *,
                        chart_only: bool = False,
                        request_feed_uses_origin: bool = False) -> SeriesOriginPlan:
    """The reference series' origin a TV tape run declares to the engine, as
    the run's syminfo metadata in the order Strategy.run applies it.

    TradingView computes a script from its first chart bar (_tv_first_bar)
    and from no earlier one. When the tape records that bar, ``tv_first_bar``,
    it is declared to the engine as the run's ``series_origin_ms``. The chart
    ta.ema seeding does not hang on the declaration: the engine's default is
    TradingView's rule with nothing declared (na for length - 1 bars, then
    the simple average of the first length values), and the driver never
    writes ``chart_ema_na_warmup``. What the declaration settles is which bar
    the origin is:

    * It is the reference's bar and nothing else: not the bar the trading
      window opens on (_tv_entry_emit_window), not the loaded feed's first
      bar, not the probe's ``ohlcv_start_ms``. A tape that records none (a
      date-only export, whose backtest computed bars before its ``from``)
      declares nothing.
    * The loaded feed, ``feed_ts``, is not touched. Bars loaded before the
      origin stay loaded and feed requests; the engine starts the chart script,
      and its ta.ema warm-up, on the first bar at or after the origin. A feed
      that starts after the origin lacks bars the reference
      computed, and nothing recovers them: its ta.ema is na for its first
      length - 1 loaded bars, where the reference's was already running.
      ``detail`` says which of the three the run is.
    * The engine's ``series_origin_ms`` also enables the request.security
      range-start warm-up. If the chart feed starts on ``tv_first_bar``, the
      driver lets the engine derive that warm-up for chart-only runs, even
      when magnified. Requests supplied by native or auxiliary bars use the
      same origin regardless of their periods, the chart period, or whether
      a magnifier is running. A run with only separately supplied requests keeps its own history.
      Other declared runs set ``security_range_start_na_warmup`` to 0 after
      the origin. The probe's explicit value always wins.
    * The probe's own metadata is applied after the origin, so its
      ``chart_ema_na_warmup`` (0 selects the first-value seed on purpose, the
      choice for a feed without the reference's earlier bars) and its
      ``security_range_start_na_warmup`` win: the engine's last writer. A
      probe that sets ``series_origin_ms`` itself has declared its origin, and
      its metadata is passed on as written."""
    if tv_first_bar is None:
        return SeriesOriginPlan(False, (
            "not declared: the tape records no first computed bar (metrics.json "
            "rangeProvenance.returnedRange.from); the chart ta.ema default (na for "
            "length - 1 bars, then their simple average) does not depend on it"), metadata)
    origin_ms, source = tv_first_bar
    probe = metadata if isinstance(metadata, dict) else {}
    if SERIES_ORIGIN_KEY in probe:
        return SeriesOriginPlan(False, (
            f"the probe's own {SERIES_ORIGIN_KEY} {probe[SERIES_ORIGIN_KEY]} is kept "
            f"(TV's first computed bar: {_fmt_utc_ms(origin_ms)}, {source})"), metadata)
    declared: dict = {SERIES_ORIGIN_KEY: int(origin_ms)}
    probe_sets_security = SECURITY_RANGE_START_KEY in probe
    feed_starts_at_origin = bool(feed_ts) and feed_ts[0] == origin_ms
    security_from_origin = (
        (chart_only or request_feed_uses_origin)
        and feed_starts_at_origin and not probe_sets_security
    )
    if not probe_sets_security and not security_from_origin:
        declared[SECURITY_RANGE_START_KEY] = 0
    declared.update(probe)
    detail = f"declared {_fmt_utc_ms(origin_ms)} = TV's first computed bar ({source})"
    if not feed_ts:
        detail += "; the loaded feed has no bar in the run's bounds"
    elif feed_ts[0] == origin_ms:
        detail += ", where the loaded feed starts"
    elif feed_ts[0] < origin_ms:
        earlier = sum(1 for ts in feed_ts if ts < origin_ms)
        detail += (f"; the loaded feed starts {earlier} bar(s) earlier, at "
                   f"{_fmt_utc_ms(feed_ts[0])}: they stay loaded, and the chart ta.ema "
                   "warm-up starts on the first of them")
    else:
        detail += (f"; the loaded feed starts later, at {_fmt_utc_ms(feed_ts[0])}, without "
                   "the reference's earlier bars: chart ta.ema is na for its first "
                   f"length - 1 loaded bars ({CHART_EMA_WARMUP_KEY}=0 in the probe selects "
                   "the first-value seed)")
    if CHART_EMA_WARMUP_KEY in probe:
        detail += (f"; the probe's {CHART_EMA_WARMUP_KEY}={probe[CHART_EMA_WARMUP_KEY]} "
                   "is applied after it and wins")
    if probe_sets_security:
        detail += ("; request.security warm-up as the probe sets it "
                   f"({SECURITY_RANGE_START_KEY}={probe[SECURITY_RANGE_START_KEY]})")
    elif security_from_origin:
        detail += "; request.security warm-up is the engine's own, from the declared origin"
    else:
        detail += f"; request.security warm-up left off ({SECURITY_RANGE_START_KEY}=0)"
    return SeriesOriginPlan(True, detail, declared)


class TvEntryWindow(NamedTuple):
    """The window a TV tape defines over the loaded chart feed
    (_tv_entry_emit_window)."""
    start_ms: int             # emit window start: the engine's trade_start_time + the trace
    end_ms: int               # TV's last entry
    report_start_ms: int      # trades are written from here (first entry - one bar interval)
    first_entry_ms: int       # TV's first entry as stamped on the tape
    fill_bar_ms: int | None   # the loaded feed bar at/just before it: TV's first fill bar
    signal_bar_ms: int | None  # the loaded feed bar before that one
    tv_first_bar_ms: int | None = None  # the loaded feed's first bar when it is TV's first bar
    served_start_bar_ms: int | None = None  # set when the served range widens the gate


def _tv_entry_emit_window(feed_ts: list[int], first_entry_ms: int, last_entry_ms: int,
                          bar_interval_ms: int,
                          tv_first_bar_ms: int | None = None, *,
                          tv_served_range_ms: tuple[int, int] | None = None) -> TvEntryWindow:
    """The emit window a TV tape defines, walked over the loaded chart feed.

    ``end`` is TV's last entry. ``report_start`` is ``first TV entry -
    bar_interval_ms`` (the feed's first-row gap, _infer_bar_interval_ms):
    the bound trades have always been reported from, and the ceiling of
    ``start``. ``start`` — the engine's ``trade_start_time`` (strategy
    commands are ignored before it less one script-TF bar:
    trading_is_active, engine_strategy_commands.cpp) and the trace window —
    is the loaded feed bar BEFORE the bar at or just before the first TV
    entry, i.e. the bar the first entry's order was placed on when the fill
    is the next bar's open, whenever that bar is earlier than
    ``report_start``; never later (widen-only).

    Why: ``first entry - one bar interval`` assumed the signal bar sits one
    interval before the fill bar. Across a weekend, a holiday or an
    overnight session break it does not, and the gate swallowed the
    strategy.entry TradingView filled on the next session's first bar —
    every ladder candidate produced 0 trades on six single-entry tapes
    (round 7, ledger log-20260905t054904z-a9baf07e; signal bar vs the old
    gate): third-party NQ1@1D, NIFTY@1D and NYSE:US_EQ_B@1D strategies
    placed the signal on the last daily bar before a session gap.
    OANDA:XAUUSD@1D strategies also crossed overnight breaks and a DST
    shift. A NASDAQ:US_EQ_A@15 strategy crossed the break from one session's
    final 15-minute bar to the next session's first bar.
    Walking the feed the engine is actually fed (after the probe's
    ohlcv_start_ms / range-end bounds) handles every gap shape by
    construction, no calendar arithmetic; on a gapless feed the preceding
    bar IS one interval back and nothing changes.

    Reported trades keep the old bound on purpose: the fill of an order
    placed on the admitted signal bar lands on TV's first entry bar (at or
    after ``report_start``) and is written; a fill on the signal bar
    itself, which TV did not report, lies before ``report_start`` on every
    gap tape above and stays out; on a gapless feed such a fill was inside
    the one-interval bound already. Narrowing the bound to TV's first entry
    bar was rejected: the grader aligns entries inside a one-hour window,
    so an engine first fill one 15m bar early is a matched pair with an
    entry-time delta today and would become an unmatched trade instead.

    Degenerate shapes leave today's window untouched: no loaded bar at or
    before the first entry (an entry earlier than the feed, an empty feed)
    or a first entry on the feed's first row gives no preceding bar; a feed
    whose first-row gap is wider than the gap before the first entry (a
    feed starting on a Friday) keeps the wider legacy start. A first entry
    past the feed's last bar admits the last two bars, which is harmless:
    nothing at or after it exists to report.

    With only ``tv_first_bar_ms``, the first computed bar can widen the
    gate only when it is also the loaded feed's first bar, as described
    below. With only ``tv_served_range_ms``, the first loaded bar at or
    after its ``from`` can widen the gate even if the feed has earlier bars.
    With both records, an eligible shared bar keeps the first computed
    bar rule. If they differ, the earliest of the signal start, the eligible
    first computed bar and the served start bar wins. When the served
    start bar wins, the callers keep the first run, including when that bar
    is before a recorded first computed bar.

    A run that starts where TradingView's did is TradingView's run, and its
    window opens on its first bar. ``tv_first_bar_ms`` is the tape's first
    computed bar (_tv_first_bar); when the loaded feed's first bar is that
    bar, ``start`` is it. TradingView's broker is live from that bar: an
    order placed on any bar before the tape's first fill can make that fill,
    as a stop placed at 01:00 UTC makes the 06:30 UTC first fill of
    rh-inrange-preplaced, hours before the bar that precedes it -- the shape
    that cost jaysharma (a supertrend stop placed before 08:00 UTC fills at
    08:15) and ki62 (phase A's stop, armed once) their first trades. The
    signal bar alone cannot see such an order, but on this run nothing
    precedes TradingView's first bar, so no bar is admitted that TradingView
    did not compute. A run that loads bars before it (a warmed full-history
    or padded feed) keeps the signal-bar start: its script state on those
    bars is not TradingView's, which computes nothing before its first bar
    (rh-diag-firstbar: bar_index 0 is the range start), so an order placed
    there would be one TradingView never had. A feed starting after
    TradingView's first bar lacks bars TradingView traded on and keeps the
    signal-bar start too. main() keeps the earlier start only while the run
    enters nothing before the bar the tape reports from (TradingView's first
    entry less one bar interval), since TradingView filled nothing before its
    first entry (_entered_before_tv); a run that does is run again from the
    signal bar. When neither record widens this window, main() opens the
    first run on the first loaded bar TradingView is known to have computed,
    with the same fallback (_tv_open_start). Reported trades are unchanged
    either way."""
    report_start_ms = first_entry_ms - bar_interval_ms
    fill_index = -1
    for index, ts in enumerate(feed_ts):
        if ts > first_entry_ms:
            break
        fill_index = index
    fill_bar_ms = feed_ts[fill_index] if fill_index >= 0 else None
    signal_bar_ms = feed_ts[fill_index - 1] if fill_index >= 1 else None
    start_ms = (report_start_ms if signal_bar_ms is None
                else min(report_start_ms, signal_bar_ms))
    tv_first = (feed_ts[0] if feed_ts and tv_first_bar_ms is not None
                and feed_ts[0] == tv_first_bar_ms else None)
    if tv_first is not None:
        start_ms = min(start_ms, tv_first)
    served_start_bar_ms = None
    if tv_served_range_ms is not None:
        served_from = tv_served_range_ms[0]
        served_start_bar_ms = next(
            (ts for ts in feed_ts if served_from <= ts < start_ms), None)
        if served_start_bar_ms is not None:
            start_ms = served_start_bar_ms
    return TvEntryWindow(start_ms, last_entry_ms, report_start_ms,
                         first_entry_ms, fill_bar_ms, signal_bar_ms, tv_first,
                         served_start_bar_ms)


def _describe_tv_entry_window(w: TvEntryWindow) -> str:
    """Explain the selected start of the reference entry window."""
    reported = (f"entries reported from {_fmt_utc_ms(w.report_start_ms)} "
                f"to {_fmt_utc_ms(w.end_ms)}")
    if w.served_start_bar_ms is not None:
        return (f"start {_fmt_utc_ms(w.start_ms)} = the first loaded bar at or after "
                f"TV's served range start; {reported}")
    if w.tv_first_bar_ms is not None and w.start_ms == w.tv_first_bar_ms:
        return (f"start {_fmt_utc_ms(w.start_ms)} = TV's first computed bar, where this "
                f"run's feed starts (orders placed before TV's first entry bar "
                f"{'-' if w.fill_bar_ms is None else _fmt_utc_ms(w.fill_bar_ms)} "
                f"are live, as on TV); {reported}")
    if w.fill_bar_ms is None:
        return (f"start {_fmt_utc_ms(w.start_ms)} (TV's first entry "
                f"{_fmt_utc_ms(w.first_entry_ms)} precedes the loaded feed: "
                f"unchanged); {reported}")
    if w.signal_bar_ms is None:
        return (f"start {_fmt_utc_ms(w.start_ms)} (TV's first entry "
                f"{_fmt_utc_ms(w.first_entry_ms)} is on the loaded feed's first "
                f"bar {_fmt_utc_ms(w.fill_bar_ms)}, no earlier bar: unchanged); "
                f"{reported}")
    if w.start_ms < w.report_start_ms:
        return (f"start {_fmt_utc_ms(w.start_ms)} = the feed bar before TV's "
                f"first entry bar {_fmt_utc_ms(w.fill_bar_ms)} (widened from "
                f"{_fmt_utc_ms(w.report_start_ms)}: the gap before the first "
                f"entry exceeds one bar interval); {reported}")
    return (f"start {_fmt_utc_ms(w.start_ms)} (the feed bar before TV's first "
            f"entry bar {_fmt_utc_ms(w.fill_bar_ms)} is "
            f"{_fmt_utc_ms(w.signal_bar_ms)}, not earlier: unchanged); {reported}")


class TvOpenStart(NamedTuple):
    """The first run's earlier trading start (_tv_open_start)."""
    start_ms: int   # the first loaded bar TradingView is known to have computed
    source: str     # which bar that is, for the log lines


def _tv_open_start(feed_ts: list[int], window: TvEntryWindow,
                   tv_first_bar_ms: int | None,
                   bar_interval_ms: int) -> TvOpenStart | None:
    """The first run's trading start when TradingView's trade list alone sets
    the window: neither the served range nor the first-computed-bar rule of
    _tv_entry_emit_window widened it, so ``window.start_ms`` is the signal bar
    of TV's first entry.

    A limit or stop entry rests from the bar it is placed on until a bar
    reaches its price, any number of bars later, and the engine drops every
    strategy command issued more than one script interval before the trading
    start (trading_window_active, src/source/pine_strategy_commands.cpp). A
    signal-bar start therefore drops an order TradingView placed several bars
    before its first fill: TV's first trade is missing, and so is every later
    trade that position shaped.

    The earlier start is the first loaded bar TradingView is known to have
    computed: the first loaded bar at or after its recorded first computed
    bar (_tv_first_bar: TradingView runs no command before that bar), or the
    loaded feed's first bar when none is recorded, since nothing then says
    TradingView's history starts later than the loaded feed. TradingView ran
    the script on every bar from there, so an order it placed there or later
    is placed in this run too, however long it rests. main() keeps the
    signal-bar start as the fallback, as for a feed that starts on TV's first
    computed bar: a run from here that enters before the bar TV's entries are
    reported from (_entered_before_tv) is not TradingView's run there, and it
    is run again from the signal bar.

    None when the earlier start would admit no loaded bar the signal-bar start
    does not (both counted with the engine's one-interval allowance), so the
    run would repeat today's; None also for an empty feed or for no loaded bar
    at or after the recorded first computed bar."""
    if not feed_ts:
        return None
    if tv_first_bar_ms is None:
        start_ms = feed_ts[0]
        source = "the loaded feed's first bar"
    else:
        start_ms = next((ts for ts in feed_ts if ts >= tv_first_bar_ms), None)
        if start_ms is None:
            return None
        source = ("TV's first computed bar" if start_ms == tv_first_bar_ms
                  else "the first loaded bar after TV's first computed bar")
    # Loaded bars the engine's gate drops for each start.
    open_dropped = sum(1 for ts in feed_ts if ts < start_ms - bar_interval_ms)
    signal_dropped = sum(1 for ts in feed_ts if ts < window.start_ms - bar_interval_ms)
    if open_dropped >= signal_dropped:
        return None
    return TvOpenStart(start_ms, source)


def _infer_bar_interval_ms(csv_path: Path) -> int:
    prev: int | None = None
    with csv_path.open(newline="", encoding="utf-8") as f:
        for _, ts in _ohlcv_dict_rows(f, csv_path):
            if prev is not None:
                return max(1, ts - prev)
            prev = ts
    return 15 * 60 * 1000


# --- a declared bar magnifier ------------------------------------------

# The case runner names the lane's 1m feed (and its sha256) here for every
# case; a script that declares use_bar_magnifier = true is run on it.
MAGNIFIER_FEED_ENV = "PINEFORGE_RUN_MAGNIFIER_FEED"
REPORT_QUOTE_FEED_ENV = "PINEFORGE_RUN_REPORT_CHART_QUOTE"
REPORT_QUOTE_SHA256_ENV = "PINEFORGE_RUN_REPORT_CHART_QUOTE_SHA256"
MAGNIFIER_FEED_SHA256_ENV = "PINEFORGE_RUN_MAGNIFIER_FEED_SHA256"


def _tf_seconds(tf: str) -> int:
    """Seconds for feed scheduling, using the engine clock convention.
    A bare count means minutes; D, W and S count days, weeks and seconds.
    Months use -1; empty or unreadable strings use 0."""
    tf = str(tf or "").strip()
    if not tf:
        return 0
    unit = tf[-1]
    count = tf[:-1] if unit in "DWMS" else tf
    try:
        n = int(count) if count else 1
    except ValueError:
        return 0
    if unit == "M":
        return -1
    if unit == "D":
        return n * 86400
    if unit == "W":
        return n * 604800
    if unit == "S":
        return n if count else 0
    return n * 60


def _daily_magnifier_coverage(feed: Path, chart_ts: list[int], end_ms: int) -> int | None:
    """Count daily spans containing at least one minute. None means an empty feed."""
    covered = 0
    index = 0
    last_covered = -1
    with feed.open(newline="", encoding="utf-8") as f:
        reader = csv.reader(f)
        header = next(reader, None)
        if header is None:
            return None
        column = header.index("timestamp")
        for rec in reader:
            if not rec:
                continue
            cell = rec[column] if len(rec) > column else None
            ts = _ohlcv_timestamp_at(cell, feed, reader.line_num)
            if ts < chart_ts[0]:
                continue
            if ts > end_ms:
                break
            while index + 1 < len(chart_ts) and ts >= chart_ts[index + 1]:
                index += 1
            if index != last_covered:
                covered += 1
                last_covered = index
    return covered


class MagnifierPlan(NamedTuple):
    """How a script declaring use_bar_magnifier = true is run
    (_declared_magnifier_plan)."""
    status: str               # "declared" (run magnified) or "declared-not-run"
    detail: str               # the one line main() logs after the status
    ohlcv_path: Path          # the feed the engine is fed
    run_kwargs: dict          # Strategy.run's kwargs for that feed


def _declared_magnifier_plan(params: dict, chart_ohlcv: Path, run_kwargs: dict,
                             env=None) -> MagnifierPlan:
    """Run a script that declares ``strategy(..., use_bar_magnifier = true)``
    the way TradingView backtests it: with its bar magnifier.

    TradingView fills such a script's orders on its own intrabars (15m chart:
    2m bars; tests/fixtures/magnifier_intrabars), which the engine builds from
    a finer input (MAG-INTRABAR). So on an intraday chart coarser than 1m
    the run's input becomes the lane's 1m feed -- ``MAGNIFIER_FEED_ENV``,
    held to ``MAGNIFIER_FEED_SHA256_ENV`` when that is set -- with
    ``input_tf = "1"``, ``script_tf`` = the chart timeframe and the
    magnifier on; the chart feed still defines TradingView's window
    (_tv_entry_emit_window walks it). The 1m run reads exactly the chart
    feed's loaded bars (both of the run's bounds applied): from the first
    chart bar's open to the last minute of the last chart bar, so a 1m feed
    that starts earlier warms nothing the chart run does not, and the final
    bar (TradingView's last, at a range-end bound) is whole. TradingView's tape of
    a declaring script (mi-fx-eth-15) and of the same script declared off
    (w9mag-fx-eth-15-off) enter alike and part on 7 of the 23 exits
    tests/fixtures/magnifier_intrabars replays.

    A daily chart keeps its own prices and dates. Between its open and
    close, a day with finer prices follows the 60-minute bars built from
    those prices. A day without any follows its own highs and lows. The
    recorded chart columns are independent of any daily request feed.

    ``declared-not-run`` otherwise, saying why: the probe turns the
    magnifier off (``runtime_overrides.bar_magnifier`` false), no magnifier
    feed was named (a corpus parity run, ``PINEFORGE_CORPUS_PARITY`` = 1,
    whose chart is a 15m feed derived from the committed 1m feed needs no
    name unless the case pins a ``magnifier_`` sampler setting: it runs on
    that 1m feed, _corpus_parity_magnifier_feed), the run already reads an
    auxiliary request.security feed, the chart is not coarser than 1m, the
    chart is coarser than one day -- a weekly, monthly or multi-day chart,
    whose bars no installed feed dates -- or the daily window has no finer
    prices. A not-run plan changes nothing: off if the probe said so, else on."""
    env = os.environ if env is None else env

    def not_run(why: str) -> MagnifierPlan:
        return MagnifierPlan("declared-not-run", why, chart_ohlcv, run_kwargs)

    overrides = params.get("runtime_overrides")
    if isinstance(overrides, dict) and overrides.get("bar_magnifier") is False:
        return not_run("runtime_overrides.bar_magnifier is false")
    feed_value = (str(env.get(MAGNIFIER_FEED_ENV) or "").strip()
                  or _corpus_parity_magnifier_feed(chart_ohlcv, overrides, env))
    if not feed_value:
        return not_run(f"no magnifier feed ({MAGNIFIER_FEED_ENV} unset)")
    if run_kwargs.get("aux_security_ohlcv_csv") is not None:
        return not_run("the run reads an auxiliary request.security feed")
    chart_tf = str(params.get("script_tf") or "").strip()
    if not chart_tf:
        chart_tf = str(_infer_bar_interval_ms(chart_ohlcv) // 60_000)
    chart_seconds = _tf_seconds(chart_tf)
    if chart_seconds < 0 or chart_seconds > 86400:
        return not_run(f"chart {chart_tf} is coarser than one day")
    if chart_seconds == 86400 and chart_tf.isdigit():
        # A daily chart spelled in minutes (1440, inferred from its bars) is
        # the calendar's 1D, whose bars the installed daily feed dates.
        chart_tf = "1D"
    if chart_seconds <= 60:
        return not_run(f"chart {chart_tf} is not coarser than the 1m feed")
    chart_ts = _feed_timestamps(chart_ohlcv,
                                ohlcv_start_ms=run_kwargs.get("ohlcv_start_ms"),
                                ohlcv_end_ms=run_kwargs.get("ohlcv_end_ms"))
    if not chart_ts:
        return not_run("the chart feed has no bar in the run's bounds")
    feed = Path(feed_value).resolve()
    if not feed.is_file():
        raise FileNotFoundError(f"{MAGNIFIER_FEED_ENV} names no file: {feed}")
    feed_sha = _sha256_file(feed)
    expected = str(env.get(MAGNIFIER_FEED_SHA256_ENV) or "").strip().lower()
    if expected and feed_sha != expected:
        raise ValueError(
            f"{MAGNIFIER_FEED_ENV} sha256 {feed_sha} != {MAGNIFIER_FEED_SHA256_ENV} {expected}")
    magnified = dict(run_kwargs)
    magnified.update(input_tf="1", script_tf=chart_tf, bar_magnifier=True,
                     ohlcv_start_ms=chart_ts[0],
                     ohlcv_end_ms=chart_ts[-1] + chart_seconds * 1000 - 1,
                     chart_opens=chart_ts)
    detail = (f"run on the 1m feed {feed.name} (sha256 {feed_sha}), input_tf=1 "
              f"script_tf={chart_tf}, magnifier on")
    if chart_seconds == 86400:
        covered = _daily_magnifier_coverage(feed, chart_ts, magnified["ohlcv_end_ms"])
        if covered is None:
            return not_run("the finer feed is empty")
        if not covered:
            return not_run("no finer bar in the daily chart's bounds")
        chart_sha = _sha256_file(chart_ohlcv)
        if chart_sha is None:
            raise OSError(f"cannot hash the chart feed: {chart_ohlcv}")
        magnified["magnifier_chart"] = {
            "path": str(Path(chart_ohlcv).resolve()), "source_file_sha256": chart_sha,
            "first_ms": chart_ts[0], "last_ms": chart_ts[-1],
        }
        detail += f"; {covered} of {len(chart_ts)} daily bars have finer prices"
        installed = dict(run_kwargs.get("native_security_feeds") or {})
        if not any(_tf_seconds(tf) == 86400 for tf in installed):
            installed[chart_tf] = {"path": Path(chart_ohlcv).resolve(),
                                   "source_file_sha256": chart_sha}
            detail += f"; the chart's daily bars are its daily feed (sha256 {chart_sha})"
        magnified["native_security_feeds"] = installed
    elif env.get(REPORT_QUOTE_FEED_ENV) or env.get(REPORT_QUOTE_SHA256_ENV):
        quote_path = Path(str(env.get(REPORT_QUOTE_FEED_ENV) or "")).resolve()
        quote_sha = str(env.get(REPORT_QUOTE_SHA256_ENV) or "").strip().lower()
        if not env.get(REPORT_QUOTE_FEED_ENV) or not re.fullmatch(r"[a-f0-9]{64}", quote_sha):
            raise ValueError("report-only native chart quote requires an explicit path and sha256 pin")
        if _sha256_file(quote_path) != quote_sha:
            raise ValueError("report-only native chart quote sha256 does not match its pin")
        if _sha256_file(chart_ohlcv) != quote_sha:
            raise ValueError("report-only native chart quote must be the declared chart feed")
        quote_bars, quote_count, _ = _load_bars(quote_path,
            ohlcv_start_ms=run_kwargs.get("ohlcv_start_ms"),
            ohlcv_end_ms=run_kwargs.get("ohlcv_end_ms"))
        if quote_count == 0:
            raise ValueError("report-only native chart quote has no bar in the inclusive run range")
        terminal = quote_bars[quote_count - 1]
        if not math.isfinite(terminal.close) or terminal.close <= 0:
            raise ValueError("report-only native chart quote close must be finite and positive")
        magnified["report_terminal_quote"] = (int(terminal.timestamp), float(terminal.close))
        magnified["report_terminal_quote_source_sha256"] = quote_sha
        detail += f"; declared report-only native chart quote sha256 {quote_sha} at {_fmt_utc_ms(terminal.timestamp)}"
    return MagnifierPlan("declared", detail, feed, magnified)

# --- docker runner (pineforge-release image) ---------------------------

def _aux_csv_for_image(path: Path, before_ms, expected_sha256) -> bytes:
    """Send the exact source bytes, or the bars selected by the ctypes reader."""
    snapshot = path.read_bytes()
    bars, _, _, _ = _checked_aux_bars(path, before_ms, expected_sha256, snapshot=snapshot)
    if before_ms is None:
        return snapshot
    # The request feed has no lower bound. Use round-tripping float text
    # and integer timestamps, including the part of the last chart bar kept.
    stream = io.StringIO(newline="")
    writer = csv.writer(stream, lineterminator="\n")
    writer.writerow(("timestamp", "open", "high", "low", "close", "volume"))
    writer.writerows((b.timestamp, b.open, b.high, b.low, b.close, b.volume) for b in bars)
    return stream.getvalue().encode("utf-8")


def _run_via_docker(strategy_dir: Path, ohlcv_path: Path, params: dict,
                    run_kwargs: dict, trade_start_ms, image, *,
                    strict_metadata: bool = False,
                    metadata_warning_state: dict | None = None) -> dict:
    """Run the COMMITTED generated.cpp through the pineforge-release container and
    return a report dict shaped like Strategy.run / _report_to_dict, so the
    host-side emit-window filter + write_engine_trades_csv work UNCHANGED.

    Mirrors Strategy.run's engine setup exactly: inputs filter, strategy_overrides,
    input_tf/script_tf, magnifier (incl. the VOLUME_WEIGHTED->ENDPOINTS+vw mapping),
    trade_start_time, chart_timezone, syminfo. ohlcv_start_ms / ohlcv_end_ms are
    applied by pre-trimming the CSV fed to the container (the ctypes path trims
    in _load_bars).
    NEVER re-transpiles .pine (uses the committed cpp, no codegen variance)."""
    trade_start_ms = _trade_start_timestamp(trade_start_ms)
    import pf_release_run as _rel
    if run_kwargs.get("account_currency_fx_series") is not None:
        raise RuntimeError(
            "--runner docker does not support timestamped account-currency FX; "
            "use the ctypes runner with a freshly built strategy library")
    generated_cpp = strategy_dir / "generated.cpp"
    if not generated_cpp.exists():
        raise FileNotFoundError(f"generated.cpp not found for --runner docker: {generated_cpp}")

    # ohlcv_start_ms / ohlcv_end_ms: ctypes trims bars in _load_bars; the
    # container needs an already-trimmed CSV (M8 — feed the same trimmed
    # feed downstream). The end bound, when main() set one
    # (_apply_range_end_regime), keeps the last bar TradingView included.
    tmp_ohlcv = _trim_ohlcv_csv(ohlcv_path, run_kwargs.get("ohlcv_start_ms"),
                                run_kwargs.get("ohlcv_end_ms"))
    ohlcv_for_image = tmp_ohlcv if tmp_ohlcv is not None else ohlcv_path

    # Magnifier dist/vw: mirror Strategy.run. 'VOLUME_WEIGHTED' is not a geometric
    # distribution — fall back to ENDPOINTS for the t-grid AND toggle vw.
    dist = str(run_kwargs.get("magnifier_distribution") or "ENDPOINTS")
    vw = bool(run_kwargs.get("magnifier_volume_weighted")) or dist.upper() == "VOLUME_WEIGHTED"
    if dist.upper() == "VOLUME_WEIGHTED":
        dist = "ENDPOINTS"

    # Keep the validated lot fields in the form older images understand.
    # Other numeric names may coincide with catalog fields (e.g. "mintick").
    # Preserve their order: raw warm-up settings after a series origin win.
    syminfo: dict = {}
    metadata = run_kwargs.get("syminfo_metadata") or {}
    for key in ("qty_step", "mincontract"):
        if metadata.get(key) is not None:
            syminfo[key] = metadata[key]
    raw_metadata = {}
    for key, value in metadata.items():
        if key in ("qty_step", "mincontract"):
            continue
        try:
            number = float(value)
        except (TypeError, ValueError, OverflowError):
            continue
        raw_metadata[str(key)] = number if math.isfinite(number) else str(number)
    if raw_metadata:
        syminfo["syminfo_metadata"] = raw_metadata
    runner_syminfo = {}
    if run_kwargs.get("syminfo_type"):
        runner_syminfo["type"] = str(run_kwargs["syminfo_type"])
    runner_strings = {}
    for skey, sval in (run_kwargs.get("syminfo_strings") or {}).items():
        if sval is None or str(sval) == "":
            continue
        runner_strings[str(skey)] = str(sval)
    if runner_strings:
        runner_syminfo["strings"] = runner_strings
    if runner_syminfo:
        # This marker distinguishes explicit runner settings from a full
        # instrument record, whose extra fields have always been ignored.
        syminfo["_pineforge_runner_syminfo"] = runner_syminfo
    if run_kwargs.get("syminfo_timezone"):
        syminfo["timezone"] = run_kwargs["syminfo_timezone"]
    if run_kwargs.get("syminfo_session"):
        syminfo["session"] = run_kwargs["syminfo_session"]
    if run_kwargs.get("syminfo_mintick") is not None:
        syminfo["mintick"] = run_kwargs["syminfo_mintick"]
    if run_kwargs.get("syminfo_pointvalue") is not None:
        syminfo["pointvalue"] = run_kwargs["syminfo_pointvalue"]

    # Match Strategy.run's wire text. run_json.py requires string or numeric
    # values here and passes these strings through to the generated setter.
    overrides_for_image = {
        str(k): _strategy_override_text(v)
        for k, v in (run_kwargs.get("strategy_overrides") or {}).items()
    }
    kw = dict(
        overrides=overrides_for_image,
        input_tf=run_kwargs.get("input_tf") or "",
        script_tf=run_kwargs.get("script_tf") or "",
        bar_magnifier=run_kwargs.get("bar_magnifier"),
        magnifier_samples=int(run_kwargs.get("magnifier_samples") or 4),
        magnifier_dist=dist,
        magnifier_volume_weighted=vw,
        trade_start_ms=trade_start_ms,
        chart_tz=run_kwargs.get("chart_timezone") or "",
        syminfo=syminfo or None,
    )
    if any(_is_corpus_metadata_key(key) for key in params):
        # Classification waits for the selected image's actual compiled module.
        kw["corpus_params"] = params
    else:
        kw["inputs"] = corpus_input_values(params)
    if image:
        kw["image"] = image
    if strict_metadata:
        kw["strict_metadata"] = True
    if metadata_warning_state is not None:
        kw["metadata_warning_state"] = metadata_warning_state
    try:
        aux_path = run_kwargs.get("aux_security_ohlcv_csv")
        aux_tf = run_kwargs.get("aux_security_input_tf")
        if aux_path is not None or aux_tf is not None:
            if aux_path is None or not aux_tf:
                raise ValueError(
                    "aux_security_ohlcv_csv and aux_security_input_tf must be set together")
            kw["aux_security_ohlcv_csv"] = _aux_csv_for_image(
                Path(aux_path), run_kwargs.get("request_feed_before_ms"),
                run_kwargs.get("aux_security_source_file_sha256"))
            kw["aux_security_input_tf"] = aux_tf
        raw = _rel.run_release(generated_cpp, ohlcv_for_image, **kw)
    finally:
        if tmp_ohlcv is not None:
            tmp_ohlcv.unlink(missing_ok=True)
    provenance = (raw.get("fingerprint") or {}).get("provenance", {})
    stats = raw.get("metrics", {}).get("all", {})
    result = {
        "trades": _rel.report_trades_to_runstrategy_shape(raw),
        "initial_capital": provenance.get("strategy", {}).get("initial_capital"),
        "largest_win_pct": stats.get("largest_win_pct"),
        "largest_loss_pct": stats.get("largest_loss_pct"),
        "net_profit": float(raw.get("summary", {}).get("net_pnl", 0.0)),
        "input_bars_processed": int(raw.get("diagnostics", {}).get("input_bars_processed", 0)),
        "trace": [],
        "trace_names": [],
        "broker_state_hash": [],
        "equity_curve_time_ms": [],
    }
    warnings = _engine_warnings(json.dumps(raw.get("diagnostics", {}).get("warnings")))
    if warnings:
        result["diagnostics"] = {"warnings": warnings}
    return result


# --- CLI ---------------------------------------------------------------

def _help_path(path: Path) -> str:
    try:
        return str(path.relative_to(REPO_ROOT))
    except ValueError:
        return str(path)


def _refuse_jailed_profile() -> None:
    """Read run_json's host selector once, before any driver side effects."""
    profile = os.environ.get("PINEFORGE_RUN_JSON_PROFILE", "unjailed")
    if profile == "jailed":
        error = RuntimeError(
            "jailed profile excludes scripts/run_strategy.py: "
            "strategy_driver_no_jailed_route")
    elif profile != "unjailed":
        error = RuntimeError("PINEFORGE_RUN_JSON_PROFILE must be unjailed or jailed")
    else:
        return
    # Preserve _with_run_failure_code's attributes and the CLI's reporting.
    # Keep the named exclusion in the text: this code's args are closed.
    error.run_failure_code = "run_request_invalid"
    error.run_failure_args = '{"option":"arguments"}'
    raise error


def main() -> int:
    _refuse_jailed_profile()
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("strategy_dir", type=Path,
                    help="Path to corpus/<cat>/<name>/ — must contain strategy.so")
    ap.add_argument("--corpus-root", type=Path, default=None,
                    help="Mounted corpus root (default: checkout corpus/).")
    ap.add_argument("--derived-workspace", type=Path, default=None,
                    help="Writable derived-feed workspace.")
    ap.add_argument("--harness-dir", type=Path, default=None,
                    help="Directory containing the installed report-sink harness.")
    ap.add_argument("--ohlcv", type=Path, default=None,
                    help=f"OHLCV CSV (default: {_help_path(DEFAULT_OHLCV)})")
    ap.add_argument("--so-name", default="strategy.so",
                    help="Library filename inside strategy_dir (default: strategy.so)")
    ap.add_argument("-o", "--output", type=Path, default=None,
                    help="Write engine_trades.csv to this path instead of "
                         "strategy_dir/engine_trades.csv. Lets callers run "
                         "a strategy.so against alternate OHLCV without "
                         "polluting the strategy folder.")
    ap.add_argument("--no-overwrite", action="store_true",
                    help="Skip if the destination CSV already exists.")
    ap.add_argument("--trace-json", type=Path, default=None,
                    help="Enable @pf-trace capture and write per-bar trace records to JSON.")
    ap.add_argument("--trade-reasons-csv", type=Path, default=None,
                    metavar="PATH",
                    help="Write per-trade ids, exit comments, and close causes to PATH.")
    ap.add_argument("--emit-window-ohlcv", type=Path, default=None,
                    help="Trim emitted trades/traces to entries inside this OHLCV window. "
                         "Defaults to the strategy TV trade window when available, else the reference OHLCV window.")
    ap.add_argument("--no-trim-output", action="store_true",
                    help="Emit all trades from the full OHLCV input, including warmup trades.")
    ap.add_argument("--disable-trading-before-window", action="store_true",
                    help="Warm indicators on pre-window bars but ignore strategy order commands until the emit window starts.")
    ap.add_argument("--allow-trading-before-window", action="store_true",
                    help="When tv_trades_csv defines an emit window, keep broker order execution active before that window. "
                         "This matches TV exports that carry positions opened before the displayed date range.")
    ap.add_argument("--realtime-tail", type=int, default=None, metavar="HORIZON",
                    help="Live-runtime tail (ABI v4, spec §3.1): treat the fed OHLCV's last bar as "
                         "still forming instead of the chart's rightmost historical bar "
                         "(barstate.islast false, no range-end close row) and freeze "
                         "pine_last_bar_index() at HORIZON - 1. Calls strategy_set_realtime_tail "
                         "with on=1 before the run. --runner ctypes only.")
    ap.add_argument("--probe-suppress-tail", action="store_true",
                    help="Live probe tail suppression (ABI v4, spec §3.2): the fed OHLCV's "
                         "last bar runs only the broker's pre-on_bar steps (resting-order "
                         "fills, max-intraday-loss path check, per-trade extremes) and "
                         "on_bar is never invoked for it -- no chart-side fills, no margin "
                         "call / intraday-cap close against the forming bar. Calls "
                         "strategy_set_probe_suppress_tail_logic with on=1 before the run. "
                         "--runner ctypes only.")
    ap.add_argument("--path-order", choices=["auto", "high", "low"], default=None,
                    help="ABI v4 live-runtime surface: force this run's intrabar path order "
                         "instead of the engine's own |H-O| vs |O-L| AUTO rule -- 'high' for "
                         "O->H->L->C, 'low' for O->L->H->C. A live probe runs the same forming "
                         "bar under both forced orders and keeps only the fills that agree. "
                         "Calls strategy_set_path_order before the run. Default (unset) leaves "
                         "the engine on AUTO. --runner ctypes only.")
    ap.add_argument("--broker-state-hash", action="store_true",
                    help="ABI v4 live-runtime surface (task 6): enable per-script-bar "
                         "broker-state hash recording (strategy_set_broker_state_hash_recording) "
                         "and write the array as JSON. Written next to --trace-json as "
                         "'broker_state_hash.json' when that flag is given, else next to the "
                         "engine_trades.csv output. --runner ctypes only.")
    ap.add_argument("--dump-book", type=Path, default=None, metavar="PATH",
                    help="ABI v4 live-runtime surface (task 7): after the run, write the "
                         "engine's resting-order book -- every pf_pending_order_v1_t read "
                         "through strategy_pending_orders_len/strategy_pending_order_get -- "
                         "as JSON to PATH ({struct_version, layout, count, orders[], "
                         "position}). Each order carries a 'derived' sub-dict (task 8): "
                         "level_resolved, effective_levels {stop, limit, trail_activation} "
                         "and fill_qty -- the engine-sized opening qty / partition / "
                         "close_only probed at each finite effective stop/limit level and "
                         "at the last close (null for an EXIT). Read-only; the run is "
                         "unchanged. --runner ctypes only.")
    ap.add_argument("--inputs-json", type=Path, default=None,
                    help="Use this inputs.json instead of strategy_dir/inputs.json. "
                         "Lets ad-hoc validation runs override strategy properties "
                         "(strategy_overrides block) without touching the corpus probe.")
    ap.add_argument("--chart-tz", default="",
                    help="IANA timezone the engine should use for Pine date builtins "
                         "(hour/minute/dayofweek and their 1-arg function overloads) "
                         "and intraday-cap rollover. Empty (default) keeps the engine "
                         "on its UTC fast path, matching how the corpus's TV exports "
                         "were recorded. Pass an IANA name (e.g. 'Asia/Taipei') only "
                         "for probes that genuinely need a non-UTC chart-tz. "
                         "Per-probe override: set 'chart_timezone' in inputs.json.")
    ap.add_argument("--fingerprint-json", type=Path, default=None,
                    help="Write a {token,digest,provenance} fingerprint of this "
                         "run to PATH. Off by default (keeps corpus output and "
                         "run_corpus.sh parity untouched).")
    ap.add_argument("--runner", choices=["ctypes", "docker"], default="ctypes",
                    help="Engine backend. 'ctypes' (default) loads the prebuilt "
                         "strategy.so in-process. 'docker' runs the committed "
                         "generated.cpp through the pineforge-release image (no host "
                         "C++ toolchain) — same engine_trades.csv, verified by "
                         "verify_corpus.py tolerance tiers.")
    ap.add_argument("--strict-metadata", action="store_true",
                    help="With --runner docker, refuse requested type/string "
                         "syminfo metadata when the image lacks its optional "
                         "setter export or reader protocol; default: warn and run.")
    ap.add_argument("--image", default=None,
                    help="pineforge-release image for --runner docker (default: "
                         "$PINEFORGE_RELEASE_IMAGE or ghcr .../pineforge-release:latest).")
    args = ap.parse_args()

    if _path_selection_requested(args):
        _apply_parity_paths(resolve_paths(
            corpus_root=args.corpus_root,
            derived_workspace=args.derived_workspace,
            harness_dir=args.harness_dir,
        ))
    if args.ohlcv is None:
        args.ohlcv = DEFAULT_OHLCV

    with ExitStack() as resources:
        return _main_run(args, resources)


def _take_corpus_minimum(strategy_dir: Path, ohlcv_path: Path, run_kwargs: dict) -> None:
    """The smallest contract of a corpus strategy that names none: its market's quantity step.

    The corpus names its market and the price files that belong to it in
    market.json. A feed derived from one of them is that market's too, wherever
    it lies. On other prices, or without the file, the strategy has to name the
    number itself; the run says so and leaves syminfo.mincontract na.
    """
    metadata = run_kwargs["syminfo_metadata"] or {}
    root = corpus_of(strategy_dir)
    if (root is None or metadata.get("qty_step") is not None
            or metadata.get("mincontract") is not None):
        return
    market = corpus_market(root)
    if market is None:
        reason = f"the corpus has no {MARKET_FILE}"
    else:
        name, price_files, units = market
        if _derive_corpus_feeds.SOURCE_1M.resolve() in price_files:
            price_files = price_files | {DERIVED_15M.resolve(), DERIVED_15M_WINDOW.resolve()}
        if ohlcv_path in price_files:
            run_kwargs["syminfo_metadata"] = {**metadata, "mincontract": float(units["qty_step"])}
            return
        reason = f"its prices {ohlcv_path.name} aren't those of {name}"
    print(f"note: {strategy_dir.relative_to(root)} names no mincontract, and {reason}; "
          "syminfo.mincontract is na", file=sys.stderr)


def _corpus_parity_magnifier_feed(chart_ohlcv: Path, overrides, env) -> str:
    """The magnifier feed of a corpus parity run (``PINEFORGE_CORPUS_PARITY``
    = 1) that names none: the committed 1m feed, when the chart is one of the
    15m feeds derived from it (DERIVED_15M, DERIVED_15M_WINDOW) and the case
    pins no sampler setting of its own -- no ``runtime_overrides`` key that
    starts with ``magnifier_`` (inputs_run_kwargs reads magnifier_samples,
    magnifier_distribution and magnifier_volume_weighted). A pinned case
    keeps its run, as a named feed does; ``bar_magnifier`` true pins nothing.
    The corpus driver names no magnifier feed, so this is what runs a
    declaring case magnified there (_declared_magnifier_plan). "" for any
    other run."""
    if env.get("PINEFORGE_CORPUS_PARITY") != "1":
        return ""
    if isinstance(overrides, dict) and any(
            str(key).startswith("magnifier_") for key in overrides):
        return ""
    if Path(chart_ohlcv).resolve() not in (DERIVED_15M.resolve(),
                                           DERIVED_15M_WINDOW.resolve()):
        return ""
    return str(_derive_corpus_feeds.SOURCE_1M)


def _main_run(args, resources) -> int:
    if args.trade_reasons_csv is not None:
        if args.runner == "docker":
            sys.exit(
                "error: --trade-reasons-csv is not supported with --runner docker.")
        if os.environ.get(REPORT_SINK_ENV) == "1":
            sys.exit(
                "error: --trade-reasons-csv is not supported with report sink.")
        # The reasons file must not overwrite the engine CSV or the bars it reads.
        engine_csv = (args.output.resolve() if args.output
                      else args.strategy_dir.resolve() / "engine_trades.csv")
        bars = args.ohlcv.resolve() if args.ohlcv is not None else None
        if args.trade_reasons_csv.resolve() in (engine_csv, bars):
            sys.exit("error: --trade-reasons-csv must not name the -o output "
                     "or the --ohlcv input.")
    strategy_dir = args.strategy_dir.resolve()
    out_path = (args.output.resolve() if args.output
                else strategy_dir / "engine_trades.csv")
    if args.no_overwrite and out_path.exists():
        print(f"SKIP (exists): {out_path}")
        return 0
    beside = [*_trade_csv_paths(out_path)[1:], _tv_figures_path(out_path)]
    for other in (args.trade_reasons_csv, args.trace_json, args.dump_book, args.fingerprint_json):
        if other is not None and other.resolve() in beside:
            sys.exit(f"error: another output names a trade list: {other.resolve()}")
    out_path.parent.mkdir(parents=True, exist_ok=True)

    started = time.time()
    inputs_path = (args.inputs_json.resolve() if args.inputs_json
                   else strategy_dir / "inputs.json")
    params = {}
    if inputs_path.exists():
        with inputs_path.open(encoding="utf-8") as f:
            params = json.load(f)
    coverage_path = out_path.with_name(
        "engine_history_tick_coverage.json" if out_path.name == "engine_trades.csv"
        else out_path.name + ".history_tick_coverage.json")
    expects_coverage = "tv_history_tick_reference" in params
    def write_coverage(rows, reason=None):
        # Keep the recorded expectation separate from what this input and
        # these executions supplied. Input coverage comes from the engine.
        document = {"reference": params.get("tv_history_tick_reference"), "bars": rows}
        if reason:
            document["reason"] = reason
        coverage_path.write_text(json.dumps(document, allow_nan=False) + "\n", encoding="utf-8")

    if expects_coverage or coverage_path.exists():
        # Invalidate the previous invocation before a refusal can leave its
        # CSV or coverage looking like this invocation's result.
        write_coverage(None, "no completed run")
    if _reads_derived_feed(params, strategy_dir, args.ohlcv, args.emit_window_ohlcv):
        _ensure_derived()
    # The probe supplies the chart listing when the run omits its ticker.
    try:
        probe_requests = load_probe_requests(strategy_dir)
    except RequestsManifestError as error:
        sys.exit(f"error: refused requests manifest {error}")
    # Per-probe inputs.json metadata (ohlcv_csv / chart_timezone /
    # input_tf / script_tf / ohlcv_start_ms / runtime_overrides) is
    # resolved by the shared helper — see inputs_run_kwargs docstring.
    # Per-probe overrides win over --ohlcv / --chart-tz CLI defaults.
    ohlcv_path, run_kwargs = inputs_run_kwargs(
        params, strategy_dir, args.ohlcv.resolve(),
        default_chart_tz=args.chart_tz or "",
        chart_symbol=probe_requests.get("chart_symbol") if probe_requests else None)
    try:
        _take_corpus_minimum(strategy_dir, ohlcv_path, run_kwargs)
    except UnitsError as error:
        sys.exit(f"error: {error}")
    if probe_requests is not None:
        run_kwargs["probe_requests"] = probe_requests
    # emit_window gates the engine (trade_start_time) and the trace;
    # report_window selects the trades written. They differ only for a TV
    # tape (_tv_entry_emit_window), whose window is set below once the
    # feed's range-end bound is known.
    emit_window: tuple[int, int] | None = None
    report_window: tuple[int, int] | None = None
    tv_window_used = False
    tv_span: tuple[int, int] | None = None
    # The signal-bar start, when the window opens earlier on TradingView's
    # first computed bar or at _tv_open_start: the run falls back to it
    # (_entered_before_tv). first_run_from names the earlier start's bar.
    signal_start_ms: int | None = None
    first_run_from = "TV's first computed bar"
    # Whether this run declares the tape's first computed bar to the engine
    # as the series origin (_series_origin_plan): only with a tape in use.
    origin_declared = False
    tv_first_bar: tuple[int, str] | None = None
    feed_ts: list[int] = []
    # With a tape in use, the served range replaces report_window for
    # trade output. Its end also bounds the request feeds.
    served_range: tuple[int, int] | None = None
    range_end_exclusive = False
    request_bound = {}
    if args.no_trim_output:
        pass
    elif args.emit_window_ohlcv is not None:
        emit_window = report_window = _load_window_ms(args.emit_window_ohlcv.resolve())
    else:
        tv_span = _load_tv_entry_span(strategy_dir, params)
        tv_window_used = tv_span is not None
        if tv_span is None:
            _ensure_derived()
            emit_window = report_window = _load_window_ms(REFERENCE_OHLCV)
    # The measurement ENDS where TradingView's range ends
    # (_apply_range_end_regime), preferring a recorded range to the last
    # trade row so the engine runs the final request period in full. The
    # engine's range-end close lands on that last bar. The runner writes
    # the marked row when the tape has one (_tv_tape_has_range_end_rows).
    # An explicit --emit-window-ohlcv or --no-trim-output run measures the
    # feed it was given. A served range bounds request feeds too, and the
    # engine's auxiliary routing keeps the last chart bar's full slice.
    if tv_window_used:
        try:
            served_range = _tv_served_range_ms(params)
        except ValueError as error:
            sys.exit(f"error: refused {error}")
        print(f"  range-end: {_apply_range_end_regime(strategy_dir, params, run_kwargs)}")
        # The measurement STARTS on the feed bar preceding TV's first entry
        # bar — the bar the first entry's order was placed on — found by
        # walking the feed the engine is fed (both bounds applied), so a
        # weekend / holiday / overnight gap before TV's first fill no longer
        # hides the signal bar behind the gate; never later than the old
        # ``first entry - one bar interval`` start, from which trades keep
        # being reported (_tv_entry_emit_window has the rule and the six
        # round-7 tapes).
        # A run whose feed starts on TradingView's first computed bar is
        # TradingView's run: its window opens there, so an order placed
        # before TV's first entry bar is live as it was on TV.
        # A served range can open the gate earlier without a retry.
        assert tv_span is not None
        tv_first_bar = _tv_first_bar(strategy_dir, params)
        feed_ts = _feed_timestamps(ohlcv_path,
                                   ohlcv_start_ms=run_kwargs.get("ohlcv_start_ms"),
                                   ohlcv_end_ms=run_kwargs.get("ohlcv_end_ms"))
        bar_interval_ms = _infer_bar_interval_ms(ohlcv_path)
        chart_tf = run_kwargs.get("script_tf") or run_kwargs.get("input_tf")
        chart_interval_ms = _tf_seconds(chart_tf) * 1000 if chart_tf else bar_interval_ms
        if served_range is not None:
            range_end_exclusive = _tv_tape_has_exclusive_range_end(strategy_dir, params)
            # Keep the whole bar opening at `to` for an inclusive end.
            # A nonpositive chart interval gives no known duration to add.
            before_ms = (served_range[1] if range_end_exclusive
                         else served_range[1] + max(0, chart_interval_ms))
            request_bound = {"request_feed_before_ms": before_ms}
        tv_window = _tv_entry_emit_window(
            feed_ts, tv_span[0], tv_span[1], bar_interval_ms,
            None if tv_first_bar is None else tv_first_bar[0],
            tv_served_range_ms=served_range)
        emit_window = (tv_window.start_ms, tv_window.end_ms)
        report_window = (tv_window.report_start_ms, tv_window.end_ms)
        display_start = _tv_display_start(strategy_dir, params, served_range)
        if display_start is not None:
            report_window = (display_start, tv_window.end_ms)
            if served_range is not None:
                served_range = (display_start, served_range[1])
        if tv_first_bar is not None or display_start is not None:
            # Earlier entries affect later trades. Never replay from the
            # first visible signal when the recording supplies the boundary.
            origin = tv_first_bar[0] if tv_first_bar is not None else display_start
            start = next((ts for ts in feed_ts if ts >= origin), origin)
            emit_window = (start, tv_window.end_ms)
            print(f"  emit-window: start {_fmt_utc_ms(start)}; "
                  f"entries reported from {_fmt_utc_ms(report_window[0])}")
        else:
            print(f"  emit-window: {_describe_tv_entry_window(tv_window)}")
        if (not args.allow_trading_before_window and display_start is None
                and tv_first_bar is None):
            print("  emit-window: this window may hide an order placed before it opens; "
                  "an earlier start can come from inputs.json tv_served_range_ms or "
                  "metrics.json rangeProvenance.returnedRange.from.")
            # A limit or stop entry can rest many bars before TV's first fill:
            # the first run trades from the first loaded bar TradingView is
            # known to have computed and falls back to the window above.
            open_start = _tv_open_start(
                feed_ts, tv_window, None if tv_first_bar is None else tv_first_bar[0],
                bar_interval_ms)
            if open_start is not None:
                emit_window = (open_start.start_ms, tv_window.end_ms)
                signal_start_ms = tv_window.start_ms
                first_run_from = open_start.source
                print("  emit-window: the first run trades from "
                      f"{_fmt_utc_ms(open_start.start_ms)} = {open_start.source}, so an "
                      "order placed there or later and resting into TV's first entry bar "
                      f"is live; it runs again from {_fmt_utc_ms(tv_window.start_ms)} if "
                      "it enters before TV's first entry")
        if served_range is not None:
            print(f"  served-range: entries written from {_fmt_utc_ms(served_range[0])} "
                  f"to {_fmt_utc_ms(served_range[1])}, the chart range TradingView "
                  "served (inputs.json tv_served_range_ms), in place of TV's entry span")
    trade_start_ms = None
    if emit_window is not None and not args.allow_trading_before_window:
        if tv_window_used or args.disable_trading_before_window:
            trade_start_ms = emit_window[0]

    run_ohlcv = ohlcv_path   # the feed the engine reads (a declared magnifier's 1m feed)
    loop_timing = {}
    if args.runner == "docker":
        if args.trace_json is not None:
            sys.exit("error: --trace-json needs --emit-plots (deferred); not supported with --runner docker.")
        if args.fingerprint_json is not None:
            sys.exit("error: --fingerprint-json is not supported with --runner docker.")
        if run_kwargs.get("account_currency_fx_series") is not None:
            sys.exit(
                "error: --runner docker does not support timestamped "
                "account-currency FX; use --runner ctypes with a freshly "
                "built strategy library.")
        if run_kwargs.get("aux_security_finer_ohlcv_csv") is not None:
            sys.exit(
                "error: --runner docker does not support a second auxiliary "
                "request.security feed; use --runner ctypes with a freshly "
                "built strategy library.")
        if run_kwargs.get("native_security_feeds"):
            sys.exit(
                "error: --runner docker does not support native "
                "request.security feeds; use --runner ctypes with a freshly "
                "built strategy library.")
        if run_kwargs.get("probe_requests") is not None:
            sys.exit(
                "error: --runner docker does not support pinned request data "
                f"({REQUESTS_ROOT_ENV}); use --runner ctypes with a freshly "
                "built strategy library.")
        if args.realtime_tail is not None:
            sys.exit(
                "error: --runner docker does not support --realtime-tail; "
                "use --runner ctypes with a freshly built strategy library.")
        if args.probe_suppress_tail:
            sys.exit(
                "error: --runner docker does not support --probe-suppress-tail; "
                "use --runner ctypes with a freshly built strategy library.")
        if args.path_order is not None:
            sys.exit(
                "error: --runner docker does not support --path-order; "
                "use --runner ctypes with a freshly built strategy library.")
        if args.broker_state_hash:
            sys.exit(
                "error: --runner docker does not support --broker-state-hash; "
                "use --runner ctypes with a freshly built strategy library.")
        if args.dump_book is not None:
            sys.exit(
                "error: --runner docker does not support --dump-book; "
                "use --runner ctypes with a freshly built strategy library.")
        strat = None
        metadata_warning_state = {}
        # Retire the origin/calendar notices once a published image carries
        # the new reader. A declared magnifier still needs the ctypes runner.
        if (os.environ.get(MAGNIFIER_FEED_ENV) or os.environ.get(SESSION_CALENDAR_ENV)
                or os.environ.get(SESSION_CALENDARS_ENV)):
            print("note: --runner docker does not apply a declared bar magnifier or session calendar; "
                  "use --runner ctypes", file=sys.stderr)

        def run_engine(start_ms):
            return _run_via_docker(strategy_dir, ohlcv_path, params,
                                   {**run_kwargs, **request_bound}, start_ms, args.image,
                                   strict_metadata=getattr(args, "strict_metadata", False),
                                   metadata_warning_state=metadata_warning_state)
    else:
        so_path = find_strategy_lib(strategy_dir, args.so_name)
        strat = Strategy(so_path)
        if args.realtime_tail is not None:
            # Live-runtime tail (ABI v4, spec §3.1). strat is None only under
            # --runner docker, which already sys.exit's above when
            # --realtime-tail is set. Strategy.run's internal call is
            # hasattr-guarded, so a .so predating the export would otherwise
            # run to completion having silently ignored the flag -- for a
            # lane whose whole method is "does the flagged run differ from
            # the base run", a silently ignored flag makes every comparison
            # vacuously pass. Fail hard here, same as --broker-state-hash
            # below, and BEFORE strat.run() -- checking only after the run
            # (task-11 re-review, new finding 1) let a stale .so burn a full
            # backtest (minutes on the default feed) before exiting 1.
            if not hasattr(strat.lib, "strategy_set_realtime_tail"):
                sys.exit(
                    "error: --realtime-tail requires strategy_set_realtime_tail "
                    "(strategy.so predates ABI v4 spec section 3.1; rebuild the engine)")
        if args.broker_state_hash:
            # strat is None only under --runner docker, which already
            # sys.exit's above when --broker-state-hash is set -- so
            # reaching here means strat is the ctypes Strategy. A .so
            # predating the export would otherwise run to completion having
            # recorded nothing -- fail hard (like --realtime-tail above) and
            # BEFORE strat.run(), rather than after burning the backtest
            # time, so downstream consumers (e.g. the live-flags lane) never
            # have to wait out a doomed run.
            if not hasattr(strat.lib, "strategy_set_broker_state_hash_recording"):
                sys.exit(
                    "error: --broker-state-hash requires "
                    "strategy_set_broker_state_hash_recording (strategy.so predates "
                    "ABI v4 task 6; rebuild the engine)")
        if args.probe_suppress_tail:
            # Same rationale as --realtime-tail / --broker-state-hash above
            # (final review F8): strat.run's internal call is hasattr-guarded,
            # so a stale .so would otherwise run to completion having
            # silently ignored the flag. Fail hard here, BEFORE strat.run().
            if not hasattr(strat.lib, "strategy_set_probe_suppress_tail_logic"):
                sys.exit(
                    "error: --probe-suppress-tail requires "
                    "strategy_set_probe_suppress_tail_logic (strategy.so predates "
                    "ABI v4 spec section 3.2; rebuild the engine)")
        if args.path_order is not None:
            # Same rationale (final review F8).
            if not hasattr(strat.lib, "strategy_set_path_order"):
                sys.exit(
                    "error: --path-order requires strategy_set_path_order "
                    "(strategy.so predates ABI v4 spec section 3.3; rebuild the engine)")
        if strat.declares_bar_magnifier:
            # use_bar_magnifier = true: TradingView's window stays the chart
            # feed's (above); the engine's input may become the 1m feed.
            plan = _declared_magnifier_plan(params, ohlcv_path, run_kwargs)
            run_ohlcv, run_kwargs = plan.ohlcv_path, plan.run_kwargs
            print(f"  magnifier: {plan.status}: {plan.detail}")

        if args.fingerprint_json is not None:
            run_kwargs["fingerprint_settings"] = {}

        def run_engine(start_ms):
            loop_timing.clear()
            result = strat.run(run_ohlcv, params=params,
                               trace_enabled=args.trace_json is not None,
                               trade_start_time_ms=start_ms,
                               realtime_tail_horizon=args.realtime_tail,
                               probe_suppress_tail=args.probe_suppress_tail,
                               path_order=args.path_order,
                               broker_state_hash_recording=args.broker_state_hash,
                               dump_book=args.dump_book is not None,
                               loop_timing=loop_timing,
                               **request_bound,
                               **run_kwargs)
            if isinstance(result, _SinkReport):
                resources.callback(result.close)
            return result
    if tv_window_used:
        # The reference series' ORIGIN is TradingView's first computed bar when
        # the tape records it: that bar is declared to the engine as
        # series_origin_ms, whatever bar the window above opens on and wherever
        # the loaded feed starts. Classify the feeds after the magnifier
        # plan because a daily magnifier can install a native request feed.
        has_request_feed = (run_kwargs.get("aux_security_ohlcv_csv") is not None
                            or bool(run_kwargs.get("native_security_feeds")))
        has_probe_requests = run_kwargs.get("probe_requests") is not None
        origin_plan = _series_origin_plan(
            run_kwargs.get("syminfo_metadata"), tv_first_bar, feed_ts,
            chart_only=not (has_request_feed or has_probe_requests),
            request_feed_uses_origin=has_request_feed)
        feed_ts = []  # not kept beside the bars of the run
        run_kwargs["syminfo_metadata"] = origin_plan.metadata
        origin_declared = origin_plan.declared
        print(f"  series-origin: {origin_plan.detail}")
        if served_range is not None and has_request_feed:
            print(f"  served-range: request feed rows stamped from "
                  f"{_fmt_utc_ms(before_ms)} on are not handed to the engine")
    if args.runner == "docker" and origin_declared:
        print("note: --runner docker does not apply the declared series origin (the image "
              "takes it only with the request.security warm-up); use --runner ctypes",
              file=sys.stderr)
    def run_with_coverage(start_ms):
        try:
            return run_engine(start_ms)
        except RuntimeError as error:
            details = json.loads(getattr(error, "run_failure_args", "{}"))
            if "history_tick_coverage" in details:
                rows = json.loads(details["history_tick_coverage"])
                write_coverage(rows, str(error))
            raise

    report = run_with_coverage(trade_start_ms)
    if report.get("aux_security_finer_no_rows_before_end"):
        print("  served-range: second auxiliary request feed has no rows before the served range's end")
    if (signal_start_ms is not None and trade_start_ms is not None
            and trade_start_ms < signal_start_ms and report_window is not None):
        early = _entered_before_tv(report["trades"], report_window[0])
        if early is not None:
            # TradingView filled nothing before its first entry; a run that
            # entered before the tape's report bound is not TradingView's there,
            # so it runs as a warmed run does.
            print(f"  emit-window: the run from {first_run_from} entered at "
                  f"{_fmt_utc_ms(early)}, before TV's first entry, where TV filled "
                  f"nothing: run again from {_fmt_utc_ms(signal_start_ms)}")
            trade_start_ms = signal_start_ms
            emit_window = (signal_start_ms, emit_window[1])
            report = run_with_coverage(trade_start_ms)
    if isinstance(report, _SinkReport) and args.trade_reasons_csv is not None:
        sys.exit(
            "error: --trade-reasons-csv is not supported with report sink.")
    if isinstance(report, _SinkReport):
        # The final report only: a discarded rerun's sink is always unlinked.
        # Set before the outputs, so a probe that fails after this point still
        # leaves its file when the switch names it.
        report.sink.keep = _keep_report_sink(_probe_id(strategy_dir))
    if run_kwargs.get("report_terminal_quote") is not None:
        quote_result = report.get("report_terminal_quote") or {}
        quote_status = "APPLIED" if quote_result.get("applied") else "INERT"
        print(f"  magnifier: report-only native chart quote {quote_status}; "
              f"sha256 {run_kwargs.get('report_terminal_quote_source_sha256', '')}")
    raw_trade_count = len(report["trades"])
    if served_range is None:
        trades_to_write = _filter_trades_to_window(report["trades"], report_window)
    else:
        # A served end allows an entry on its last included bar. An earlier
        # feed bound still cuts entries half-open at that bound.
        served_start, served_end = served_range
        requested_end = run_kwargs.get("ohlcv_end_ms")
        end_exclusive = requested_end is not None and int(requested_end) < served_end
        if end_exclusive:
            served_end = int(requested_end)
        trades_to_write = _filter_trades_to_window(
            report["trades"], (served_start, served_end),
            end_exclusive=range_end_exclusive or end_exclusive)
    if tv_window_used and not _tv_tape_has_range_end_rows(strategy_dir, params):
        # The tape has no row for a position still open at the range end.
        trades_to_write = [t for t in trades_to_write if not t.get("open_at_end")]
    # The trades the verifier grades are the CSV's — run_strategy.py writes
    # no report JSON — and the summary line below counts what was written,
    # the range-end close rows among them.
    range_end_rows = sum(1 for t in trades_to_write if t.get("open_at_end"))
    if args.trade_reasons_csv is not None:
        missing = _missing_trade_reason_fields(trades_to_write)
        if missing:
            sys.exit(
                "error: --trade-reasons-csv requires report fields: "
                + ", ".join(missing))
    write_engine_trades_csv(
        trades_to_write, out_path, initial_capital=report.get("initial_capital"),
        pointvalue=run_kwargs.get("syminfo_pointvalue") or 1.0,
        fx=_effective_account_currency_fx_scalar(run_kwargs),
        fx_series=report.get("account_currency_fx_series", run_kwargs.get("account_currency_fx_series")))
    _write_tv_figures(out_path, report)
    if args.runner != "docker" and not hasattr(
            getattr(strat, "lib", None), "strategy_set_trade_totals_fd_v1"):
        print("  Cumulative PnL: library lacks trade totals; using the sum of listed profits.")
    if args.trade_reasons_csv is not None:
        args.trade_reasons_csv.parent.mkdir(parents=True, exist_ok=True)
        write_trade_reasons_csv(trades_to_write, args.trade_reasons_csv)
    diagnostics = report.get("diagnostics", {})
    if "history_tick_coverage" in diagnostics or expects_coverage or coverage_path.exists():
        write_coverage(diagnostics.get("history_tick_coverage"))
    run_warnings = report.get("diagnostics", {}).get("warnings")
    if args.trace_json is not None:
        trace_to_write = _filter_trace_to_window(report["trace"], emit_window)
        args.trace_json.parent.mkdir(parents=True, exist_ok=True)
        with args.trace_json.open("w", encoding="utf-8") as f:
            document = {
                "strategy": str(strategy_dir),
                "ohlcv": str(run_ohlcv),
                "emit_window": None if emit_window is None else {"start_ms": emit_window[0], "end_ms": emit_window[1]},
                "report_start_ms": None if report_window is None else report_window[0],
                "trace_names": report["trace_names"],
                "trace": trace_to_write,
            }
            if run_warnings:
                document["diagnostics"] = {"warnings": run_warnings}
            if isinstance(trace_to_write, _SinkRows):
                from run_json import _JSONRecordArray
                document["trace"] = _JSONRecordArray(lambda: iter(trace_to_write))
                document["trace_names"] = _JSONRecordArray(
                    lambda: iter(report["trace_names"]))
                _dump_harness_sink_json(document, f)
            else:
                json.dump(document, f)
    if args.realtime_tail is not None:
        # Receipt: a consumer (scripts/live_flags_lane.py) asserts this line
        # is present in a flagged run's stdout so a future regression that
        # silently no-ops the flag (e.g. an accidental hasattr-guard removal
        # upstream) shows up as a missing receipt, not a quiet P=0. The
        # strategy_set_realtime_tail hard-fail guard runs earlier, right
        # after `strat = Strategy(so_path)` and before strat.run(), so a
        # stale .so is caught before the (possibly multi-minute) backtest
        # rather than after it.
        print(f"realtime-tail: on horizon={args.realtime_tail}")
    if args.probe_suppress_tail:
        # Receipt (final review F8), same rationale/style as --realtime-tail
        # above: the strategy_set_probe_suppress_tail_logic hard-fail guard
        # runs earlier, right after `strat = Strategy(so_path)` and before
        # strat.run(), so a stale .so is caught before the run rather than
        # after a silently no-op'd flag.
        print("probe-suppress-tail: on")
    if args.path_order is not None:
        # Receipt (final review F8); the strategy_set_path_order hard-fail
        # guard runs earlier, same rationale as above.
        print(f"path-order: {args.path_order}")
    if args.broker_state_hash:
        # The strategy_set_broker_state_hash_recording hard-fail guard runs
        # earlier, right after `strat = Strategy(so_path)` and before
        # strat.run() -- see there for why. Reaching here means strat is the
        # ctypes Strategy (--runner docker already sys.exit's above when
        # --broker-state-hash is set) and the export is present.
        # Sibling of --trace-json when given (both are per-script-bar
        # debug arrays); otherwise sibling of the trades CSV output.
        bsh_path = ((args.trace_json.parent if args.trace_json is not None else out_path.parent)
                    / "broker_state_hash.json")
        bsh_path.parent.mkdir(parents=True, exist_ok=True)
        bsh_values = report["broker_state_hash"]
        bsh_times = report["equity_curve_time_ms"]
        # Self-describing: script_bars_processed lets a consumer verify
        # coverage without loading the trades CSV, and each entry pairs
        # its script-bar OPEN timestamp with the hash (hex, not a bare
        # JSON-Number, so no consumer can silently truncate a uint64 to
        # a JS-safe double). Invariant (Strategy.run/_report_to_dict):
        # len(bsh_values) == len(bsh_times) whenever recording was on.
        if len(bsh_times) != len(bsh_values):
            raise RuntimeError("broker-state hashes and equity timestamps differ in length")
        entry_count = len(bsh_values)
        def entries_iter():
            # With a sink, two readers are live here at once (E and H): each
            # _SinkRows pass opens its own SinkReader on the sink's real path,
            # so their offsets are independent on every platform.
            return ({"time_ms": timestamp, "hash": format(value, "016x")}
                    for timestamp, value in zip(bsh_times, bsh_values))
        with bsh_path.open("w", encoding="utf-8") as f:
            document = {
                "strategy": str(strategy_dir),
                "ohlcv": str(run_ohlcv),
                "script_bars_processed": report["script_bars_processed"],
                "entries": None,
            }
            if isinstance(bsh_values, _SinkRows):
                from run_json import _JSONRecordArray
                document["entries"] = _JSONRecordArray(entries_iter)
                _dump_harness_sink_json(document, f)
            else:
                document["entries"] = list(entries_iter())
                json.dump(document, f)
        print(f"  broker-state-hash: wrote {entry_count} entries to {bsh_path}")
    if args.dump_book is not None:
        # strat is None only under --runner docker, which sys.exit's above
        # when --dump-book is set. A .so predating the exports still runs
        # (the accessors are hasattr-guarded) but has no book to read --
        # warn rather than write an empty, misleading file.
        if strat.IntentRowV1 is None:
            print("  dump-book: WARNING -- strategy.so predates "
                  "strategy_pending_order_layout (rebuild the engine); "
                  f"skipping {args.dump_book}", file=sys.stderr)
        else:
            book = report.get("pending_orders", [])
            args.dump_book.parent.mkdir(parents=True, exist_ok=True)
            with args.dump_book.open("w", encoding="utf-8") as f:
                json.dump({
                    "strategy": str(strategy_dir),
                    "ohlcv": str(run_ohlcv),
                    "struct_version": PENDING_ORDER_STRUCT_VERSION,
                    # The runtime's own field table, so a consumer can tell
                    # which fields this engine build emitted.
                    "layout": [
                        {"name": n, "type": t, "offset": o, "size": z}
                        for n, t, o, z in strat.pending_order_layout
                    ],
                    "count": len(book),
                    "orders": book,
                    # ABI v4 task 8: the position scalars the derived
                    # values were resolved against (None on a .so that
                    # predates strategy_position_avg_price & co.).
                    "position": report.get("position"),
                }, f)
            print(f"  dump-book: wrote {len(book)} resting order(s) to {args.dump_book}")
    if args.fingerprint_json is not None:
        if strat is None:
            raise RuntimeError("NEEDS native engine provenance for --fingerprint-json")
        if "applied_inputs" not in report:
            raise RuntimeError("NEEDS inputs applied by this run for --fingerprint-json")
        inputs_applied = report["applied_inputs"]
        try:
            cpp_path = strategy_dir / "generated.cpp"
            overrides_applied = {
                str(k): _strategy_override_text(v)
                for k, v in (run_kwargs.get("strategy_overrides") or {}).items()
            }
            runtime_kwargs = dict(run_kwargs)
            if runtime_kwargs.get("bar_magnifier") is None:
                runtime_kwargs["bar_magnifier"] = strat.declares_bar_magnifier
            if report.get("aux_security_source_feed_sha256"):
                runtime_kwargs["aux_security_source_feed_sha256"] = \
                    report["aux_security_source_feed_sha256"]
            if report.get("aux_security_finer_source_feed_sha256"):
                runtime_kwargs["aux_security_finer_source_feed_sha256"] = \
                    report["aux_security_finer_source_feed_sha256"]
            if report.get("native_security_feeds"):
                runtime_kwargs["native_security_feeds"] = report["native_security_feeds"]
            if report.get("account_currency_fx_series"):
                runtime_kwargs["account_currency_fx_series"] = report["account_currency_fx_series"]
            runtime = build_runtime_provenance(runtime_kwargs, trade_start_ms)
            if report.get("probe_requests"):
                runtime["requests"] = report["probe_requests"]
            provenance = build_provenance(
                engine_version(strat.lib),
                cpp_path if cpp_path.exists() else None,
                False,  # run_strategy.py drives a prebuilt .so; no transpile this run
                inputs_applied,
                overrides_applied,
                runtime,
                source_feed_sha256=report.get("source_feed_sha256"),
            )
            provenance["strategy"] = _fingerprint_strategy(
                cpp_path, run_kwargs["fingerprint_settings"], overrides_applied)
            fp = build_fingerprint(provenance)
            args.fingerprint_json.parent.mkdir(parents=True, exist_ok=True)
            with args.fingerprint_json.open("w", encoding="utf-8") as f:
                json.dump(fp, f, indent=2)
            print(f"  fingerprint -> {args.fingerprint_json} ({fp['digest']})")
        except Exception as e:
            raise RuntimeError(f"NEEDS requested fingerprint: {e}") from e
    if isinstance(report, _SinkReport):
        # Every output is written; the sink is still open (the ExitStack
        # closes it after this function returns), so the canary can still
        # stat and re-read the file. A failure here fails the probe before
        # the summary line below can read like a success.
        _sink_canary(_probe_id(strategy_dir), report)
    elapsed = time.time() - started

    try:
        rel = strategy_dir.relative_to(REPO_ROOT)
    except ValueError:
        rel = strategy_dir
    print(
        f"{rel}: "
        f"{len(trades_to_write)} trades"
        f"{'' if raw_trade_count == len(trades_to_write) else f' ({raw_trade_count} raw)'}"
        f"{f' ({range_end_rows} range-end)' if range_end_rows else ''}, "
        f"net_profit={report['net_profit']:.2f}, "
        f"bars={report['input_bars_processed']}, "
        f"{elapsed:.2f}s -> {out_path.name}"
    )
    if "engine_loop_seconds" in loop_timing:
        loop_s = loop_timing["engine_loop_seconds"]
        print(f"engine.loop: {loop_s:.6f}s")
    if run_warnings:
        print("diagnostics.warnings: " + json.dumps(run_warnings, separators=(",", ":")))
    return 0


def _dump_harness_sink_json(document, destination):
    """Stream diagnostic arrays with json.dump's existing default whitespace."""
    from run_json import _JSONRecordArray

    destination.write("{")
    for index, (key, value) in enumerate(document.items()):
        if index:
            destination.write(", ")
        destination.write(json.dumps(key))
        destination.write(": ")
        if isinstance(value, _JSONRecordArray):
            destination.write("[")
            for row_index, row in enumerate(value.records()):
                if row_index:
                    destination.write(", ")
                json.dump(row, destination)
            destination.write("]")
        else:
            json.dump(value, destination)
    destination.write("}")


def _read_by_library(library, stream, start_ms, end_ms, *, whole=None):
    """What _read_ohlcv returns, in one pass by the reader in the strategy library (read_csv_bars
    in the harness folder's pf_bars.py). None when there is no such reader, or this file is one for
    _read_ohlcv; the stream stands at its start then. An auxiliary file comes with ``whole``, which
    gets its bytes."""
    if library is None or HARNESS_DIR is None:
        return None
    if str(HARNESS_DIR) not in sys.path:
        sys.path.insert(0, str(HARNESS_DIR))
    try:
        from pf_bars import read_csv_bars
    except ImportError:
        return None
    read = read_csv_bars(library, stream.buffer, _parse_ohlcv_timestamp, marked=whole is not None,
                         whole=whole, first_ms=start_ms, last_ms=end_ms)
    if read is None:
        return None
    count = len(read[0]) // ctypes.sizeof(BarC)
    return (BarC * count).from_buffer(read[0]), count, read[1], True


def _trade_rows(trades, count):
    """The fields of each trade of the report, in the order of TradeC."""
    if not count:
        return ()
    # Python pads between the fields as C does; the last code pads the end.
    fields = "".join(kind._type_ for _name, kind in TradeC._fields_) + "0q"
    block = (TradeC * count).from_address(ctypes.addressof(trades.contents))
    return struct.iter_unpack(fields, block)


def _equity_times(points, count):
    """The time of each point of the equity curve."""
    if not count:
        return []
    block = (EquityPointC * count).from_address(ctypes.addressof(points.contents))
    numbers = memoryview(block).cast("B").cast("q")
    return numbers[EquityPointC.time_ms.offset // 8::ctypes.sizeof(EquityPointC) // 8].tolist()


# How many trades the writer of the trade lists takes at once.
_TRADES_IN_A_BLOCK = 256


def _trade_blocks(numbered):
    block = []
    for trade in numbered:
        block.append(trade)
        if len(block) == _TRADES_IN_A_BLOCK:
            yield block
            block = []
    if block:
        yield block


def _utc_minutes(times):
    """_fmt_time_utc for each time of a block. Trades of the same day share its text."""
    days, texts = {}, []
    for time_ms in times:
        day, rest = divmod(time_ms, 86_400_000)
        if day not in days:
            days[day] = _fmt_time_utc(day * 86_400_000)[:-len("00:00")]
        texts.append(f"{days[day]}{rest // 3_600_000:02}:{rest // 60_000 % 60:02}")
    return texts


def _trade_cells(column, numbers):
    """One column of a block three times: fixed decimals, full precision, TradingView's digits."""
    shown = _tv_numbers(numbers, _TV_NUMBER_BITS[column])
    if column == "Net PnL %":
        percent = ("%.4f " * len(numbers) % tuple(numbers)).split()
        return percent, percent, shown
    if column == "Qty":
        fixed = list(map(format_trade_qty, numbers))
    else:
        fixed = ("%.6f " * len(numbers) % tuple(numbers)).split()
    return fixed, list(map(repr, numbers)), shown


def _tv_numbers(numbers, bits):
    """_tv_number for each number of a column."""
    if bits == 32:
        from array import array

        # The shortest text that reads back the same float, as _tv_number finds it.
        numbers, tries = array("f", numbers).tolist(), []
        for digits in (6, 7, 8):
            texts = (f"%.{digits}g " * len(numbers) % tuple(numbers)).split()
            tries += texts, array("f", map(float, texts))
        texts = [six if a == number else seven if b == number else eight if c == number
                 else f"{number:.9g}"
                 for number, six, a, seven, b, eight, c in zip(numbers, *tries)]
    else:
        texts = [text[:-2] if text.endswith(".0") else text for text in map(repr, numbers)]
    # A zero, an exponent and a number that is missing or too large are left to _tv_number.
    return [_tv_number(number, bits) if not number or "e" in text or "n" in text else text
            for number, text in zip(numbers, texts)]


if __name__ == "__main__":
    try:
        sys.exit(main())
    except _OhlcvTimestampError as error:
        sys.exit(f"error: {error}")
    except (RuntimeError, LotGridError) as error:
        # The run-failure code precedes the traceback; keep the original text.
        if getattr(error, "run_failure_code", None):
            print(f"run failure code: {error.run_failure_code}", file=sys.stderr)
        raise
