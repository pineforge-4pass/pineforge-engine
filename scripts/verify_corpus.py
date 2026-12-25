#!/usr/bin/env python3
"""Verify a strategy in the corpus against TradingView's exported trades.

Reads `tv_trades.csv` and `engine_trades.csv` from a strategy folder under
`corpus/` and compares them trade by trade.

Excellent: our list of trades is TradingView's list. Every trade that
TradingView prints stands in ours with the same side, the same bars, the same
entry price, the same exit price and the same size; none is missing and none is
extra. A profit agrees to half a cent, because TradingView prints whole cents;
above about 130,000 it no longer keeps every cent, and there it is the same
number as TradingView keeps.

A list with any difference gets one of the grades below, by the percentiles of
the differences, and the first trade that differs is named with both values.
For these grades entries are paired by exact time and direction within the
entry-price gate. This mirrors the canonical corpus summary used by the runtime
docs: it applies common-window edge trimming, honours per-strategy metadata,
and reports the five parity labels used in the corpus README.

Below the best grade, prices are judged in ticks, profits in the money of a
tick and sizes in quantity steps. A strategy names these units in its `inputs.json`; one that
runs on the corpus's own market takes the missing ones from `market.json` at
the top of the corpus. A strategy of the corpus on other prices has to name all
three, or the check stops with its name. A folder outside a corpus, or in one
without that file, is judged in percent where a unit is missing, and the result
says so.

`--all` covers the reference-tier categories (`basic/`, `community/`,
`validation/` — whichever exist in this checkout). The `parity-anomalies/` category is a home
for probes that *deliberately* surface TV-side non-determinism (engine is
correct, divergence is documented in `pineforge-utils/parity-anomalies/`);
it is excluded from `--all` by default so it doesn't mask as a regression.
Use `--include-anomalies` to fold it into the same sweep, or run it
explicitly with `--category parity-anomalies`.

Usage:
  scripts/verify_corpus.py corpus/basic/greedy           # one strategy
  scripts/verify_corpus.py --all                         # all reference strategies
  scripts/verify_corpus.py --all --include-anomalies     # + parity-anomalies/
  scripts/verify_corpus.py --category validation         # one category
  scripts/verify_corpus.py --category parity-anomalies   # anomaly probes only
  scripts/verify_corpus.py corpus/... --show-diffs 5     # the first 5 trades that differ
"""
from __future__ import annotations

import argparse
import csv
import json
import re
import struct
import sys
from collections import Counter
from collections.abc import Iterable
from copy import deepcopy
from dataclasses import dataclass, field
from datetime import datetime, timezone, timedelta
from decimal import Decimal, InvalidOperation
from fractions import Fraction
from math import isfinite
from pathlib import Path

from parity_paths import resolve_paths

# THIS FILE IS THE CANONICAL PARITY RUBRIC (single source of truth).
# pineforge-utils/validator/validate.py and any other comparator must track
# THESE thresholds/semantics, not the other way around.
#
# The best grade knows no limits: every trade has to be the same
# (compare_every_trade). The limits here are for the grades below it, and those
# of the two profiles mark in the report which percentiles lie close.
#
# Prices are judged in ticks, profits in the money of a tick for the size of
# the trade. Their shares (*_DELTA) judge only where the unit is missing, and
# the report keeps its percentages. Pairing, split entries, the time window and
# the cent amounts have no unit.
# Two profiles available:
#  - STRICT: every strategy without a trailing exit.
#  - PRODUCTION: auto-applied when strategy.pine uses any trail_* parameter on
#    strategy.exit. It has the strict limits, so that none milder is left here.
STRICT_COUNT_DELTA = 0.01      # 1.0%
STRICT_ENTRY_DELTA = 0.0001    # 0.01%
# Fills lie on the tick grid, so two prices of one fill can't lie more than
# half a tick apart, however many decimals each list prints.
STRICT_ENTRY_TICKS = Fraction(1, 2)
STRICT_EXIT_DELTA  = 0.0001    # 0.01%
STRICT_EXIT_TICKS = Fraction(1, 2)  # as for the entry
STRICT_PNL_DELTA   = 0.01      # 1.0%
# The money of half a tick for the trade's size, once per trade and not once
# per price: both prices have a limit of their own.
STRICT_PNL_TICKS = Fraction(1, 2)

PRODUCTION_COUNT_DELTA = STRICT_COUNT_DELTA
PRODUCTION_ENTRY_DELTA = STRICT_ENTRY_DELTA
PRODUCTION_ENTRY_TICKS = STRICT_ENTRY_TICKS
PRODUCTION_EXIT_DELTA  = STRICT_EXIT_DELTA
PRODUCTION_EXIT_TICKS = STRICT_EXIT_TICKS
PRODUCTION_PNL_DELTA   = STRICT_PNL_DELTA
PRODUCTION_PNL_TICKS = STRICT_PNL_TICKS

# The second grade is as many times wider in ticks as it is in shares: 10
# times for the entry, 50 times for the exit, 100 times for the profit.
STRONG_COUNT_DELTA = 0.06
STRONG_ENTRY_DELTA = 0.001
STRONG_ENTRY_TICKS = 5
STRONG_EXIT_DELTA  = 0.005
STRONG_EXIT_TICKS = 25
STRONG_PNL_DELTA   = 1.0
STRONG_PNL_TICKS = 50

# Coverage gate — matched trades as a fraction of ALL closed TV trades (the
# interior-trimmed full export, NOT the self-selected common match window).
# Every other gated metric is computed inside a window derived from the
# matches themselves, so without this gate a run that reproduces almost
# nothing can grade top-tier on the sliver it happened to reproduce
# (observed in production: 'excellent' at 0.9% real coverage).
COVERAGE_EXCELLENT = 0.99
COVERAGE_STRONG    = 0.95
COVERAGE_MODERATE  = 0.75

# The qty-normalized PnL comparison exists to absorb tiny equity-compounding
# sizing drift between two independently compounded simulations. Unbounded,
# it would also absorb arbitrarily large position-sizing bugs (any wrong qty
# with correct prices rescales into a perfect PnL match), so the rescue only
# applies when the sizing drift itself is small.
QTY_NORM_BAND = 0.02  # |tv_qty/eng_qty - 1| <= 2%
# Sizes are whole steps, so more than half a step apart is another size: it is
# wrong, and its profit isn't compared per unit. Where the step is missing, the
# band above judges the profit, and the size has to be equal.
QTY_NORM_STEPS = Fraction(1, 2)

# What a missing unit changes. Said with every grade.
MISSING_UNIT_REMARKS = {
    "mintick": "mintick missing: prices and profits judged in percent",
    "point_value": "point_value missing: profits judged in percent",
    "qty_step": ("qty_step missing: only equal sizes are right, "
                 "profits compared per unit up to 2% apart in size"),
}

# Scan strings and comments together so markers inside a string stay literal.
_PINE_NON_CODE_PATTERN = re.compile(
    r"//[^\r\n]*|/\*.*?\*/"
    r"|(?P<quote>\"\"\"|'''|\"|')(?:\\.|(?!(?P=quote))[^\\])*(?P=quote)",
    re.DOTALL,
)
_TRAIL_PATTERN = re.compile(r"\btrail_(?:points|offset|price)\s*:?=(?![=>])")

# Exclude scratch trades from P&L p90: those below one cent. The rounding
# allowance below is half a cent.
PNL_NEAR_ZERO_USD = 0.01
# TradingView's exported Net PnL column is rounded to cents. For sub-dollar
# trades, the last half-cent of CSV quantization can look like a multi-percent
# relative PnL miss even when entry, exit, qty and commission are all exact.
TV_PNL_ROUNDING_EPSILON_USD = 0.005

# MAE and MFE are REPORT-ONLY (not gated). Both excursions depend on the
# intrabar price path, which TV sources from finer (1m/tick) data than the
# local OHLC feed can resolve — gating on them punishes data resolution,
# not engine correctness. Regression classes a MAE gate would have caught
# (sign flip ~200%, per-unit-vs-total qty ~50%) remain visible in the
# report-only section; treat large report-only MAE/MFE drift as a
# diagnostic lead, not a tier verdict.


def detect_parity_profile(pine_source: str) -> str:
    """Return 'production' for a trailing assignment in code, else 'strict'."""
    cleaned = _PINE_NON_CODE_PATTERN.sub(" ", pine_source)
    return "production" if _TRAIL_PATTERN.search(cleaned) else "strict"


def parity_for_profile(profile: str) -> dict:
    """Return a fresh threshold dict for the given profile name."""
    if profile == "production":
        return {
            "count": PRODUCTION_COUNT_DELTA,
            "entry": PRODUCTION_ENTRY_DELTA,
            "exit":  PRODUCTION_EXIT_DELTA,
            "pnl":   PRODUCTION_PNL_DELTA,
        }
    return {
        "count": STRICT_COUNT_DELTA,
        "entry": STRICT_ENTRY_DELTA,
        "exit":  STRICT_EXIT_DELTA,
        "pnl":   STRICT_PNL_DELTA,
    }


def resolve_profile(strategy_dir: Path, meta: dict) -> str:
    """Resolve the parity profile for a strategy: inputs.json wins, then auto-detect."""
    forced = str(meta.get("parity_profile", "")).lower()
    if forced in {"strict", "production"}:
        return forced
    pine_path = strategy_dir / "strategy.pine"
    if pine_path.is_file():
        try:
            return detect_parity_profile(pine_path.read_text(encoding="utf-8"))
        except OSError:
            return "strict"
    return "strict"


def interior_time_bounds(
    trim_bars: int,
    warmup_bars: int,
    ohlcv_first_ms: int | None,
    ohlcv_last_ms: int | None,
    bar_ms: int,
) -> tuple[int, int] | None:
    """Return [lo_ms, hi_ms] window for 'interior' entries, or None if trivial.

    Backport of pineforge-utils/validator/validate.py::interior_time_bounds.
    ``trim_bars`` symmetrically excludes edge bars from BOTH ends; ``warmup_bars``
    is an extra asymmetric lead pad. If the OHLCV span is unknown (no source
    csv next to the probe), returns None — we then skip interior trimming and
    rely on the headline stats.
    """
    if trim_bars <= 0 and warmup_bars <= 0:
        return None
    if ohlcv_first_ms is None or ohlcv_last_ms is None or bar_ms <= 0:
        return None
    lead_pad = (trim_bars + max(0, warmup_bars)) * bar_ms
    tail_pad = trim_bars * bar_ms
    lo = ohlcv_first_ms + lead_pad
    hi = ohlcv_last_ms - tail_pad
    if lo >= hi:
        return None
    return lo, hi


def is_interior(entry_ms: int, bounds: tuple[int, int] | None) -> bool:
    if bounds is None:
        return True
    lo, hi = bounds
    return lo <= entry_ms <= hi


def _ohlcv_span_ms(
    strategy_dir: Path, *, ohlcv_csv: str | None = None,
) -> tuple[int | None, int | None, int]:
    """Best-effort: read first/last timestamps + bar interval from an OHLCV csv.

    Uses the declared ``ohlcv_csv`` or looks for ``ohlcv.csv``, ``data.csv``
    or ``candles.csv`` next to strategy.pine. Returns the inferred
    (first_ms, last_ms, bar_ms);
    any of these may be None/0 if unavailable, in which case interior trimming
    is skipped.
    """
    if ohlcv_csv is not None:
        candidates = [(strategy_dir / ohlcv_csv).resolve()]
    else:
        candidates = [strategy_dir / n for n in ("ohlcv.csv", "data.csv", "candles.csv")]
    csv_path = next((p for p in candidates if p.is_file()), None)
    if csv_path is None:
        return None, None, 0
    try:
        with csv_path.open(encoding="utf-8-sig") as f:
            reader = csv.reader(f)
            header = next(reader, None)
            if not header:
                return None, None, 0
            # Find a timestamp-like column.
            ts_idx = None
            for i, name in enumerate(header):
                if name.strip().lower() in {"timestamp", "time", "ts", "open_time"}:
                    ts_idx = i
                    break
            if ts_idx is None:
                return None, None, 0
            first = None
            second = None
            last = None
            for row in reader:
                if not row:
                    continue
                try:
                    v = int(float(row[ts_idx]))
                except (ValueError, IndexError):
                    continue
                if first is None:
                    first = v
                elif second is None:
                    second = v
                last = v
            bar_ms = (second - first) if (first is not None and second is not None) else 0
            # Infer seconds only when both endpoints fit in ten digits.
            # Magnitude alone cannot distinguish the units near the epoch.
            if first is not None and last is not None and max(abs(first), abs(last)) < 10**10:
                first *= 1000
                if last is not None:
                    last *= 1000
                if bar_ms:
                    bar_ms *= 1000
            return first, last, bar_ms
    except OSError:
        return None, None, 0

# Margin after the last matched entry in the common comparison window.
MATCH_WINDOW_SECONDS = 3600    # 1 hour
ENTRY_PRICE_GATE_RATIO = 0.0015
_DECIMAL_ENTRY_PRICE_GATE_RATIO = Fraction(str(ENTRY_PRICE_GATE_RATIO))

# TradingView "Date and time" columns are bare wall-clock strings with no
# timezone marker. They reflect the chart's display timezone at export.
# The corpus in this repo was exported with the chart set to Asia/Taipei
# (UTC+8). Engine CSVs are emitted in UTC. Override at parse time if your
# own re-exports use a different chart timezone.
TV_CSV_TZ_OFFSET_HOURS = 8     # Asia/Taipei
ENGINE_CSV_TZ_OFFSET_HOURS = 0 # UTC

TV_TZ_BY_NAME = {
    "utc_plus_8": 8,
    "asia_taipei": 8,
    "utc": 0,
}


@dataclass
class TradePair:
    direction: str        # 'long' / 'short'
    entry_time: int       # unix seconds
    entry_price: float
    exit_time: int        # unix seconds
    exit_price: float
    qty: float
    pnl: float
    trade_num: int = 0
    # TradingView's entry-side ``Signal`` identifies the broker instruction
    # that opened this physical trade.  It is intentionally report/oracle
    # provenance rather than an alignment key: engine CSVs historically omit
    # it, but distinct non-empty TV signals prove that equal-time/equal-price
    # rows are independent entries and must not be fragment-consolidated.
    entry_signal: str = ""
    # Engine-only physical-entry provenance. New PineForge runners export the
    # unique intent row incarnation that created the lot; every partial-close
    # fragment of that lot retains the same value. This must not reuse Signal:
    # TradingView's Signal column can contain a user-visible comment rather
    # than the Pine entry ID. Empty means the engine artifact cannot prove
    # physical multiplicity at a TV-proven collision key.
    entry_identity: str = ""
    # Report-only fields (compared but NOT gated — see the field-coverage
    # disclosure). pnl_pct is in percent, or None when the export carries no
    # percent for the trade: a missing percent is "not observed", never 0.0,
    # and the report-only delta skips a pair with a None side. mfe/mae are
    # TOTAL USD excursions ((price diff) * qty, summed over pyramid entries)
    # in TV's export convention: mfe (favorable) >= 0, mae (adverse) <= 0.
    pnl_pct: float | None = None
    mfe: float = 0.0
    mae: float = 0.0
    # The exit leg is a mark of a position still open at the range's end,
    # not a fill: a date-only TradingView tape says so with Signal "Open"
    # on the exit row; the engine says so in the exit row's trailing
    # ``Engine range-end`` column (ENGINE_RANGE_END_COLUMN; its range-end
    # close, ``open_at_end``). pair_range_end_marks pairs the two marks of
    # one lot before any other comparison sees them.
    open_mark: bool = False
    # The name that the list prints on the exit row, None where the list has no
    # such column. TradingView's newer lists print none at all for a position
    # that is still open, and one for every order that closed a position, even
    # when the script named it with a space (_still_open_rows).
    exit_signal: str | None = None


@dataclass
class VerificationResult:
    """Canonical structured parity analysis for one corpus strategy.

    ``verify_one`` is intentionally only a presentation wrapper around this
    object.  Report generators must consume :func:`analyze_strategy` instead
    of copying the rubric; otherwise a new gate can silently change CLI tiers
    without changing the generated validation report.
    """

    strategy_dir: Path
    rel: str
    label: str
    profile: str = "n/a"
    notes: str = ""
    tv_path: Path | None = None
    eng_path: Path | None = None
    tv_exists: bool = True
    eng_exists: bool = True
    no_aligned_trades: bool = False
    tv_count: int = 0
    eng_count: int = 0
    tv_raw_count: int = 0
    eng_raw_count: int = 0
    matched_count: int = 0
    gating_matched_count: int = 0
    tv_gate_count: int = 0
    eng_gate_count: int = 0
    count_delta: float = 0.0  # Gross unmatched count / larger gated pool size.
    count_abs_delta: int = 0  # Unmatched TV trades plus unmatched engine trades.
    net_count_abs_delta: int = 0  # Report-only absolute difference of pool sizes.
    gross_unmatched_count: int = 0  # Alias of the canonical count_abs_delta.
    entry_p90: float = 0.0
    exit_p90: float = 0.0
    pnl_p90: float = 0.0
    coverage: float = 0.0
    unmatched_total: int = 0
    coverage_tv_count: int = 0
    trim_bars: int = 0
    warmup_bars: int = 0
    bounds: tuple[int, int] | None = None
    # Where the common comparison window starts (_common_window_ms):
    # "served_range" at the start of the range TradingView served, as the
    # reference records it (tv_served_range_ms); "first_match" at the first
    # pair's entry, the fallback without a recorded range. None when nothing
    # paired and the two lists are compared whole.
    common_window_start: str | None = None
    count_ok: bool = False
    qty_ok: bool = field(default=True, repr=False)
    entry_ok: bool = False
    exit_ok: bool = False
    pnl_ok: bool = False
    coverage_ok: bool = False
    distinct_entry_identity_ok: bool = True
    distinct_entry_mismatches: int = 0
    unmatched_in_window: int = 0
    # Range-end mark pairs (pair_range_end_marks): a TV "Open" row and the
    # engine's marked range-end row of the same lot. Each pair is a matched
    # trade — it counts, it covers, its entry is gated — but its exit and
    # P&L are a mark against a mark and never enter a gated statistic or a
    # percentile. The P&L agreement is reported at TradingView's precision
    # (cents): how many pairs agree, and the largest miss in USD.
    open_mark_pairs: int = 0
    open_mark_pnl_cent_exact: int = 0
    open_mark_pnl_max_abs_usd: float = 0.0
    entry_p100: float = 0.0
    exit_p100: float = 0.0
    pnl_p100: float = 0.0
    qty_p100: float = 0.0
    pnlpct_p100: float = 0.0
    mfe_p90: float = 0.0
    mae_p90: float = 0.0
    matched: list[tuple[TradePair, TradePair]] = field(default_factory=list, repr=False)
    open_mark_matched: list[tuple[TradePair, TradePair]] = field(default_factory=list, repr=False)
    entry_deltas: list[float] = field(default_factory=list, repr=False)
    exit_deltas: list[float] = field(default_factory=list, repr=False)
    pnl_deltas: list[float] = field(default_factory=list, repr=False)
    qty_deltas: list[float] = field(default_factory=list, repr=False)
    qty_mismatches: list[dict[str, float | int]] = field(default_factory=list, repr=False)
    pnlpct_deltas: list[float] = field(default_factory=list, repr=False)
    # Applied profile policy; early returns never reach the metric gates.
    grading_policy: dict | None = field(default=None, repr=False)
    comparison_status: dict[str, str] = field(default_factory=dict)
    units_absent: list[str] = field(default_factory=list)
    # Every trade of both lists as printed (compare_every_trade). This alone,
    # with the entries that TradingView proves to be two, decides "excellent".
    every_trade: TradeComparison | None = field(default=None, repr=False)
    # Why whole parts of the lists differ (_range_hints), one sentence each.
    range_hints: list[str] = field(default_factory=list)
    # Trades left out on either side because the tape was cut before they ended.
    cut_rows: list[tuple[str, TradePair]] = field(default_factory=list, repr=False)
    # What was judged otherwise because something is missing, one sentence each.
    remarks: list[str] = field(default_factory=list)

    @property
    def tier(self) -> str:
        return self.label

    @property
    def every_trade_ok(self) -> bool:
        """Whether both lists hold the same trades."""
        return self.every_trade is not None and not self.every_trade.differences

    @property
    def eng_common_window_trimmed_count(self) -> int | None:
        """Logical engine entries excluded by the common clip, before the bar trim."""
        if not self.tv_exists or not self.eng_exists:
            return None
        return self.eng_raw_count - self.eng_count

    def report_row(self) -> dict:
        """Return the canonical report-facing fields without re-analysis.

        Observation counts describe the effective metric arrays, including
        any FIFO schedule replacement, rather than a shared trade population.
        Missing means no eligible metric observations, not missing CSV cells.
        Legacy p90 fields retain their numeric empty default; p100 is None
        when unobserved, so an observed zero worst delta remains distinct.
        """
        metric_observations = {
            "entry": len(self.entry_deltas),
            "exit": len(self.exit_deltas),
            "pnl": len(self.pnl_deltas),
        }
        row = {
            "slug": self.strategy_dir.name,
            "rel": self.rel,
            "tier": self.label,
            "tv": self.tv_count,
            "eng": self.eng_count,
            "matched": self.matched_count,
            "count_delta": self.count_delta,
            "count_abs_delta": self.count_abs_delta,
            "net_count_abs_delta": self.net_count_abs_delta,
            "gross_unmatched_count": self.gross_unmatched_count,
            "entry_p90": self.entry_p90,
            "exit_p90": self.exit_p90,
            "pnl_p90": self.pnl_p90,
            "entry_p100": self.entry_p100 if metric_observations["entry"] else None,
            "exit_p100": self.exit_p100 if metric_observations["exit"] else None,
            "pnl_p100": self.pnl_p100 if metric_observations["pnl"] else None,
            "distinct_entry_identity_ok": self.distinct_entry_identity_ok,
            "distinct_entry_mismatches": self.distinct_entry_mismatches,
            "profile": self.profile,
            "grading_policy": deepcopy(self.grading_policy),
            "unitsAbsent": list(self.units_absent),
            "metric_observations": metric_observations,
            "metric_missing": {
                metric: count == 0 for metric, count in metric_observations.items()
            },
            "tv_exists": self.tv_exists,
            "eng_exists": self.eng_exists,
            "no_aligned_trades": self.no_aligned_trades,
            "notes": self.notes,
            "eng_common_window_trimmed_count": self.eng_common_window_trimmed_count,
            "common_window_start": self.common_window_start,
        }
        if self.every_trade is not None:
            differences = self.every_trade.differences
            row["every_trade"] = {
                "ok": self.every_trade_ok,
                "rows": self.every_trade.tv_rows,
                "equal": self.every_trade.equal_rows,
                "different": len(differences),
                "only_in_ours": self.every_trade.only_ours,
                "ours_outside_the_range": self.every_trade.outside_rows,
                "first": differences[0].said if differences else None,
            }
        if self.qty_mismatches:
            row["qty_ok"] = self.qty_ok
            row["qty_mismatch_count"] = len(self.qty_mismatches)
            row["qty_mismatches"] = deepcopy(self.qty_mismatches)
        if self.comparison_status:
            row["comparisonStatus"] = self.comparison_status.copy()
        return row


def tv_tzinfo(meta: dict):
    """Resolve the TV export timezone to a tzinfo.

    Accepts the legacy fixed-offset aliases (utc / utc_plus_8 / asia_taipei) AND
    any IANA zone name (e.g. 'America/New_York', 'Europe/London') so DST-bearing
    exchanges parse correctly — a fixed integer offset silently mis-aligns trades
    across a DST transition (e.g. US equities flip UTC-4 -> UTC-5 in November).
    """
    name = str(meta.get("tv_trades_csv_tz", "")).strip()
    low = name.lower()
    if low in TV_TZ_BY_NAME:
        return timezone(timedelta(hours=TV_TZ_BY_NAME[low]))
    if not name:
        return timezone(timedelta(hours=TV_CSV_TZ_OFFSET_HOURS))  # Asia/Taipei
    from zoneinfo import ZoneInfo, ZoneInfoNotFoundError
    try:
        return ZoneInfo(name)
    except (ZoneInfoNotFoundError, ValueError) as exc:
        raise ValueError(f"unresolved tv_trades_csv_tz: {name!r}") from exc


def parse_dt(s: str, tz) -> int:
    """Parse 'YYYY-MM-DD HH:MM' (wall time in tz) as unix seconds (UTC).

    ``tz`` is any datetime.tzinfo — a fixed timezone(...) or a DST-aware
    zoneinfo.ZoneInfo. localizing the naive wall clock then taking .timestamp()
    yields the correct POSIX instant including DST.
    """
    return int(datetime.strptime(s, "%Y-%m-%d %H:%M").replace(tzinfo=tz).timestamp())


# The engine's mark of a range-end close: the trailing column of
# engine_trades.csv (run_strategy.py write_engine_trades_csv), "open" on the
# exit row of a trade the engine booked as its range-end close of a position
# still open after the final bar (pf_trade_t::open_at_end), empty elsewhere.
# A date-only TradingView tape marks the same row Signal "Open"; a
# reference tape marks nothing and prices the row at the last bar's
# close, which is exactly the engine's row, so an unmarked tape pairs the
# engine's row as an ordinary closed trade and never sees this column.
ENGINE_RANGE_END_COLUMN = "Engine range-end"


def _is_open_mark(value) -> bool:
    return str(value or "").strip().lower() == "open"


# A trade's percent return, in percent: TradingView's export names the column
# "Return %"; the engine's CSV (and older exports) spell it "Net PnL %" /
# "Net P&L %". A blank or absent cell is None, never 0.0 — a percent the
# tape does not carry is not observed, and a 0.0 would be compared as if it
# were. An explicit "0" or "0.00" is observed and stays 0.0.
PNL_PCT_COLUMNS = ("Net P&L %", "Net PnL %", "Return %")


def _pnl_pct_cell(row: dict) -> float | None:
    for name in PNL_PCT_COLUMNS:
        cell = row.get(name)
        if cell is not None and cell.strip():
            return float(cell)
    return None


def parse_trades(csv_path: Path, *, tz) -> list[TradePair]:
    by_num: dict[int, dict] = {}
    # TradingView exports include a UTF-8 BOM; utf-8-sig strips it.
    with csv_path.open(encoding="utf-8-sig") as f:
        reader = csv.DictReader(f)
        for row in reader:
            # TradingView renamed export columns over time: "Trade #" ->
            # "Trade number", "Net P&L *" -> "Net PnL *", and the price column
            # is quote-currency-suffixed ("Price USDT" / "Price USD" / bare
            # "Price"). Accept all spellings so both legacy and current
            # exports parse.
            n = int(row.get("Trade #") or row["Trade number"])
            r = by_num.setdefault(n, {})
            kind = row["Type"]
            time_field = row["Date and time"]
            price_field = next(
                (c for c in row if c == "Price" or c.startswith("Price ")),
                None,
            )
            price = float(row[price_field])
            qty = float(
                row.get("Position size (qty)")
                or row.get("Size (qty)")
                or row.get("Qty")
                or 0.0
            )
            # Quote-currency-suffixed columns ("... USD" / "... USDT" / ...),
            # mirroring the price_field prefix match above. A perp export's
            # "Net PnL USDT" / "Favorable excursion USDT" previously matched
            # NONE of the exact "...USD" spellings below and silently fell
            # back to 0.0, making pnl_p90/mfe/mae trivially "0.0% OK"
            # regardless of real drift.
            def _ccy_col(row: dict, *prefixes: str):
                for c in row:
                    # Exclude the "... %" variant (e.g. "Net P&L %") — that's
                    # a separate, currency-less percent field, not a quote-
                    # currency-suffixed amount, and must not be matched here.
                    if c.endswith(" %"):
                        continue
                    if any(c == p or c.startswith(p + " ") for p in prefixes):
                        return row[c]
                return None
            pnl = float(_ccy_col(row, "Net P&L", "Net PnL") or 0.0)
            # Report-only fields (TV vs engine column spellings differ).
            pnl_pct = _pnl_pct_cell(row)
            mfe = float(_ccy_col(row, "Favorable excursion") or row.get("MFE") or 0.0)
            # TV exports adverse excursion as a NEGATIVE USD value; current
            # engine CSVs use the same name + convention. Legacy engine CSVs
            # ("MAE" column) emitted the positive magnitude — normalize those
            # to TV's sign so old artifacts still compare correctly.
            adverse = _ccy_col(row, "Adverse excursion")
            if adverse:
                mae = float(adverse)
            else:
                mae = -abs(float(row.get("MAE") or 0.0)) or 0.0
            direction = "long" if "long" in kind.lower() else "short"
            r["direction"] = direction
            r["qty"] = qty
            r["pnl"] = pnl
            # A blank percent on one row of a trade must not erase the one
            # its other row carries: the last percent observed wins.
            if pnl_pct is not None or "pnl_pct" not in r:
                r["pnl_pct"] = pnl_pct
            r["mfe"] = mfe
            r["mae"] = mae
            if kind.startswith("Entry"):
                r["entry_time"] = parse_dt(time_field, tz)
                r["entry_price"] = price
                r["entry_signal"] = row.get("Signal") or ""
                raw_identity = str(
                    row.get("Engine entry incarnation")
                    or row.get("Engine entry ID")
                    or ""
                ).strip()
                r["entry_identity"] = (
                    raw_identity if raw_identity not in {"", "0"} else "")
            else:
                r["exit_time"] = parse_dt(time_field, tz)
                r["exit_price"] = price
                r["open_mark"] = (_is_open_mark(row.get("Signal"))
                                  or _is_open_mark(row.get(ENGINE_RANGE_END_COLUMN)))
                r["exit_signal"] = row.get("Signal")

    pairs: list[TradePair] = []
    for n in sorted(by_num):
        r = by_num[n]
        if "entry_price" not in r or "exit_price" not in r:
            continue
        pairs.append(TradePair(
            direction=r["direction"],
            entry_time=r["entry_time"],
            entry_price=r["entry_price"],
            exit_time=r["exit_time"],
            exit_price=r["exit_price"],
            qty=r["qty"],
            pnl=r["pnl"],
            trade_num=n,
            entry_signal=r.get("entry_signal", ""),
            entry_identity=r.get("entry_identity", ""),
            pnl_pct=r.get("pnl_pct"),
            mfe=r.get("mfe", 0.0),
            mae=r.get("mae", 0.0),
            open_mark=bool(r.get("open_mark", False)),
            exit_signal=r.get("exit_signal"),
        ))
    pairs.sort(key=lambda t: t.entry_time)
    return pairs


def _odd_numbers(csv_path: Path) -> list[str]:
    """The trade numbers of a list that aren't one entry row and one exit row of
    one side and one size, in words.

    parse_trades keeps one row of each kind and the side and size of the last
    one, so nothing else notices them: a list with a trade written twice would
    pass for the list without it.
    """
    rows: dict[str, list[tuple[bool, bool, str]]] = {}
    with csv_path.open(encoding="utf-8-sig") as f:
        reader = csv.reader(f)
        head = next(reader, [])
        number = next(i for i, name in enumerate(head) if name in ("Trade #", "Trade number"))
        size = next((i for i, name in enumerate(head) if name in ("Position size (qty)", "Size (qty)", "Qty")), None)
        kind = head.index("Type")
        for row in reader:
            if row:
                rows.setdefault(row[number], []).append(
                    (row[kind].startswith("Entry"), "long" in row[kind].lower(), row[size] if size is not None else ""))
    told = []
    for name, both in rows.items():
        entries = sum(entry for entry, _, _ in both)
        exits = len(both) - entries
        if (entries, exits) != (1, 1):
            told.append(f"trade {name} has {entries} entry row{'' if entries == 1 else 's'} "
                        f"and {exits} exit row{'' if exits == 1 else 's'}")
            continue
        (_, side, qty), (_, other_side, other_qty) = both
        if side != other_side:
            told.append(f"trade {name} is long in one row and short in the other")
        elif qty != other_qty and float(qty or 0.0) != float(other_qty or 0.0):
            told.append(f"trade {name} has the size {qty} in one row and {other_qty} in the other")
    return told


def pair_range_end_marks(
    tv: list[TradePair],
    eng: list[TradePair],
) -> tuple[list[tuple[TradePair, TradePair]], list[TradePair], list[TradePair]]:
    """Pair the two marks of each lot still open at the range's end, and
    return ``(pairs, tv_rest, eng_rest)`` — the raw rows of both sides with
    the paired marks taken out.

    A date-only TradingView tape prints a position still open at the range's end as a
    trade whose exit row is Signal "Open", priced at the range end's last
    close and netted of commission on both legs, to the cent (synthetic XLM qty 0.1,
    entry 102.61, mark 166.39, 0.1% per leg: 6.378 - 0.0269 = 6.3511 -> 6.35). The
    engine, fed to TradingView's range end, books the same lot as its
    range-end close (open_at_end) — 6.3511 in that illustration — and marks the
    exit row in ENGINE_RANGE_END_COLUMN. The two rows are one lot marked
    twice, so they are paired here, lot for lot, by the alignment every
    other trade gets (:func:`align_by_time`: same entry time and direction,
    within the entry-price gate; nearest price first) — and
    only marks pair with marks: the tape's Open row is not a fill, and
    neither is the engine's row.

    What a pair means downstream (analyze_strategy): a matched trade — it
    counts on both sides, it covers, its entry is gated like any other —
    whose exit and P&L are compared nowhere that is gated. The engine's
    P&L is exact and TradingView's is rounded to cents, and on a grid bot
    with open lots that rounding, summed into the schedule aggregate
    that scores pnlP90 on such probes, moved the metric by itself (round
    3, 2026-09-02: 0.5536 -> 0.6675 on the XLM grid probe). So the pairs leave
    both raw lists before consolidation, alignment, the trim window, the
    schedule path and every report-only percentile, and their P&L
    agreement is reported at TradingView's own precision instead
    (open_mark_pnl_cent_exact / open_mark_pnl_max_abs_usd).

    Unpaired marks stay ordinary rows: a TV Open row the engine never
    opened, or closed for real before the range end, keeps its place in
    the coverage and the exit/pnl gates as before; an engine range-end row
    for a lot the tape closed, or never opened, is an ordinary engine
    trade — matched by entry with its deltas, or unmatched. A tape with no
    Open rows, or an engine CSV without a marked row, pairs nothing and
    passes through untouched.

    >>> mk = lambda n, et, xt, xp, p, m: TradePair("long", et, 10.0, xt, xp, 1.0, p, n, open_mark=m)
    >>> tv = [mk(1, 100, 200, 12.0, 2.0, False), mk(2, 300, 900, 13.0, 3.0, True)]
    >>> eng = [mk(1, 100, 200, 12.0, 2.0, False), mk(2, 300, 900, 13.0, 3.0004, True)]
    >>> pairs, tv_rest, eng_rest = pair_range_end_marks(tv, eng)
    >>> [(t.trade_num, e.trade_num) for t, e in pairs], len(tv_rest), len(eng_rest)
    ([(2, 2)], 1, 1)
    >>> pair_range_end_marks(tv[:1], eng[:1]) == ([], tv[:1], eng[:1])
    True
    """
    tv_marks = [t for t in tv if t.open_mark]
    eng_marks = [e for e in eng if e.open_mark]
    if not tv_marks or not eng_marks:
        return [], tv, eng
    pairs = align_by_time(tv_marks, eng_marks)
    paired = {id(t) for t, _ in pairs} | {id(e) for _, e in pairs}
    return (pairs,
            [t for t in tv if id(t) not in paired],
            [e for e in eng if id(e) not in paired])


EntryFillKey = tuple[int, float, str]


def distinct_entry_fill_keys(pairs: list[TradePair]) -> set[EntryFillKey]:
    """Return entry keys proven to contain multiple physical broker entries.

    TradingView can report independent trades at the same timestamp, price,
    and direction.  The entry-side ``Signal`` is the only exported provenance
    that separates those instructions.  Two or more distinct non-empty
    signals therefore prove at least two physical entries even when one signal
    also owns quantity/FIFO fragments. Callers project the TV-derived keys onto
    the engine side, which must supply independent physical-incarnation
    provenance rather than relying on raw row count.
    """
    signals_by_key: dict[EntryFillKey, list[str]] = {}
    for trade in pairs:
        key = (trade.entry_time, trade.entry_price, trade.direction)
        signals_by_key.setdefault(key, []).append(trade.entry_signal)
    return {
        key
        for key, signals in signals_by_key.items()
        if len({signal for signal in signals if signal}) > 1
    }


def _project_entry_fill_keys(
    observed_keys: Iterable[EntryFillKey],
    proven_keys: set[EntryFillKey] | frozenset[EntryFillKey],
    oracle_keys: set[EntryFillKey] | frozenset[EntryFillKey] = frozenset(),
) -> tuple[
    dict[EntryFillKey, EntryFillKey],
    dict[EntryFillKey, set[EntryFillKey]],
]:
    """Project observed entry-price keys onto unambiguous TV oracle keys.

    Time and direction remain exact. Price alone may drift by less than the
    strict entry-parity tolerance, using the same :func:`_price_delta` metric as
    the headline gate. Exact price equality wins. A non-exact observed key is
    projected only when exactly one TV key in its time/direction scope is in
    tolerance; overlapping tolerance neighborhoods are returned as ambiguous
    so callers can fail closed instead of choosing a nearest key or allowing
    one engine row to satisfy multiple distinct TV prices.

    ``oracle_keys`` are every entry key the tape exported, proven or not
    (the proven keys are among them). An observed key equal to one of them
    is that TV entry's own key and is never projected onto a proven
    neighbour, and a price inside the tolerance of a proven key and of any
    other TV key is ambiguous. A calc_on_order_fills refill cascade shows
    why: it fills twice at a bar's open (a proven two-Signal key) and once
    at the high a tick above (a one-Signal key inside the tolerance); the
    engine row at the high is that one-Signal entry, never a third entry at
    the open, and it must not make up the count of an entry the engine
    merged there. Without ``oracle_keys`` only the proven keys are known,
    as before: :func:`consolidate_fragments` passes none, so every key
    inside a proven key's tolerance stays identity-sensitive there and
    keeps its physical entries apart; only the identity gate needs to know
    which TV entry a row is.
    """
    proven = set(proven_keys)
    tv_by_scope: dict[tuple[int, str], list[EntryFillKey]] = {}
    for key in proven | set(oracle_keys):
        tv_by_scope.setdefault((key[0], key[2]), []).append(key)

    projected: dict[EntryFillKey, EntryFillKey] = {}
    ambiguous: dict[EntryFillKey, set[EntryFillKey]] = {}
    for observed in set(observed_keys):
        candidates = tv_by_scope.get((observed[0], observed[2]), [])
        exact = next(
            (candidate for candidate in candidates
             if candidate[1] == observed[1]),
            None,
        )
        if exact is not None:
            if exact in proven:
                projected[observed] = exact
            continue
        tolerant = {
            candidate for candidate in candidates
            if _price_delta(candidate[1], observed[1]) < STRICT_ENTRY_DELTA
        }
        if not tolerant & proven:
            continue
        if len(tolerant) == 1:
            projected[observed] = next(iter(tolerant))
        else:
            ambiguous[observed] = tolerant
    return projected, ambiguous


def distinct_entry_fill_mismatches(
    tv: list[TradePair],
    eng: list[TradePair],
    proven_keys: set[EntryFillKey] | frozenset[EntryFillKey],
) -> int:
    """Count physical-entry identity failures at TV-proven distinct keys.

    TV's distinct non-empty Signals prove separate report buckets. Engine row
    count is not evidence because one entry may fragment into several
    closed-trade rows. Excellent certification therefore requires every engine
    row projected to the key to carry a non-empty physical incarnation and
    requires its distinct incarnation count to equal the oracle's provable
    Signal buckets. Projection keeps time/direction exact and permits only an
    unambiguous entry-price drift inside the strict parity tolerance.
    This is intentionally conservative when repeated TV Signals are ambiguous:
    it may refuse Excellent, but it cannot certify multiplicity from row count.
    Missing identity or an engine price inside multiple TV-key tolerance
    neighborhoods fails the affected keys closed even when raw row counts
    happen to match. Every entry key of ``tv`` is an oracle key: an engine
    row exactly at another TV entry's price belongs to that entry, not to a
    proven key beside it.
    """
    tv_signals: dict[EntryFillKey, set[str]] = {}
    tv_keys: set[EntryFillKey] = set()
    engine_identities: dict[EntryFillKey, set[str]] = {}
    engine_rows: dict[EntryFillKey, list[TradePair]] = {}
    for trade in tv:
        key = (trade.entry_time, trade.entry_price, trade.direction)
        tv_keys.add(key)
        if trade.entry_signal:
            tv_signals.setdefault(key, set()).add(trade.entry_signal)
    observed_engine_rows: dict[EntryFillKey, list[TradePair]] = {}
    for trade in eng:
        key = (trade.entry_time, trade.entry_price, trade.direction)
        observed_engine_rows.setdefault(key, []).append(trade)

    projected, ambiguous = _project_entry_fill_keys(
        observed_engine_rows, proven_keys, tv_keys)
    ambiguous_proven_keys = {
        candidate
        for candidates in ambiguous.values()
        for candidate in candidates
        if candidate in proven_keys
    }
    for observed, rows in observed_engine_rows.items():
        key = projected.get(observed)
        if key is None:
            continue
        engine_rows.setdefault(key, []).extend(rows)
        engine_identities.setdefault(key, set()).update(
            trade.entry_identity for trade in rows if trade.entry_identity)

    mismatches = 0
    for key in proven_keys:
        expected = len(tv_signals.get(key, set()))
        rows = engine_rows.get(key, [])
        if expected < 2:
            continue
        if key in ambiguous_proven_keys:
            mismatches += 1
            continue
        if not rows or any(not trade.entry_identity for trade in rows):
            mismatches += 1
            continue
        mismatches += abs(expected - len(engine_identities.get(key, set())))
    return mismatches


def consolidate_fragments(
    pairs: list[TradePair],
    *,
    preserve_entry_keys: set[EntryFillKey] | frozenset[EntryFillKey] = frozenset(),
    identity_field: str = "entry_signal",
) -> list[TradePair]:
    """Reunite the fragment rows that split a single logical fill into one trade.

    TradingView's "List of Trades" (and the engine, mirroring it) splits one
    entry FILL across several ``Trade #`` rows whenever that position is closed
    in lots — either a tiny ``qty_step`` rounding remainder that shares the
    SAME entry time AND price, or FIFO partial-close fragments of a grid bot
    where one entry is drained by several exit orders. Every such fragment is a
    *different exit lot of the same entry*, so the entry side is identical
    across the group: same bar timestamp, same fill price, same direction.

    Left raw, these fragments break the entry-time pairing in
    :func:`align_by_time`: two fragments share one entry instant, so the greedy
    matcher cross-pairs a TV lot with the wrong engine lot and reports spurious
    count + exit-price deltas (the tell-tale ~90% qty-p90 is the fingerprint).
    This helper merges each fill back into one trade and is applied
    SYMMETRICALLY to the TV and engine lists, so a genuinely fragmented
    strategy still pairs 1:1.

    Merge key = ``(entry_time, entry_price, direction)`` compared EXACTLY.
    That key is sufficient only when every member has the same entry
    provenance.  TradingView can execute independent instructions at one
    broker tick and price; two or more distinct non-empty entry Signals prove
    that the key contains multiple physical entries.  For TV rows, repeated
    members of the same signal are consolidated within that signal only.
    Engine rows use the separate ``entry_identity`` incarnation field for the
    same operation. A row missing the appropriate identity cannot be assigned
    safely to a bucket, so the TV-proven key stays raw and the identity gate
    fails closed. Engine keys may project onto one TV key when time/direction
    match exactly and price drift is unambiguously inside the strict entry
    tolerance. Overlapping price neighborhoods remain identity-sensitive but
    fail the gate as ambiguous. This can retain extra fragment detail, but it
    cannot merge independent entries into a false Excellent result.

    The merged trade keeps the shared entry (time + price) and direction, sums
    the per-lot qty / pnl / excursions, and represents the exit by the lots'
    qty-weighted-average price at the final close time — the way TradingView
    aggregates a multi-lot deal. When every fragment shares one exit (pure
    qty_step rounding) that average IS the shared exit price, kept exactly so
    the comparison stays bit-for-bit unchanged.

    >>> mk = lambda n, et, ep, xt, xp, q, p: TradePair("long", et, ep, xt, xp, q, p, n)
    >>> # two qty_step rounding fragments of one fill: same entry AND same exit
    >>> a = mk(1, 100, 10.0, 200, 12.0, 0.01, 0.02)
    >>> b = mk(2, 100, 10.0, 200, 12.0, 0.99, 1.98)
    >>> # a distinct later trade (different entry bar + price) must NOT merge
    >>> c = mk(3, 300, 11.0, 400, 13.0, 1.00, 2.00)
    >>> out = consolidate_fragments([a, b, c])
    >>> [(round(t.qty, 4), round(t.pnl, 4), t.exit_price) for t in out]
    [(1.0, 2.0, 12.0), (1.0, 2.0, 13.0)]
    >>> # FIFO grid: ONE entry drained by two DIFFERENT exit lots -> one deal,
    >>> # exit = qty-weighted average price at the final close time
    >>> d = mk(4, 100, 10.0, 150, 12.0, 0.5, 1.0)
    >>> e = mk(5, 100, 10.0, 250, 14.0, 0.5, 2.0)
    >>> g = consolidate_fragments([d, e])
    >>> len(g), g[0].qty, g[0].exit_price, g[0].exit_time
    (1, 1.0, 13.0, 250)
    """
    groups: dict[EntryFillKey, list[TradePair]] = {}
    order: list[EntryFillKey] = []
    for t in pairs:
        key = (t.entry_time, t.entry_price, t.direction)
        if key not in groups:
            groups[key] = []
            order.append(key)
        groups[key].append(t)

    preserved = set(preserve_entry_keys)
    preserved.update(distinct_entry_fill_keys(pairs))
    projected, ambiguous = _project_entry_fill_keys(groups, preserved)
    identity_sensitive_keys = set(projected) | set(ambiguous)
    out: list[TradePair] = []
    for key in order:
        members = groups[key]
        if key in identity_sensitive_keys:
            identities = [
                getattr(member, identity_field) for member in members]
            if all(identities):
                signal_groups: dict[str, list[TradePair]] = {}
                signal_order: list[str] = []
                for member, identity in zip(members, identities):
                    if identity not in signal_groups:
                        signal_groups[identity] = []
                        signal_order.append(identity)
                    signal_groups[identity].append(member)
                for signal in signal_order:
                    bucket = signal_groups[signal]
                    if len(bucket) == 1:
                        out.append(bucket[0])
                    else:
                        out.extend(consolidate_fragments(
                            bucket, identity_field=identity_field))
            else:
                out.extend(members)
            continue
        if len(members) == 1:
            out.append(members[0])
            continue
        # Added as printed: the pieces 0.1 and 0.2 are the size 0.3.
        qty = float(sum(_printed_number(m.qty) for m in members))
        denom = qty if qty else 1.0
        rep = members[0]
        if len({m.exit_price for m in members}) == 1:
            # Shared-exit fragments (pure qty_step rounding): keep the exact
            # shared exit so the merge is bit-for-bit identical to a single fill.
            exit_price = rep.exit_price
            exit_time = rep.exit_time
        else:
            # FIFO partial-close lots: blend like a TV deal — qty-weighted
            # average exit price, settled at the final close time.
            exit_price = sum(m.exit_price * m.qty for m in members) / denom
            exit_time = max(m.exit_time for m in members)
        # One fragment without a percent leaves the merged deal's percent
        # not observed: the average of the others would not be the deal's.
        pnl_pct = (None if any(m.pnl_pct is None for m in members)
                   else sum(m.pnl_pct * m.qty for m in members) / denom)
        out.append(TradePair(
            direction=rep.direction,
            entry_time=rep.entry_time,
            entry_price=rep.entry_price,
            exit_time=exit_time,
            exit_price=exit_price,
            qty=qty,
            pnl=sum(m.pnl for m in members),
            trade_num=min(m.trade_num for m in members),
            entry_signal=rep.entry_signal,
            entry_identity=rep.entry_identity,
            pnl_pct=pnl_pct,
            mfe=sum(m.mfe for m in members),
            mae=sum(m.mae for m in members),
            open_mark=all(m.open_mark for m in members),
        ))
    out.sort(key=lambda t: t.entry_time)
    return out


def has_cross_entry_fifo_allocation(
    pairs: list[TradePair], *, identity_field: str | None = None,
) -> bool:
    """Return whether raw rows expose a genuinely ambiguous FIFO schedule.

    A repeated entry key alone is not enough.  Margin calls and other partial
    exits split one ordinary (pyramiding=0) position into several rows too,
    but there is no cross-entry allocation ambiguity in that shape.  The
    schedule-level rescue is justified only when BOTH facts are present:

    1. one entry fill drains through multiple distinct exit events; and
    2. one exact exit event closes quantity owned by multiple distinct entry
       fills (the defining FIFO-grid allocation collision).

    Exit identity deliberately matches :func:`schedule_exit_metrics` so the
    eligibility predicate and the metric it enables cannot disagree about
    which broker event is shared.
    """
    if identity_field is None:
        identity_field = ("entry_identity" if any(t.entry_identity for t in pairs)
                          else "entry_signal")
    tags: dict[EntryFillKey, set[str]] = {}
    for trade in pairs:
        tag = getattr(trade, identity_field)
        if tag:
            key = (trade.entry_time, trade.entry_price, trade.direction)
            tags.setdefault(key, set()).add(tag)

    entry_exits: dict[tuple[EntryFillKey, str], set[EntryFillKey]] = {}
    exit_owners: dict[EntryFillKey, set[tuple[EntryFillKey, str]]] = {}
    for trade in pairs:
        key = (trade.entry_time, trade.entry_price, trade.direction)
        tag = ""
        if len(tags.get(key, ())) > 1:
            tag = getattr(trade, identity_field)
            if not tag:
                continue  # This fragment cannot prove either owner's schedule.
        entry_key = (key, tag)
        exit_key = (trade.exit_time, round(trade.exit_price, 6), trade.direction)
        entry_exits.setdefault(entry_key, set()).add(exit_key)
        exit_owners.setdefault(exit_key, set()).add(entry_key)

    multi_exit_entries = {
        entry_key for entry_key, exits in entry_exits.items() if len(exits) > 1
    }
    return any(
        len(owners) > 1 and bool(owners & multi_exit_entries)
        for owners in exit_owners.values()
    )


def schedule_rows_for_gate(
    tv_raw: list[TradePair],
    eng_raw: list[TradePair],
    tv_gate: list[TradePair],
    eng_gate: list[TradePair],
    gating_matched: list[tuple[TradePair, TradePair]],
) -> tuple[list[TradePair], list[TradePair]]:
    """Select the scored raw-entry groups for schedule comparison.

    When there are no interior matches, the metric fallback can score pairs
    outside the interior even if there are still rows in the gated pools.
    Select each side's gate entries plus its half of every scored match.  Exact
    entry keys preserve every raw fragment without re-importing unrelated
    out-of-gate rows that happen to lie between two boundary timestamps.
    """
    def entry_key(trade: TradePair) -> tuple[int, float, str]:
        return (trade.entry_time, trade.entry_price, trade.direction)

    tv_keys = {entry_key(trade) for trade in tv_gate}
    eng_keys = {entry_key(trade) for trade in eng_gate}
    for tv_trade, eng_trade in gating_matched:
        tv_keys.add(entry_key(tv_trade))
        eng_keys.add(entry_key(eng_trade))
    if not tv_keys and not eng_keys:
        return tv_raw, eng_raw
    return (
        [trade for trade in tv_raw if entry_key(trade) in tv_keys],
        [trade for trade in eng_raw if entry_key(trade) in eng_keys],
    )


def _printed_number(value: float) -> Fraction | float:
    """Use the round-trip decimal quote for finite values."""
    return Fraction(str(value)) if isfinite(value) else value


def _money_unit(money_tick: Fraction | None, qty: float | Fraction) -> Fraction | None:
    if money_tick is None or not isfinite(qty):
        return None
    return money_tick * abs(qty if isinstance(qty, Fraction) else Fraction(str(qty)))


def _pnl_ticks(diff: Fraction | float, unit: Fraction | None) -> Fraction | float:
    """A zero-size position has no allowance for a nonzero money miss."""
    if not diff:
        return Fraction(0)
    return abs(diff) / unit if unit else float("inf")


# The two amounts stay in money. Beside exact profits they are exact too: the
# float 0.01 is a little more than one cent, and would drop a profit of one cent.
def _near_zero(unit: Fraction | None) -> Fraction | float:
    return PNL_NEAR_ZERO_USD if unit is None else _printed_number(PNL_NEAR_ZERO_USD)


def _rounding_epsilon(unit: Fraction | None) -> Fraction | float:
    return (TV_PNL_ROUNDING_EPSILON_USD if unit is None
            else _printed_number(TV_PNL_ROUNDING_EPSILON_USD))


def schedule_exit_metrics(
    tv_raw: list[TradePair], eng_raw: list[TradePair],
) -> tuple[list[float], list[float]]:
    """Return the original percentage metrics for standalone callers."""
    exits, pnl, _ = _schedule_metrics(tv_raw, eng_raw, None)
    return exits, pnl


def _schedule_metrics(
    tv_raw: list[TradePair], eng_raw: list[TradePair], money_tick: Fraction | None,
) -> tuple[list[float], list[float], Fraction | float | None]:
    """Position-level exit schedule metrics for fragmented FIFO drains.

    Entry-group consolidation is useful for true split rows, but for dense
    FIFO grid exits the exact same position-level close schedule can be sliced
    across entry lots differently.  Compare the exit schedule directly:
    exact (time, rounded price, side) qty matches contribute 0 exit delta;
    unmatched schedule qty contributes a conservative 100% miss.  PnL is
    compared in aggregate over the same raw window, with TV cent-rounding
    tolerated by the normal epsilon.
    """
    def build(rows: list[TradePair]) -> dict[tuple[int, float, str], float]:
        out: dict[tuple[int, float, str], float] = {}
        for t in rows:
            key = (t.exit_time, round(t.exit_price, 6), t.direction)
            out[key] = out.get(key, 0.0) + t.qty
        return out

    tv_sched = build(tv_raw)
    eng_sched = build(eng_raw)
    exit_deltas: list[float] = []
    for key, tv_qty in tv_sched.items():
        eng_qty = eng_sched.get(key, 0.0)
        matched_qty = min(tv_qty, eng_qty)
        if matched_qty > 1e-9:
            exit_deltas.append(0.0)
        if tv_qty - matched_qty > 1e-9:
            exit_deltas.append(1.0)
        if eng_qty - matched_qty > 1e-9:
            exit_deltas.append(1.0)
    for key, eng_qty in eng_sched.items():
        if key not in tv_sched and eng_qty > 1e-9:
            exit_deltas.append(1.0)

    # The schedule compares the entire position, including every fragment.
    if money_tick is None:
        tv_pnl = sum(t.pnl for t in tv_raw)
        eng_pnl = sum(e.pnl for e in eng_raw)
        tv_unit = eng_unit = None
    else:
        tv_pnl = sum(_printed_number(t.pnl) for t in tv_raw)
        eng_pnl = sum(_printed_number(e.pnl) for e in eng_raw)
        tv_unit = _money_unit(money_tick, sum(abs(_printed_number(t.qty)) for t in tv_raw))
        eng_unit = _money_unit(money_tick, sum(abs(_printed_number(e.qty)) for e in eng_raw))
    pnl_deltas: list[float] = []
    ticks = None
    if tv_pnl and abs(tv_pnl) >= _near_zero(tv_unit):
        abs_diff = abs(tv_pnl - eng_pnl)
        if abs_diff < _rounding_epsilon(eng_unit):
            abs_diff = 0
        pnl_deltas.append(float(abs_diff / abs(tv_pnl)))
        if money_tick is not None:
            ticks = _pnl_ticks(abs_diff, eng_unit)
    return exit_deltas, pnl_deltas, ticks


def load_strategy_metadata(strategy_dir: Path) -> dict:
    inputs_path = strategy_dir / "inputs.json"
    if not inputs_path.exists():
        return {}
    import json
    with inputs_path.open(encoding="utf-8") as f:
        return json.load(f)


def _tv_served_range_ms(meta: dict) -> tuple[int, int] | None:
    """Recorded TV interval for this tape, inclusive UTC epoch milliseconds."""
    if "tv_served_range_ms" not in meta:
        return None
    span = meta["tv_served_range_ms"]
    if isinstance(span, dict):
        lo, hi = span.get("from"), span.get("to")
        if type(lo) is int and type(hi) is int and lo <= hi:
            return lo, hi
    raise ValueError("NOT COMPARED: tv_served_range_ms requires integer from <= to "
                     f"in UTC milliseconds; got {span!r}")


def _tv_trades_cut_end_ms(meta: dict) -> int | None:
    """Where the tape was cut when it was recorded, in UTC epoch milliseconds:
    it holds only trades that ended before that time."""
    if "tv_trades_cut_end_ms" not in meta:
        return None
    end_ms = meta["tv_trades_cut_end_ms"]
    if type(end_ms) is not int:
        raise ValueError("NOT COMPARED: tv_trades_cut_end_ms requires an integer "
                         f"in UTC milliseconds; got {end_ms!r}")
    return end_ms


def _apply_declared_tier_override(label: str, meta: dict) -> str:
    """Apply documented-divergence metadata without masking a real TV match.

    ``expected_tier`` owns explicit anomaly/engine-only declarations.  The
    canonical ``validation_overrides.expect_tv_match=false`` spelling then
    resolves to engine-only, matching the historical precedence when both are
    present.  Metadata is evaluated before the excellent guards, preserving
    the normal path's fail-closed behavior for malformed override objects.
    """
    expected_tier = str(meta.get("expected_tier", "")).strip().lower()
    if expected_tier in {"anomaly", "engine_only"} and label != "excellent":
        label = expected_tier

    val_overrides = meta.get("validation_overrides") or {}
    if (not bool(val_overrides.get("expect_tv_match", True))
            and label != "excellent"):
        label = "engine_only"
    return label


def tv_timezone_offset(meta: dict) -> int:
    tz_name = str(meta.get("tv_trades_csv_tz", "")).lower()
    return TV_TZ_BY_NAME.get(tz_name, TV_CSV_TZ_OFFSET_HOURS)


def entry_price_gate(tv_entry_price: Fraction | float) -> Fraction | float:
    ratio = (_DECIMAL_ENTRY_PRICE_GATE_RATIO if isinstance(tv_entry_price, Fraction)
             else ENTRY_PRICE_GATE_RATIO)
    return ratio * abs(tv_entry_price)


def _positive_unit(raw) -> Decimal | None:
    if raw is None or isinstance(raw, bool):
        return None
    try:
        unit = Decimal(str(raw))
    except (InvalidOperation, ValueError):
        return None
    return unit if unit.is_finite() and unit > 0 else None


# The units that prices, profits and sizes are judged in.
UNITS = ("mintick", "point_value", "qty_step")
# A corpus holds its strategies in these folders and in special-validation/<group>/.
CORPUS_CATEGORIES = ("basic", "community", "validation", "parity-anomalies")
# The corpus's own market, at the top of the corpus: its units and the price
# files that belong to it.
MARKET_FILE = "market.json"
MARKET_SCHEMA = "pineforge-corpus-market-v1"


class UnitsError(ValueError):
    """A strategy of a corpus lacks a unit or contradicts the corpus's market."""


def _own_units(meta: dict) -> dict[str, list]:
    """The numbers that inputs.json gives for each unit, the one that counts first:
    the comparison's own fields, then those for the run (runtime_overrides)."""
    def part(owner: dict, name: str) -> dict:
        value = owner.get(name)
        return value if isinstance(value, dict) else {}

    run = part(meta, "runtime_overrides")
    named = {
        "mintick": (meta.get("mintick"), run.get("mintick")),
        "point_value": (meta.get("point_value"), run.get("pointvalue")),
        "qty_step": (meta.get("qty_step"), part(meta, "syminfo").get("qty_step"),
                     run.get("qty_step"), part(run, "syminfo_metadata").get("qty_step")),
    }
    return {unit: [number for number in numbers if number is not None]
            for unit, numbers in named.items()}


def _corpus_root(strategy_dir: Path) -> Path | None:
    """The top of the corpus that holds this strategy, None for a folder elsewhere."""
    group = strategy_dir.parent
    if group.name in CORPUS_CATEGORIES:
        return group.parent
    if group.parent.name == "special-validation":
        return group.parent.parent
    return None


def _corpus_market(root: Path) -> tuple[str, set[Path], dict[str, Decimal]] | None:
    """The corpus's market: its name, its price files and its units."""
    path = root / MARKET_FILE
    if not path.exists():
        return None
    try:
        with path.open(encoding="utf-8") as f:
            market = json.load(f)
        name, price_files = market["market"], market["price_files"]
        units = {unit: _positive_unit(market[unit]) for unit in UNITS}
        if (market["schema_version"] != MARKET_SCHEMA or not isinstance(price_files, list)
                or None in units.values()):
            raise ValueError(f"needs schema_version {MARKET_SCHEMA}, a list of price_files "
                             f"and a number above zero for {', '.join(UNITS)}")
        return name, {(root / file).resolve() for file in price_files}, units
    except (OSError, ValueError, KeyError, TypeError) as exc:
        raise UnitsError(f"NOT COMPARED: {path} is no market file: {exc!r}") from exc


def _strategy_units(strategy_dir: Path, meta: dict) -> tuple[dict[str, Decimal | None], str]:
    """The units of a strategy, and why one of a corpus can't be compared with them.

    Its own numbers go first. In a corpus, a strategy on the corpus's market
    takes the missing ones from the market file, and a number of its own that
    differs stops it. On other prices the market's units would be wrong: there
    the strategy has to name all three.
    """
    own = _own_units(meta)
    units = {unit: _positive_unit(numbers[0]) if numbers else None
             for unit, numbers in own.items()}
    root = _corpus_root(strategy_dir)
    if root is None:
        return units, ""
    refused = f"NOT COMPARED: {strategy_dir.relative_to(root)} names"
    market = _corpus_market(root)
    if market is None:      # someone's own corpus: as outside of one
        return units, ""
    name, price_files, market_units = market
    # The price file as the runner takes it: relative to the strategy's
    # folder, and without one the default feed, which is this market's.
    if ("ohlcv_csv" not in meta
            or (strategy_dir / str(meta["ohlcv_csv"])).resolve() in price_files):
        for unit in UNITS:
            for number in own[unit]:
                if _positive_unit(number) != market_units[unit]:
                    return units, (f"{refused} {unit} {number}, and {MARKET_FILE} "
                                   f"names {market_units[unit]} for {name}")
        return market_units, ""
    reason = f"its prices {meta['ohlcv_csv']} aren't those of {name}"
    missing = [unit for unit in UNITS if units[unit] is None]
    return units, f"{refused} no {', '.join(missing)}, and {reason}" if missing else ""


def _within_qty_band(tv_qty: Decimal, eng_qty: Decimal, qty_step: Decimal | None) -> bool:
    """At most half a step apart. Without a step: the band for the profits per unit."""
    limit = (QTY_NORM_STEPS * Fraction(qty_step) if qty_step is not None
             else Decimal(str(QTY_NORM_BAND)) * eng_qty)
    return abs(tv_qty - eng_qty) <= limit


def _qty_within_tolerance(
    tv_qty: float,
    eng_qty: float,
    *,
    qty_step: Decimal | None = None,
) -> bool:
    """Whether a matched pair has the same size: at most half a step apart.

    Without a step only equal sizes are the same.
    """
    if not (isfinite(tv_qty) and isfinite(eng_qty)):
        return False
    if qty_step is None:
        return tv_qty == eng_qty
    return _within_qty_band(Decimal(str(tv_qty)), Decimal(str(eng_qty)), qty_step)


def _unequal_entry_groups(
    tv: Iterable[TradePair],
    eng: Iterable[TradePair],
) -> set[tuple[str, int]]:
    """Return the same-bar entry groups, keyed by (direction, entry time),
    in which the two sides hold a different number of entries."""
    tv_counts = Counter((t.direction, t.entry_time) for t in tv)
    eng_counts = Counter((e.direction, e.entry_time) for e in eng)
    return {
        key
        for key in tv_counts.keys() | eng_counts.keys()
        if tv_counts[key] != eng_counts[key]
    }


def _find_qty_mismatches(
    pairs: list[tuple[TradePair, TradePair]],
    *,
    qty_step: Decimal | None = None,
    unequal_groups: set[tuple[str, int]] | frozenset[tuple[str, int]] = frozenset(),
) -> list[dict[str, float | int]]:
    """Return quantity mismatches for matched pairs after consolidation.

    A pair counts only when its same-bar entry group (direction, entry time)
    holds the same number of entries on both sides. In a group whose counts
    differ, the entries left over already count as unmatched, and the pairing
    may have joined entries of different sizes, so a quantity difference
    there is not a mismatch of one trade.
    """
    mismatches: list[dict[str, float | int]] = []
    for idx, (tv_trade, eng_trade) in enumerate(pairs):
        if (tv_trade.direction, tv_trade.entry_time) in unequal_groups:
            continue
        if not _qty_within_tolerance(
            tv_trade.qty, eng_trade.qty, qty_step=qty_step
        ):
            mismatches.append({
                "pair_index": idx,
                "tv_qty": tv_trade.qty,
                "eng_qty": eng_trade.qty,
            })
    return mismatches


def _format_qty_mismatches(
    mismatches: list[dict[str, float | int]],
    *,
    limit: int = 5,
) -> str:
    items = [
        f"pair {m['pair_index']} (tv={m['tv_qty']}, eng={m['eng_qty']})"
        for m in mismatches[:limit]
    ]
    if len(mismatches) > limit:
        items.append(f"+{len(mismatches) - limit} more")
    return ", ".join(items)


def align_by_time(tv: list[TradePair], eng: list[TradePair]) -> list[tuple[TradePair, TradePair]]:
    """Pair entries at the same time and in the same direction, in TV order.
    Among unused rows inside the price gate, take the nearest price; among equal
    price gaps, the equal quantity, then the nearest quantity, then list order.
    """
    matched: list[tuple[TradePair, TradePair]] = []
    used_eng: set[int] = set()
    j_start = 0
    for tv_t in tv:
        tv_quote = _printed_number(tv_t.entry_price)
        # Quantities are compared as printed, like prices.
        tv_qty = _printed_number(tv_t.qty)
        price_limit = entry_price_gate(tv_quote)
        # Advance the engine cursor to the first plausibly-matching candidate.
        while j_start < len(eng) and eng[j_start].entry_time < tv_t.entry_time:
            j_start += 1
        best_j = -1
        best_gaps = None
        for j in range(j_start, len(eng)):
            if j in used_eng:
                continue
            e = eng[j]
            if e.entry_time > tv_t.entry_time:
                break
            if e.direction != tv_t.direction:
                continue
            price_gap = abs(_printed_number(e.entry_price) - tv_quote)
            if price_gap > price_limit:
                continue
            gaps = (price_gap, abs(_printed_number(e.qty) - tv_qty))
            if best_gaps is None or gaps < best_gaps:
                best_gaps = gaps
                best_j = j
        if best_j >= 0:
            matched.append((tv_t, eng[best_j]))
            used_eng.add(best_j)
    return matched


def _common_window_ms(
    matched: list[tuple[TradePair, TradePair]],
    served_range_ms: tuple[int, int] | None = None,
) -> tuple[int, int, str]:
    """The common comparison window bounds in UTC ms, and its start.

    Without a recorded served range the window runs from the first pair's
    entry through one hour after the last pair's entry, and its start is
    ``first_match``. A recorded served range (_tv_served_range_ms) is the
    run TradingView made, so the window covers all of it, its last bar too:
    a trade either side entered there is compared even before the first pair
    or after the last pair's hour. A pair before the recorded start keeps its
    place; the window then starts at that pair. trim_to_common_match_window
    ends the window at the served range's last bar, inclusive.
    """
    lo = min(t.entry_time for t, _ in matched) * 1000
    hi = (max(max(t.entry_time, e.entry_time) for t, e in matched)
          + MATCH_WINDOW_SECONDS) * 1000
    if served_range_ms is None:
        return lo, hi, "first_match"
    served_lo, served_hi = served_range_ms
    start = "served_range" if served_lo <= lo else "first_match"
    return min(lo, served_lo), max(hi, served_hi), start


def trim_to_common_match_window(
    tv: list[TradePair],
    eng: list[TradePair],
    matched: list[tuple[TradePair, TradePair]],
    served_range_ms: tuple[int, int] | None = None,
) -> tuple[list[TradePair], list[TradePair]]:
    """Keep entries inside the common comparison window (_common_window_ms).

    A recorded served range ends at its ``to`` bar, the last bar TradingView
    served, inclusive on both sides. Range-end marks have already been
    removed from both lists before this function and remain paired separately.
    """
    if not matched:
        return tv, eng
    lo, hi, _ = _common_window_ms(matched, served_range_ms)
    if served_range_ms is None:
        tv_trim = [t for t in tv if lo <= t.entry_time * 1000 <= hi]
        eng_trim = [e for e in eng if lo <= e.entry_time * 1000 <= hi]
    else:
        served_hi = served_range_ms[1]
        tv_trim = [t for t in tv if lo <= t.entry_time * 1000 <= served_hi]
        eng_trim = [e for e in eng if lo <= e.entry_time * 1000 <= served_hi]
    return tv_trim, eng_trim


def relative_max(a: float, b: float) -> float:
    denom = max(abs(a), abs(b), 1e-9)
    return abs(a - b) / denom


def _price_delta(a: float, b: float) -> float:
    """Relative difference of the prices as printed in decimal."""
    if not (isfinite(a) and isfinite(b)):
        return relative_max(a, b)
    if a == b:
        return 0.0
    left, right = Decimal(str(a)), Decimal(str(b))
    return float(abs(left - right) / max(abs(left), abs(right)))


def _price_gap(a: float, b: float) -> Fraction | float:
    return abs(_printed_number(a) - _printed_number(b))


def _price_within(a: float, b: float, ratio: float, limit: Fraction | None) -> bool:
    if limit is None:
        return _price_delta(a, b) < ratio
    return _price_gap(a, b) <= limit


def percentile(xs: list[float | Fraction], p: float | Fraction) -> float | Fraction:
    if not xs: return 0.0
    s = sorted(xs)
    k = (len(s) - 1) * p
    f, c = int(k), min(int(k) + 1, len(s) - 1)
    if f == c or s[f] == s[c]: return s[f]
    return s[f] * (c - k) + s[c] * (k - f)


# The best grade: every trade. Both lists are compared as they are printed, one
# row per trade number, before anything is joined, trimmed or paired for the
# grades below.
EXCELLENT_RULE = "every_trade"
EXCELLENT_MEANS = (
    "Excellent: our list of trades is TradingView's list. Every trade that TradingView prints stands\n"
    "in ours with the same side, the same bars, the same entry price, the same exit price and the same\n"
    "size; none is missing and none is extra. A profit agrees to half a cent, because TradingView prints\n"
    "whole cents; above about 130,000 it no longer keeps every cent, and there it is the same number as\n"
    "TradingView keeps."
)
# 3085.7400000000002 is 3085.74: less than a millionth of the market's step, or
# less than 1e-12 of the number itself, is the noise of a floating-point number.
SAME_NUMBER_STEPS = Fraction(1, 10**6)
SAME_NUMBER_SHARE = Fraction(1, 10**12)
# So many comparisons for the rows left over in one bar and direction; beyond
# them the rows are named in list order.
MAX_NAMING_PAIRS = 40_000


@dataclass
class TradeDifference:
    """One trade that isn't the same in both lists, and what differs, in words.

    ``tv`` is None for a trade that only our list has, ``ours`` for one that
    our list lacks. Both are None for a trade number that isn't one entry row
    and one exit row (_odd_numbers).
    """

    said: str
    tv: TradePair | None = None
    ours: TradePair | None = None


@dataclass
class TradeComparison:
    """Both lists, row by row (compare_every_trade)."""

    tv_rows: int = 0
    equal_rows: int = 0
    # Rows of ours outside the compared range that TradingView's list lacks.
    # They say nothing: TradingView's run doesn't reach there.
    outside_rows: int = 0
    differences: list[TradeDifference] = field(default_factory=list)

    @property
    def only_ours(self) -> int:
        return sum(d.tv is None and d.ours is not None for d in self.differences)

    @property
    def odd_numbers(self) -> int:
        return sum(d.tv is None and d.ours is None for d in self.differences)

    def counts(self) -> str:
        """How many trades differ, in words."""
        rows = f"{self.tv_rows} trade{'' if self.tv_rows == 1 else 's'}"
        if not self.differences:
            return f"all {rows} of TradingView's list are in ours, with the same bars, prices and sizes, and no other"
        extra, odd = self.only_ours, self.odd_numbers
        changed = len(self.differences) - extra - odd
        more = " and ".join(filter(None, (
            f"{extra} {'is' if extra == 1 else 'are'} only in ours" if extra else "",
            f"{odd} trade number{' has' if odd == 1 else 's have'} other rows than one entry and its exit" if odd else "")))
        if not changed:
            return f"all {rows} of TradingView's list are in ours, but {more}"
        return f"{changed} of {rows} differ{'s' if changed == 1 else ''}" + (f", and {more}" if more else "")

    def said(self) -> str:
        """The comparison in one sentence, with the first trade that differs."""
        outside = (f" ({self.outside_rows} of ours lie{'s' if self.outside_rows == 1 else ''} outside the range "
                   "of TradingView's run)" if self.outside_rows else "")
        first = f". The first: {self.differences[0].said}" if self.differences else ""
        return f"{self.counts()}{outside}{first}"


def _same_number(a: float, b: float, step: Decimal | None = None) -> bool:
    """Whether two printed numbers are one number; ``step`` is the market's tick or quantity step."""
    if a == b:
        return True
    if not (isfinite(a) and isfinite(b)):
        return False
    left, right = _printed_number(a), _printed_number(b)
    gap = abs(left - right)
    return (gap < SAME_NUMBER_SHARE * max(abs(left), abs(right))
            or (step is not None and gap < SAME_NUMBER_STEPS * Fraction(step)))


def _as_kept_by_tradingview(profit: float) -> float:
    """The nearest 32-bit floating-point number, which is all that TradingView keeps of a profit."""
    try:
        return struct.unpack("f", struct.pack("f", profit))[0]
    except OverflowError:
        return profit


def _same_profit(tv: float, ours: float) -> bool:
    """At most half a cent apart, or the same number once both are kept as TradingView keeps a profit.

    Of 5,641,588 closed trades recorded from TradingView 4,037 lay more than
    half a cent from ours, up to 416.56 in a trade of 11.7 billion. Every one
    of them was the same 32-bit number.

    >>> _same_profit(10.0, 10.005), _same_profit(10.0, 10.0051)
    (True, False)
    >>> _same_profit(4250000.0, 4250000.2), _same_profit(4250000.0, 4250000.4)
    (True, False)
    """
    if tv == ours:
        return True
    if not (isfinite(tv) and isfinite(ours)):
        return False
    return (abs(_printed_number(tv) - _printed_number(ours)) <= _printed_number(TV_PNL_ROUNDING_EPSILON_USD)
            or _as_kept_by_tradingview(tv) == _as_kept_by_tradingview(ours))


def _still_open_rows(tv: list[TradePair]) -> set[int]:
    """The positions with which TradingView's list ends open, by id().

    An older list says "Open" on such an exit row. A newer one names no order
    there, and names one on every other exit; so a list that lacks earlier
    names as well, such as one from another tool, says nothing with it.
    """
    last = max((t.exit_time for t in tv), default=0)
    names = not any(t.exit_signal == "" and t.exit_time < last for t in tv)
    return {id(t) for t in tv
            if t.open_mark or (names and t.exit_signal == "" and t.exit_time == last)}


def _pair_by_profit(
    tv: list[TradePair], ours: list[TradePair],
) -> tuple[list[tuple[TradePair, TradePair]], list[TradePair], list[TradePair]]:
    """Pair rows that agree in everything but perhaps the profit, as many as possible with the same one.

    Returns the pairs with the same profit and the rows left over on each side.
    """
    tv, ours = (sorted(rows, key=lambda t: t.pnl) for rows in (tv, ours))
    pairs, tv_left, ours_left = [], [], []
    i = j = 0
    while i < len(tv) and j < len(ours):
        if _same_profit(tv[i].pnl, ours[j].pnl):
            pairs.append((tv[i], ours[j]))
            i, j = i + 1, j + 1
        elif tv[i].pnl < ours[j].pnl:
            tv_left.append(tv[i])
            i += 1
        else:
            ours_left.append(ours[j])
            j += 1
    return pairs, tv_left + tv[i:], ours_left + ours[j:]


def compare_every_trade(
    tv: list[TradePair],
    eng: list[TradePair],
    *,
    window_ms: tuple[int, int] | None = None,
    mintick: Decimal | None = None,
    qty_step: Decimal | None = None,
    tz=timezone.utc,
) -> TradeComparison:
    """Compare both lists as bags of trades, and name every trade that isn't the same.

    A closed trade is its side, both bars, both prices and its size; a trade
    that stands twice counts twice, and trade numbers and the order of the
    rows don't matter. Its profit is compared too (_same_profit). A position
    that is still open at the end of TradingView's run has no exit yet: its
    side, entry bar, entry price and size count, its closing price, time and
    profit don't. Its partner is a position that is open in ours, or a trade
    of ours that closes in the very bar and at the very price of
    TradingView's last one: a list without our end mark prints it so.

    Every row of TradingView's needs a partner. A row of ours that begins
    outside ``window_ms`` (UTC, both ends included) isn't compared and is
    counted in ``outside_rows``. ``tz`` is the time zone of TradingView's
    list, in which the differences name their bars.

    >>> mk = lambda n, xp, p, **more: TradePair("long", 60, 10.0, 120, xp, 1.0, p, n, **more)
    >>> compare_every_trade([mk(1, 12.0, 2.0), mk(2, 12.0, 2.0)], [mk(7, 12.0, 2.004), mk(9, 12.0, 2.0)]).said()
    "all 2 trades of TradingView's list are in ours, with the same bars, prices and sizes, and no other"
    >>> compare_every_trade([mk(1, 12.0, 2.0)], [mk(1, 12.5, 2.5)]).said()
    "1 of 1 trade differs. The first: TradingView's trade 1, long, entered 1970-01-01 00:01: exit price 12, ours 12.5"
    """
    def bar(seconds: int) -> str:
        return f"{datetime.fromtimestamp(seconds, tz=tz):%Y-%m-%d %H:%M}"

    def said(value: float) -> str:
        return format(Decimal(str(value)).normalize(), "f") if isfinite(value) else str(value)

    def entry(t: TradePair) -> tuple[str, int, float, float]:
        return t.direction, t.entry_time, t.entry_price, t.qty

    def row(t: TradePair) -> tuple:
        return (*entry(t), t.exit_time, t.exit_price)

    result = TradeComparison(tv_rows=len(tv))
    still_open = _still_open_rows(tv)
    ours: dict[tuple, list[TradePair]] = {}
    for e in eng:
        ours.setdefault(row(e), []).append(e)
    closed: dict[tuple, list[TradePair]] = {}
    for t in tv:
        if id(t) not in still_open:
            closed.setdefault(row(t), []).append(t)
    left: list[TradePair] = []
    for key, rows in closed.items():
        if key not in ours:
            left += rows
            continue
        pairs, tv_left, ours[key] = _pair_by_profit(rows, ours[key])
        result.equal_rows += len(pairs)
        left += tv_left
    open_ours: dict[tuple, list[TradePair]] = {}
    for rows in ours.values():
        for e in rows:
            if e.open_mark:
                open_ours.setdefault(entry(e), []).append(e)
    taken: set[int] = set()
    for t in tv:
        if id(t) not in still_open:
            continue
        partner = next((e for e in (*open_ours.get(entry(t), ()), *ours.get(row(t), ()))
                        if id(e) not in taken), None)
        if partner is None:
            left.append(t)
        else:
            taken.add(id(partner))
            result.equal_rows += 1

    # What is left over is paired within its entry bar and direction, the most
    # alike first, only to say what differs.
    def differs(t: TradePair, e: TradePair) -> list[str]:
        told = []
        if not _same_number(t.entry_price, e.entry_price, mintick):
            told.append(f"entry price {said(t.entry_price)}, ours {said(e.entry_price)}")
        if not _same_number(t.qty, e.qty, qty_step):
            told.append(f"size {said(t.qty)}, ours {said(e.qty)}")
        same_bar = t.exit_time == e.exit_time
        same_price = _same_number(t.exit_price, e.exit_price, mintick)
        if id(t) in still_open:
            if not (e.open_mark or (same_bar and same_price)):
                told.append(f"still open at the end of TradingView's list on {bar(t.exit_time)}, "
                            f"ours closed on {bar(e.exit_time)} at {said(e.exit_price)}")
            return told
        if not same_bar:
            theirs, own = bar(t.exit_time), bar(e.exit_time)
            told.append(f"closed on {theirs}, ours {own[11:] if own[:10] == theirs[:10] else own}")
        if not same_price:
            told.append(f"exit price {said(t.exit_price)}, ours {said(e.exit_price)}")
        # Another price or size brings another profit with it.
        if not told and not _same_profit(t.pnl, e.pnl):
            told.append(f"profit {said(t.pnl)}, ours {said(e.pnl)}")
        return told

    bars: dict[tuple[str, int], tuple[list[TradePair], list[TradePair]]] = {}
    for t in left:
        bars.setdefault((t.direction, t.entry_time), ([], []))[0].append(t)
    for rows in ours.values():
        for e in rows:
            if id(e) not in taken:
                bars.setdefault((e.direction, e.entry_time), ([], []))[1].append(e)
    changed: list[TradeDifference] = []
    extra: list[TradeDifference] = []
    for (direction, entry_time), (theirs, own) in bars.items():
        theirs.sort(key=lambda t: t.trade_num)
        own.sort(key=lambda e: e.trade_num)
        if len(theirs) * len(own) <= MAX_NAMING_PAIRS:
            order = sorted(
                (len(differs(t, e)), abs(t.exit_time - e.exit_time), relative_max(t.entry_price, e.entry_price),
                 relative_max(t.exit_price, e.exit_price), relative_max(t.qty, e.qty), i, j)
                for i, t in enumerate(theirs) for j, e in enumerate(own))
        else:
            order = [(0, i, i) for i in range(min(len(theirs), len(own)))]
        tv_named, ours_named = set(), set()
        for *_, i, j in order:
            if i in tv_named or j in ours_named:
                continue
            tv_named.add(i)
            ours_named.add(j)
            t, e = theirs[i], own[j]
            told = differs(t, e)
            if not told:
                result.equal_rows += 1
                continue
            changed.append(TradeDifference(
                f"TradingView's trade {t.trade_num}, {direction}, entered {bar(entry_time)}: {'; '.join(told)}", t, e))
        for i, t in enumerate(theirs):
            if i not in tv_named:
                changed.append(TradeDifference(
                    f"TradingView's trade {t.trade_num}, {direction}, entered {bar(entry_time)} "
                    f"at {said(t.entry_price)}: missing in ours", t))
        for j, e in enumerate(own):
            if j in ours_named:
                continue
            if window_ms is not None and not window_ms[0] <= e.entry_time * 1000 <= window_ms[1]:
                result.outside_rows += 1
                continue
            extra.append(TradeDifference(
                f"our trade {e.trade_num}, {direction}, entered {bar(entry_time)} "
                f"at {said(e.entry_price)}: only in ours", ours=e))
    changed.sort(key=lambda d: d.tv.trade_num)
    extra.sort(key=lambda d: (d.ours.entry_time, d.ours.trade_num))
    result.differences = changed + extra
    return result


def _range_hints(
    compared: TradeComparison, tv: list[TradePair], prices_from_ms: int | None, tz,
) -> list[str]:
    """Why whole parts of the lists differ: our run didn't begin or end where TradingView's did."""
    def bar(seconds: int) -> str:
        return f"{datetime.fromtimestamp(seconds, tz=tz):%Y-%m-%d %H:%M}"

    if not compared.differences or not tv:
        return []
    hints = []
    still_open = _still_open_rows(tv)
    first = min(t.entry_time for t in tv)
    if prices_from_ms is not None and first * 1000 < prices_from_ms:
        hints.append(f"TradingView's first trade is on {bar(first)}, your price file begins on "
                     f"{bar(prices_from_ms // 1000)}: give prices from the beginning of TradingView's run, "
                     "or export its list for dates that your prices cover")
    ends = [d.tv.exit_time for d in compared.differences
            if d.tv is not None and d.ours is not None and id(d.tv) in still_open
            and d.ours.exit_time > d.tv.exit_time]
    if ends:
        hints.append(f"TradingView's run ends on {bar(max(ends))} with a position still open, ours goes on: "
                     "cut the price file behind that bar")
    return hints


# Grids measured on TradingView with owned scripts. Map (slots, points) to
# (chart milliseconds, lower seconds, required input seconds) for magnified bars.
_HISTORY_TICK_GRIDS = {
    (0, 4): None,
    (6, 24): (60_000, 10, 10),
    (7, 29): (900_000, 120, 60),
    (8, 33): (900_000, 120, 60),
}


def _declares_history_ticks(source):
    with source.open(encoding="utf-8") as stream:
        content = stream.read()
    if "calc_on_every_history_tick" not in content:
        return False
    clean = _PINE_NON_CODE_PATTERN.sub(" ", content)
    for decl in re.finditer(r"(?m)^\s*strategy\s*\(", clean):
        depth = 1
        for end in range(decl.end(), len(clean)):
            depth += (clean[end] == "(") - (clean[end] == ")")
            if not depth:
                if re.search(r"\bcalc_on_every_history_tick\s*=\s*true\b", clean[decl.end():end]):
                    return True
                break
    return False


def _history_tick_verdict(strategy_dir, meta):
    """Check the run's own input and execution record before reading either CSV."""
    has_reference = "tv_history_tick_reference" in meta
    reference = meta.get("tv_history_tick_reference")
    declared = False
    if not has_reference:
        source = strategy_dir / "strategy.pine"
        if source.is_file():
            declared = _declares_history_ticks(source)
            if not declared:
                return None
    path = strategy_dir / "engine_history_tick_coverage.json"
    has_report = path.exists()
    # No reference and no run record: the coverage rule does not apply, so base grading proceeds.
    if not has_reference and not has_report:
        return None
    try:
        if has_report:
            with path.open(encoding="utf-8") as stream:
                document = json.load(stream)
        else:
            document = {}
    except (ValueError, OSError) as error:
        return "NOT COMPARED", f"invalid engine history coverage: required=chart rows; actual={error}"
    if not isinstance(document, dict):
        return "NOT COMPARED", f"malformed history coverage; required=run document; actual={document!r}"
    actual = document.get("bars")
    if has_report and document.get("reference") != reference:
        return ("NOT COMPARED", f"reference changed since run; required={reference!r}; "
                f"actual={document.get('reference')!r}")
    if actual is None and not declared and not has_reference and not document.get("reason"):
        return None  # no request for history ticks and no run evidence

    def length(value):
        return len(value) if isinstance(value, list) else "unavailable"
    def clock_seconds(value):
        if not isinstance(value, str) or not re.fullmatch(r"[1-9][0-9]{0,9}[sm]", value):
            return 0
        return int(value[:-1]) * (60 if value[-1] == "m" else 1)

    def field(row, name):
        value = row.get(name)
        return value if value is not None else "unavailable"

    def summary(ref, run):
        bodies = field(run, "bodies") if run.get("bodies") is not None else "not run"
        return (f"required_input_clock={field(ref, 'required_input_clock')}; "
                f"actual_input_clock={field(run, 'actual_input_clock')}; "
                f"lower_slots={field(run, 'actual_slots')}/{field(ref, 'required_slots')}; "
                f"required_points={field(ref, 'required_points')}; actual_points={field(run, 'actual_points')} "
                f"({field(run, 'path_kind')}); bodies={bodies}")

    def labels(rows):
        return [row.get("chart_open_ms") if isinstance(row, dict) else None for row in rows]

    if ((has_reference and (not isinstance(reference, list) or not reference))
            or not isinstance(actual, list) or not actual):
        reason = "missing history coverage or reference" if has_reference else "missing history coverage"
        required_rows = length(reference) if has_reference else "at least 1"
        notes = [f"{document.get('reason') or reason}; "
                 f"required_rows={required_rows}; actual_rows={length(actual)}"]
        if isinstance(actual, list):
            for row in actual:
                if isinstance(row, dict):
                    notes.append(f"bar={field(row, 'chart_open_ms')} NOT COMPARED: "
                                 f"{row.get('reason') or 'reference unavailable'}; {summary({}, row)}")
        return "NOT COMPARED", "\n".join(notes)

    actual_labels = labels(actual)
    expected_labels = labels(reference) if has_reference else None
    if (any(type(x) is not int for x in actual_labels)
            or any(a >= b for a, b in zip(actual_labels, actual_labels[1:]))
            or (has_reference and (expected_labels != actual_labels
                                   or any(type(x) is not int for x in expected_labels)))):
        expected = expected_labels if has_reference else "strictly increasing integer chart opens"
        notes = [f"chart alignment; required={expected}; actual={actual_labels}"]
        for row in actual:
            if isinstance(row, dict) and row.get("reason"):
                notes.append(f"bar={row.get('chart_open_ms')} NOT COMPARED: {row['reason']}; "
                             + summary({} if has_reference else row, row))
        return "NOT COMPARED", "\n".join(notes)

    def valid_count(x):
        return type(x) is int and x >= 0

    def price(x):
        return ((type(x) is float and isfinite(x))
                or (type(x) is int and abs(x) <= sys.float_info.max))

    notes = []
    failed = False
    for index, run in enumerate(actual):
        required = reference[index] if has_reference else run
        label = f"bar={run['chart_open_ms']}"
        info = summary(required, run)
        wanted = required.get("required_points")
        slots = required.get("required_slots")
        need_clock = clock_seconds(required.get("required_input_clock"))
        got_clock = clock_seconds(run.get("actual_input_clock"))
        reason = run.get("reason") or document.get("reason")
        if not reason and (type(required.get("chart_end_ms")) is not int
                           or required["chart_end_ms"] <= required["chart_open_ms"]
                           or not all(isinstance(required.get(k), str) and required[k]
                                      for k in ("session", "timezone"))):
            reason = (f"invalid reference interval; required={required}; actual={run}" if has_reference
                      else f"invalid chart interval; required=end after open, session and timezone; actual={run}")
        if not reason and has_reference:
            for key in ("chart_end_ms", "session", "timezone", "required_input_clock",
                        "required_slots", "required_points"):
                if required.get(key) is None or required[key] != run.get(key):
                    reason = f"{key} required={field(required, key)} actual={field(run, key)}"
                    break
        shape = (slots, wanted)
        if not reason and (not valid_count(slots) or not valid_count(wanted) or shape not in _HISTORY_TICK_GRIDS):
            reason = "unmeasured input shape"
        if not reason and not has_reference and slots:
            grid = (run["chart_end_ms"] - run["chart_open_ms"],
                    clock_seconds(run.get("lower_clock")) or "unavailable", need_clock or "unavailable")
            if grid != _HISTORY_TICK_GRIDS[shape]:
                reason = (f"unmeasured input shape (chart ms, lower s, input s); "
                          f"required={_HISTORY_TICK_GRIDS[shape]}; actual={grid}")
        clock = required.get("required_input_clock")
        if not slots and isinstance(clock, str) and re.fullmatch(r"[1-9][0-9]{0,9}[DWM]", clock):
            # A chart walked on its own daily, weekly or monthly bars ("1D", "1W", "1M"): the same clock.
            clock_differs = run.get("actual_input_clock") != clock
        else:
            clock_differs = not need_clock or not got_clock or need_clock % got_clock
        if not reason and (clock_differs
                           or not valid_count(run.get("actual_slots")) or run["actual_slots"] != slots
                           or not valid_count(run.get("actual_points")) or run["actual_points"] != wanted
                           or run.get("path_kind") != ("retained lower" if slots else "chart OHLC only")):
            reason = "input coverage differs"
        if not reason and (type(run.get("available_from_ms")) is not int
                           or type(run.get("available_to_ms")) is not int
                           or run["available_from_ms"] > required["chart_open_ms"]
                           or run["available_to_ms"] < required["chart_end_ms"]):
            reason = (f"required_interval=[{required['chart_open_ms']},{required['chart_end_ms']}); "
                      f"available_interval=[{field(run, 'available_from_ms')},{field(run, 'available_to_ms')})")
        missing = ""
        if run.get("missing_from_ms") is not None or run.get("missing_to_ms") is not None:
            missing = f"; missing_interval=[{field(run, 'missing_from_ms')},{field(run, 'missing_to_ms')})"
        if reason or missing or run.get("bodies") is None:
            notes.append(f"{label} NOT COMPARED: {reason or 'incomplete history execution'}; {info}{missing}")
            continue
        if not valid_count(run.get("bodies")) or run["bodies"] != wanted:
            if has_reference:
                failed = True
                notes.append(f"{label} FAIL: execution count; {info}; point prices NOT COMPARED")
            else:
                notes.append(f"{label} NOT COMPARED: execution count; {info}")
            continue
        if not has_reference or "quotes" not in required:
            continue
        quotes, observed = required["quotes"], run.get("observations")
        if (not isinstance(quotes, list) or not isinstance(observed, list)
                or len(quotes) != wanted or len(observed) != wanted):
            notes.append(f"{label} NOT COMPARED: ordered quotes; required={length(quotes)}; "
                         f"actual={length(observed)}; {info}")
            continue
        if (not all(price(q) for q in quotes)
                or not all(isinstance(p, list) and len(p) == 2 and type(p[0]) is int
                           and p[0] > 0 and price(p[1]) for p in observed)
                or any(a[0] >= b[0] for a, b in zip(observed, observed[1:]))):
            notes.append(f"{label} NOT COMPARED: invalid ordered observations; required={quotes}; actual={observed}")
            continue
        for i, (q, (_, value)) in enumerate(zip(quotes, observed), 1):
            if q != value:
                failed = True
                notes.append(f"{label} execution={i} FAIL: required_quote={q}; actual_quote={value}")
    return (("FAIL" if failed else "NOT COMPARED"), "\n".join(notes)) if notes else None


def analyze_strategy(strategy_dir: Path) -> VerificationResult:
    """Analyze one strategy using the canonical parity rubric.

    This is the single structured API for both the CLI and generated reports.
    Keep all tier-affecting and metric-affecting logic inside this function.
    """
    rel = strategy_dir.name
    if strategy_dir.parent.name in CORPUS_CATEGORIES:
        rel = f"{strategy_dir.parent.name}/{strategy_dir.name}"
    meta = load_strategy_metadata(strategy_dir)
    units, units_refusal = _strategy_units(strategy_dir, meta)
    mintick, point_value, qty_step = (units[name] for name in UNITS)
    units_absent = [name for name in UNITS if units[name] is None]
    money_tick = (Fraction(mintick) * Fraction(point_value)
                  if mintick is not None and point_value is not None else None)
    tv_path = strategy_dir / str(meta.get("tv_trades_csv", "tv_trades.csv"))
    eng_path = strategy_dir / "engine_trades.csv"
    history = _history_tick_verdict(strategy_dir, meta)
    if history and history[0] == "FAIL":
        return VerificationResult(strategy_dir=strategy_dir, rel=rel, label=history[0], notes=history[1],
                                  tv_path=tv_path, eng_path=eng_path, tv_exists=tv_path.exists(),
                                  eng_exists=eng_path.exists(), units_absent=units_absent)

    def with_history(result: VerificationResult) -> VerificationResult:
        if history:
            status, reason = history
            result.comparison_status["history_ticks"] = status
            note = f"history_ticks {status}: {reason}"
            result.notes = f"{result.notes}\n{note}" if result.notes else note
        return result

    if not tv_path.exists() or not eng_path.exists():
        return with_history(VerificationResult(
            strategy_dir=strategy_dir,
            rel=rel,
            label="missing",
            units_absent=units_absent,
            notes="tv_trades.csv or engine_trades.csv missing",
            tv_path=tv_path,
            eng_path=eng_path,
            tv_exists=tv_path.exists(),
            eng_exists=eng_path.exists(),
        ))
    # Not before here: a strategy without both lists is missing, whatever its units.
    if units_refusal:
        raise UnitsError(units_refusal)

    tv_raw_all = parse_trades(tv_path, tz=tv_tzinfo(meta))
    eng_raw_all = parse_trades(eng_path, tz=timezone.utc)
    # A tape that was cut says nothing about a trade that ended at the cut or
    # later, so such a trade is compared on neither side.
    cut_end_ms = _tv_trades_cut_end_ms(meta)
    cut_rows = []
    if cut_end_ms is not None:
        cut_rows = [(side, t) for side, rows in (("TV", tv_raw_all), ("engine", eng_raw_all))
                    for t in rows if t.exit_time * 1000 >= cut_end_ms]
        tv_raw_all = [t for t in tv_raw_all if t.exit_time * 1000 < cut_end_ms]
        eng_raw_all = [t for t in eng_raw_all if t.exit_time * 1000 < cut_end_ms]
    # The entry keys TradingView proves to hold two or more physical entries
    # (distinct non-empty Signals at one time/price/direction) are read from
    # the tape as exported, BEFORE the marks pair off below: an Open row's
    # entry is a fill with a Signal like any other, and a key it helps prove
    # stays proven when its lot leaves the list as a mark pair. The same
    # pre-pairing keys steer consolidation, as they did before pairing
    # existed, so a preserved key's remaining fragments are not reunited
    # merely because the lot that proved it is now a pair.
    distinct_tv_entry_keys = distinct_entry_fill_keys(tv_raw_all)
    # A lot still open at the range's end is marked twice — TV's "Open" row
    # and the engine's range-end row — and the two marks pair lot for lot
    # BEFORE anything else looks at the rows (pair_range_end_marks). Each
    # pair is a matched trade with a gated entry and nothing else gated; the
    # rows themselves leave both sides here, so no consolidation, alignment,
    # trim, schedule aggregate or percentile ever sees a mark's cent-rounded
    # P&L or its exit. Nothing pairs on a tape without Open rows or an
    # engine CSV without a marked row, and the lists pass through as read.
    tv_printed, eng_printed = tv_raw_all, eng_raw_all
    mark_pairs, tv_raw_all, eng_raw_all = pair_range_end_marks(tv_raw_all, eng_raw_all)
    tv = list(tv_raw_all)
    eng = list(eng_raw_all)
    # Reunite TradingView/engine fragment rows (qty_step rounding remainders or
    # FIFO partial-close lots of one fill) into a single logical trade BEFORE
    # pairing, symmetrically on both sides, so the entry-time matcher does not
    # cross-pair same-entry lots. No-op for un-fragmented strategies.
    tv = consolidate_fragments(
        tv, preserve_entry_keys=distinct_tv_entry_keys)
    eng = consolidate_fragments(
        eng, preserve_entry_keys=distinct_tv_entry_keys,
        identity_field="entry_identity")
    matched = align_by_time(tv, eng)
    # A mark pair anchors the common window like any other match: the lots
    # open at the range's end are its trailing edge, and a TV trade closed
    # between the last interior match and those lots stays in the window,
    # unmatched, as it did when the marks paired through the matcher.
    # The range TradingView served, when the reference records it, is in the
    # window too (_common_window_ms): an engine trade there that TradingView
    # never had counts as an extra, and a TradingView trade there that the
    # engine never had counts as missing, before the first pair as well. Its
    # last bar is in the window on both sides (trim_to_common_match_window).
    window_pairs = matched + mark_pairs
    served_range = _tv_served_range_ms(meta)
    window_lo, window_hi, window_start = (
        _common_window_ms(window_pairs, served_range) if window_pairs else (None, None, None))
    tv_cmp, eng_cmp = trim_to_common_match_window(tv, eng, window_pairs, served_range)
    matched = align_by_time(tv_cmp, eng_cmp)

    # Optional interior trim: drop edge / warmup bars from the headline stats.
    trim_bars = int(meta.get("trim_bars", 0) or 0)
    warmup_bars = int(meta.get("warmup_bars", 0) or 0)
    first_ms, last_ms, bar_ms = _ohlcv_span_ms(
        strategy_dir, ohlcv_csv=str(meta["ohlcv_csv"]) if "ohlcv_csv" in meta else None)
    # A declared positive bar interval wins over the first observed gap.
    declared_bar_ms = meta.get("bar_ms")
    if type(declared_bar_ms) is int and declared_bar_ms > 0:
        bar_ms = declared_bar_ms
    # The best grade: both lists as they are printed, row by row. It knows no
    # edge and no warm-up bars, and its range is the one above.
    every_trade = compare_every_trade(
        tv_printed, eng_printed,
        window_ms=((window_lo, window_hi if served_range is None else served_range[1])
                   if window_pairs else None),
        mintick=mintick, qty_step=qty_step, tz=tv_tzinfo(meta))
    every_trade.differences += [TradeDifference(f"{whose} {said}")
                                for whose, path in (("TradingView's", tv_path), ("our", eng_path)) for said in _odd_numbers(path)]
    range_hints = _range_hints(every_trade, tv_printed, first_ms, tv_tzinfo(meta))
    bounds = interior_time_bounds(trim_bars, warmup_bars, first_ms, last_ms, bar_ms)
    if bounds is not None:
        tv_gate = [t for t in tv_cmp if is_interior(t.entry_time * 1000, bounds)]
        eng_gate = [e for e in eng_cmp if is_interior(e.entry_time * 1000, bounds)]
    else:
        tv_gate, eng_gate = tv_cmp, eng_cmp

    if not matched and not mark_pairs:
        tv_gate_n, eng_gate_n = len(tv_gate), len(eng_gate)
        count_abs_delta = tv_gate_n + eng_gate_n
        closed_tv = sum(not t.open_mark for t in tv_gate)
        count_ok = count_abs_delta == 0
        label = _apply_declared_tier_override("minimal", meta)
        return with_history(VerificationResult(
            strategy_dir=strategy_dir,
            rel=rel,
            label=label,
            profile=resolve_profile(strategy_dir, meta),
            notes=str(meta.get("notes", "")).strip() or "no aligned trades",
            tv_path=tv_path,
            eng_path=eng_path,
            no_aligned_trades=True,
            units_absent=units_absent,
            cut_rows=cut_rows,
            tv_count=len(tv_cmp),
            eng_count=len(eng_cmp),
            tv_raw_count=len(tv),
            eng_raw_count=len(eng),
            tv_gate_count=tv_gate_n,
            eng_gate_count=eng_gate_n,
            trim_bars=trim_bars,
            warmup_bars=warmup_bars,
            bounds=bounds,
            common_window_start=window_start,
            coverage_tv_count=closed_tv,
            unmatched_total=closed_tv,
            unmatched_in_window=max(tv_gate_n, eng_gate_n),
            count_delta=count_abs_delta / max(tv_gate_n, eng_gate_n, 1),
            count_abs_delta=count_abs_delta,
            net_count_abs_delta=abs(tv_gate_n - eng_gate_n),
            gross_unmatched_count=count_abs_delta,
            count_ok=count_ok,
            every_trade=every_trade,
            range_hints=range_hints,
        ))

    # Resolve parity profile (strict vs production) per probe.
    profile = resolve_profile(strategy_dir, meta)
    # Grade from an owned snapshot, then retain that same configuration for
    # reporting. A resolver or report consumer cannot change this receipt.
    thresh = dict(parity_for_profile(profile))
    grading_policy = {
        "excellent": EXCELLENT_RULE,
        "profile": profile,
        "thresholds": thresh,
        "aggregation": "p90",
        "percentile": 0.90,
        "scope": "per_probe",
        "comparison": "<",
        "count_rule": "exact",
        "count_basis": "unmatched_both_sides",
    }
    grade_percentile = grading_policy["percentile"]
    rank = Fraction(str(grade_percentile))
    pnl_limit = PRODUCTION_PNL_TICKS if profile == "production" else STRICT_PNL_TICKS
    entry_limit = exit_limit = None
    if mintick is not None:
        tick = Fraction(mintick)
        if profile == "production":
            entry_limit = PRODUCTION_ENTRY_TICKS * tick
            exit_limit = PRODUCTION_EXIT_TICKS * tick
        else:
            entry_limit = STRICT_ENTRY_TICKS * tick
            exit_limit = STRICT_EXIT_TICKS * tick

    def _split_interior(pairs: list[tuple[TradePair, TradePair]]) -> list[tuple[TradePair, TradePair]]:
        if bounds is None:
            return pairs
        return [(t, e) for (t, e) in pairs if is_interior(t.entry_time * 1000, bounds)]

    gating_matched = _split_interior(matched)
    # The mark pairs are matched trades on both sides of every count: the
    # gate pools, the gated matches, the coverage numerator and denominator.
    # Their rows left the lists above, so they are added back as a number —
    # the same number on each side, interior-trimmed like the pools.
    gate_marks = _split_interior(mark_pairs)
    n_gate_marks = len(gate_marks)
    tv_gate_n = len(tv_gate) + n_gate_marks
    eng_gate_n = len(eng_gate) + n_gate_marks

    net_count_abs_delta = abs(tv_gate_n - eng_gate_n)
    # Each unmatched gated trade counts, even when the two list sizes agree.
    # Count only pairs with both rows in the gated pools.
    tv_gate_ids = {id(t) for t in tv_gate}
    eng_gate_ids = {id(e) for e in eng_gate}
    count_matched_n = n_gate_marks + sum(
        id(t) in tv_gate_ids and id(e) in eng_gate_ids for t, e in matched
    )
    unmatched_tv = tv_gate_n - count_matched_n
    unmatched_engine = eng_gate_n - count_matched_n
    count_abs_delta = unmatched_tv + unmatched_engine
    count_delta = count_abs_delta / max(tv_gate_n, eng_gate_n, 1)
    # A mark pair's entry is a fill on both sides, so the identity gate
    # sees it with the others: the engine's range-end row must carry an
    # entry incarnation at a TV-proven multi-entry key exactly as any
    # closed trade's entry must. The pairs are added back to the gate
    # pools they left, trimmed like them.
    distinct_entry_mismatches = distinct_entry_fill_mismatches(
        tv_gate + [t for t, _ in gate_marks],
        eng_gate + [e for _, e in gate_marks],
        distinct_tv_entry_keys)
    distinct_entry_identity_ok = distinct_entry_mismatches == 0
    # The entry of a mark pair is a fill on both sides and is gated with the
    # others; appended after the matched pairs so the diagnostic display
    # (zip with ``matched``) keeps its alignment.
    entry_deltas = ([_price_delta(t.entry_price, e.entry_price) for t, e in gating_matched]
                    + [_price_delta(t.entry_price, e.entry_price) for t, e in gate_marks])
    # A TV Open row with no engine mark to pair with (the engine never
    # opened the lot, or closed it for real before the range's end) is an
    # ordinary row from here on: matched by entry, it carries its exit and
    # P&L deltas — TV held the position to the end and the engine did not,
    # which is a real divergence; unmatched, it leaves the coverage
    # denominator below, as it always has.
    exit_deltas  = [_price_delta(t.exit_price, e.exit_price) for t, e in gating_matched]
    # Scale each comparison by its own position before taking the percentile.
    # Keep relative P&L for reports and for grading without a money unit.
    pnl_deltas: list[float] = []
    pnl_ticks: list[Fraction | float] = []
    for t, e in gating_matched:
        if money_tick is None:
            tv_pnl, eng_pnl = t.pnl, e.pnl
            raw_qty, normalized_qty = e.qty, t.qty
        else:
            tv_pnl, eng_pnl = _printed_number(t.pnl), _printed_number(e.pnl)
            raw_qty, normalized_qty = _printed_number(e.qty), _printed_number(t.qty)
        tv_unit = _money_unit(money_tick, normalized_qty)
        if not tv_pnl or abs(tv_pnl) < _near_zero(tv_unit):
            continue
        # Keep the position size with each comparison: the actual engine
        # size for raw money, the reference size after normalization.
        comparisons = [(eng_pnl - tv_pnl, raw_qty, _money_unit(money_tick, raw_qty))]
        if t.qty > 1e-9 and e.qty > 1e-9 and t.qty != e.qty:
            tv_qty, eng_qty = Decimal(str(t.qty)), Decimal(str(e.qty))
            # Qty-normalized comparison isolates per-unit price/commission
            # parity from tiny equity-derived sizing drift between two
            # independently compounded simulations — but ONLY inside
            # QTY_NORM_STEPS (QTY_NORM_BAND without a step): a large sizing
            # divergence is a bug the PnL gate must surface, not rescale away.
            if eng_qty.is_finite() and _within_qty_band(tv_qty, eng_qty, qty_step):
                comparisons.append((eng_pnl * (normalized_qty / raw_qty) - tv_pnl,
                                    normalized_qty, tv_unit))
        if any(abs(diff) < _rounding_epsilon(unit) for diff, _, unit in comparisons):
            pnl_deltas.append(0.0)
            if money_tick is not None:
                pnl_ticks.append(Fraction(0))
            continue
        # Mechanistic exit-coupled forgiveness (replaces the former heuristic
        # escape hatches): a per-trade PnL miss is forgiven ONLY when it is
        # arithmetically explained by this same trade's exit-price drift AND
        # that drift is itself inside the profile's exit tolerance. The exit
        # gate owns exit-price correctness; the PnL gate then fails only on
        # UNEXPLAINED money differences (commission, funding, sizing,
        # rounding) — each gate points at a distinct bug class.
        exit_change = (e.exit_price - t.exit_price if money_tick is None else
                       (_printed_number(e.exit_price) - _printed_number(t.exit_price))
                       * Fraction(point_value))
        if t.direction != "long":
            exit_change = -exit_change
        if _price_within(t.exit_price, e.exit_price, thresh["exit"], exit_limit) and any(
            abs(diff - qty * exit_change) <= _rounding_epsilon(unit)
            for diff, qty, unit in comparisons
        ):
            pnl_deltas.append(0.0)
            if money_tick is not None:
                pnl_ticks.append(Fraction(0))
            continue
        if money_tick is not None:
            pnl_ticks.append(min(_pnl_ticks(diff, unit) for diff, _, unit in comparisons))
            pnl_deltas.append(float(min(abs(diff) for diff, _, _ in comparisons) / abs(tv_pnl)))
            continue
        if not (isfinite(t.pnl) and isfinite(e.pnl)):
            abs_diff = min(abs(diff) for diff, _, _ in comparisons)
            pnl_deltas.append(abs_diff / abs(t.pnl))
            continue
        # Form the scored difference from the decimal amounts before division.
        tv_amount, eng_amount = Decimal(str(t.pnl)), Decimal(str(e.pnl))
        money_diff = abs(eng_amount - tv_amount)
        if len(comparisons) == 2:
            money_diff = min(money_diff, abs(eng_amount * tv_qty / eng_qty - tv_amount))
        pnl_deltas.append(float(money_diff / abs(tv_amount)))

    entry_p90 = percentile(entry_deltas, grade_percentile)
    exit_p90  = percentile(exit_deltas,  grade_percentile)
    pnl_p90   = percentile(pnl_deltas,   grade_percentile) if pnl_deltas else 0.0
    pnl_tick_p90 = percentile(pnl_ticks, rank) if money_tick is not None else None
    # Keep percentage diagnostics comparable across reports. Grade printed
    # price gaps separately: a percentile of ratios cannot be converted back
    # to a gap when the trades have different prices.
    entry_gap = exit_gap = None
    if mintick is not None:
        entry_gap = percentile([_price_gap(t.entry_price, e.entry_price)
                                for t, e in gating_matched + gate_marks], rank)
        exit_gap = percentile([_price_gap(t.exit_price, e.exit_price)
                               for t, e in gating_matched], rank)

    # Fragmented FIFO grids can have exact entry and position-level close
    # events while entry-grouped consolidation smears exit prices across
    # different FIFO lot boundaries. Below the same gross-count percentage
    # limit as strong grading, score exit/PnL on the raw exit schedule instead
    # of the consolidated deal blend.
    tv_sched_rows, eng_sched_rows = schedule_rows_for_gate(
        tv_raw_all, eng_raw_all, tv_gate, eng_gate, gating_matched
    )
    fragmented_fifo = (
        has_cross_entry_fifo_allocation(tv_sched_rows, identity_field="entry_signal")
        or has_cross_entry_fifo_allocation(eng_sched_rows, identity_field="entry_identity")
    )
    if gating_matched and fragmented_fifo and entry_p90 < 1e-12 and count_delta < STRONG_COUNT_DELTA:
        sched_exit_deltas, sched_pnl_deltas, sched_ticks = _schedule_metrics(
            tv_sched_rows, eng_sched_rows, money_tick=money_tick)
        if sched_exit_deltas:
            sched_exit_p90 = percentile(sched_exit_deltas, grade_percentile)
            if sched_exit_p90 <= exit_p90:
                exit_deltas = sched_exit_deltas
                exit_p90 = sched_exit_p90
                # The schedule scores unmatched quantities (0/100%), not prices.
                exit_gap = None
        if sched_pnl_deltas:
            sched_pnl_p90 = percentile(sched_pnl_deltas, grade_percentile)
            if (sched_ticks <= pnl_tick_p90 if money_tick is not None
                    else sched_pnl_p90 <= pnl_p90):
                pnl_deltas = sched_pnl_deltas
                pnl_p90 = sched_pnl_p90
                pnl_tick_p90 = sched_ticks

    if entry_gap is not None:
        grading_policy["price_limits"] = {
            "entry": float(entry_limit), "entry_p90": float(entry_gap), "comparison": "<=",
        }
        if exit_gap is not None:
            grading_policy["price_limits"].update(exit=float(exit_limit), exit_p90=float(exit_gap))
    if pnl_tick_p90 is not None:
        grading_policy["pnl_ticks"] = {
            "limit": float(pnl_limit), "p90": float(pnl_tick_p90), "comparison": "<=",
        }

    # --- Report-only field-coverage deltas (NOT gated) ---
    # Extends the historical 4-dimension gate (count/entry/exit/pnl) to qty,
    # pnl_pct, MFE, MAE, plus p100 worst-case and an unmatched-in-window count,
    # so tail / masked divergences are surfaced rather than absorbed. These do
    # NOT affect the tier label (report-only field coverage). A mark pair's
    # qty is a fill's and is compared; its pnl_pct / MFE / MAE are the mark's
    # and stay out, like its P&L, which is reported at TradingView's precision
    # below: the engine's exact P&L rounded to cents against TV's cents.
    qty_deltas    = ([relative_max(t.qty, e.qty) for t, e in gating_matched]
                     + [relative_max(t.qty, e.qty) for t, e in gate_marks])
    # A pair whose percent is missing on either side (None: the export does
    # not carry it) is not observed, so it is skipped rather than compared.
    pnlpct_deltas = [abs(t.pnl_pct - e.pnl_pct)  # pct-points
                     for t, e in gating_matched
                     if t.pnl_pct is not None and e.pnl_pct is not None]
    open_mark_pnl_misses = [
        abs(round(e.pnl, 2) - t.pnl) if money_tick is None else _price_gap(round(e.pnl, 2), t.pnl)
        for t, e in mark_pairs
    ]
    open_mark_pnl_cent_exact = sum(
        1 for miss, (_, e) in zip(open_mark_pnl_misses, mark_pairs)
        if miss < _rounding_epsilon(_money_unit(money_tick, e.qty)))
    open_mark_pnl_max_abs_usd = float(max(open_mark_pnl_misses, default=0.0))
    mfe_deltas    = [relative_max(t.mfe, e.mfe) for t, e in gating_matched if abs(t.mfe) > 1e-9]
    mae_deltas    = [relative_max(t.mae, e.mae) for t, e in gating_matched if abs(t.mae) > 1e-9]
    entry_p100  = max(entry_deltas)  if entry_deltas  else 0.0
    exit_p100   = max(exit_deltas)   if exit_deltas   else 0.0
    pnl_p100    = max(pnl_deltas)    if pnl_deltas    else 0.0
    qty_p100    = max(qty_deltas)    if qty_deltas    else 0.0
    pnlpct_p100 = max(pnlpct_deltas) if pnlpct_deltas else 0.0
    mfe_p90     = percentile(mfe_deltas, 0.90) if mfe_deltas else 0.0
    mae_p90     = percentile(mae_deltas, 0.90) if mae_deltas else 0.0
    unmatched_in_window = max(tv_gate_n, eng_gate_n) - count_matched_n

    entry_ok = (entry_gap <= entry_limit if entry_gap is not None
                else entry_p90 < thresh["entry"])
    # Count mismatch is a primary reproduction signal. An engine-only and
    # a TV-only trade are two mismatches, even if their net count is zero.
    # Any mismatch is an engine/codegen gap unless separately proven as a
    # TV/export anomaly.
    count_ok = count_abs_delta == 0
    # HARD GATES ONLY. The former heuristic escape hatches (tiny_exit_pnl_noise,
    # strong_exit_pnl_coupling, pnl_validated_exit_noise, and the mae_* waivers)
    # are gone. Every remaining tolerance is principled and visible:
    #   - half a tick for a price and the money of half a tick for a profit:
    #     two lists of one fill can lie as far apart as that;
    #   - the mechanistic exit-coupled PnL forgiveness (pnl_deltas loop above)
    #     stops double-counting a tolerated exit drift as a PnL failure;
    #   - TV-side impossibilities go through the documented anomaly pipeline
    #     (inputs.json expected_tier + ANOMALY.md proof), never hidden gates.
    # A failing gate therefore names a distinct bug class:
    #   count    -> missing/extra trades (signal logic, order lifecycle)
    #   entry    -> entry fill semantics
    #   exit     -> exit fill semantics
    #   pnl      -> UNEXPLAINED money drift (commission, funding, sizing, rounding)
    #   coverage -> engine reproduces only a slice of TV's trading history
    exit_ok = (exit_gap <= exit_limit if exit_gap is not None
               else exit_p90 < thresh["exit"])
    pnl_ok = (pnl_tick_p90 <= pnl_limit if pnl_tick_p90 is not None
              else pnl_p90 < thresh["pnl"])

    # Coverage: matched fraction of ALL closed TV trades (interior-trimmed when
    # declared), NOT of the self-selected common match window — the
    # anti-window-collapse gate. A recorded served range is not self-selected:
    # the window covers that whole range, so coverage reads the windowed list
    # the matcher paired, and a pair on the range's last bar is in both counts.
    # VARIANT: drop STILL-OPEN TV trades from the coverage denominator ONLY
    # when they are UNMATCHED (no engine trade opened at that entry). A matched
    # open row (engine opened AND closed the position for real past window) is
    # a legitimate matched trade and is kept. This never touches the matcher,
    # the count gate, or entry/exit/pnl -- only the coverage denominator.
    _matched_tv_ids = {id(t) for t, _ in matched}
    def _is_dropped_open(t):
        return t.open_mark and id(t) not in _matched_tv_ids
    tv_cov_pool = tv if served_range is None else tv_cmp
    if bounds is not None:
        tv_cov_denom = [t for t in tv_cov_pool
                        if is_interior(t.entry_time * 1000, bounds) and not _is_dropped_open(t)]
        cov_matched = count_matched_n
        cov_denom_n = len(tv_cov_denom) + n_gate_marks
    else:
        tv_cov_denom = [t for t in tv_cov_pool if not _is_dropped_open(t)]
        cov_matched = len(matched) + len(mark_pairs)
        cov_denom_n = len(tv_cov_denom) + len(mark_pairs)
    unmatched_total = max(cov_denom_n - cov_matched, 0)
    coverage = (cov_matched / cov_denom_n) if cov_denom_n else 1.0
    cov_excellent = coverage >= COVERAGE_EXCELLENT
    cov_strong    = coverage >= COVERAGE_STRONG
    cov_moderate  = coverage >= COVERAGE_MODERATE

    # Quantities are compared only in same-bar groups with as many entries on
    # each side; the gated pools and the mark pairs make up those groups.
    qty_mismatches = _find_qty_mismatches(
        gating_matched + gate_marks,
        qty_step=qty_step,
        unequal_groups=_unequal_entry_groups(
            tv_gate + [t for t, _ in gate_marks],
            eng_gate + [e for _, e in gate_marks],
        ),
    )
    qty_mismatch_count = len(qty_mismatches)
    qty_ok = qty_mismatch_count == 0
    tier_unmatched_count = count_abs_delta + qty_mismatch_count
    tier_count_delta = tier_unmatched_count / max(tv_gate_n, eng_gate_n, 1)
    tier_matched_n = max(count_matched_n - qty_mismatch_count, 0)
    tier_cov_matched = max(cov_matched - qty_mismatch_count, 0)
    tier_coverage = (tier_cov_matched / cov_denom_n) if cov_denom_n else 1.0
    tier_cov_strong    = tier_coverage >= COVERAGE_STRONG
    tier_cov_moderate  = tier_coverage >= COVERAGE_MODERATE

    # Excellent is no matter of percentiles: every trade is the same, and where
    # TradingView proves two entries at one bar and price, ours has two as well.
    if not every_trade.differences and distinct_entry_identity_ok:
        label = "excellent"
    elif (
        tier_cov_strong
        and tier_count_delta < STRONG_COUNT_DELTA
        and (entry_gap <= STRONG_ENTRY_TICKS * tick if entry_gap is not None
             else entry_p90 < STRONG_ENTRY_DELTA)
        and (exit_gap <= STRONG_EXIT_TICKS * tick if exit_gap is not None
             else exit_p90 < STRONG_EXIT_DELTA)
        and (pnl_tick_p90 <= STRONG_PNL_TICKS if pnl_tick_p90 is not None
             else pnl_p90 < STRONG_PNL_DELTA)
    ):
        label = "strong"
    elif tier_cov_moderate and tier_matched_n / max(tv_gate_n, 1) >= 0.90:
        label = "moderate"
    elif matched or mark_pairs:
        label = "weak"
    else:
        label = "minimal"

    # Documented-divergence metadata is shared with the no-alignment path.
    # Keeping the precedence in one helper prevents an early-return branch
    # from silently turning declared engine-only/anomaly probes into Minimal.
    label = _apply_declared_tier_override(label, meta)

    notes = ""
    if label != "excellent":
        notes = str(meta.get("notes", "")).strip()
        if not notes:
            failures = [every_trade.said()] if every_trade.differences else []
            if not count_ok:
                failures.append(f"count Δ {count_delta*100:.2f}%")
            if not qty_ok:
                failures.append(
                    f"qty mismatches {qty_mismatch_count}: "
                    f"{_format_qty_mismatches(qty_mismatches)}"
                )
            if not entry_ok:
                failures.append(f"entry p90 {entry_p90*100:.4f}%")
            if not exit_ok:
                failures.append(f"exit p90 {exit_p90*100:.4f}%")
            if not pnl_ok:
                failures.append(f"pnl p90 {pnl_p90*100:.4f}%")
            if not cov_excellent:
                failures.append(f"coverage {coverage*100:.1f}%")
            if not distinct_entry_identity_ok:
                failures.append(
                    "distinct-entry multiplicity Δ "
                    f"{distinct_entry_mismatches}")
            notes = "; ".join(failures) if failures else "non-excellent"
    remarks = [MISSING_UNIT_REMARKS[name] for name in units_absent]
    notes = "; ".join(filter(None, [notes, *remarks]))

    return with_history(VerificationResult(
        strategy_dir=strategy_dir,
        rel=rel,
        label=label,
        profile=profile,
        notes=notes,
        tv_path=tv_path,
        eng_path=eng_path,
        tv_count=len(tv_cmp) + len(mark_pairs),
        eng_count=len(eng_cmp) + len(mark_pairs),
        tv_raw_count=len(tv) + len(mark_pairs),
        eng_raw_count=len(eng) + len(mark_pairs),
        matched_count=len(matched) + len(mark_pairs),
        gating_matched_count=count_matched_n,
        tv_gate_count=tv_gate_n,
        eng_gate_count=eng_gate_n,
        count_delta=count_delta,
        count_abs_delta=count_abs_delta,
        net_count_abs_delta=net_count_abs_delta,
        gross_unmatched_count=count_abs_delta,
        entry_p90=entry_p90,
        exit_p90=exit_p90,
        pnl_p90=pnl_p90,
        coverage=coverage,
        unmatched_total=unmatched_total,
        coverage_tv_count=cov_denom_n,
        trim_bars=trim_bars,
        warmup_bars=warmup_bars,
        bounds=bounds,
        common_window_start=window_start,
        count_ok=count_ok,
        qty_ok=qty_ok,
        entry_ok=entry_ok,
        exit_ok=exit_ok,
        pnl_ok=pnl_ok,
        coverage_ok=cov_excellent,
        distinct_entry_identity_ok=distinct_entry_identity_ok,
        distinct_entry_mismatches=distinct_entry_mismatches,
        unmatched_in_window=unmatched_in_window,
        open_mark_pairs=len(mark_pairs),
        open_mark_pnl_cent_exact=open_mark_pnl_cent_exact,
        open_mark_pnl_max_abs_usd=open_mark_pnl_max_abs_usd,
        entry_p100=entry_p100,
        exit_p100=exit_p100,
        pnl_p100=pnl_p100,
        qty_p100=qty_p100,
        pnlpct_p100=pnlpct_p100,
        mfe_p90=mfe_p90,
        mae_p90=mae_p90,
        matched=matched,
        open_mark_matched=mark_pairs,
        entry_deltas=entry_deltas,
        exit_deltas=exit_deltas,
        pnl_deltas=pnl_deltas,
        qty_deltas=qty_deltas,
        qty_mismatches=qty_mismatches,
        pnlpct_deltas=pnlpct_deltas,
        grading_policy=grading_policy,
        units_absent=units_absent,
        cut_rows=cut_rows,
        remarks=remarks,
        every_trade=every_trade,
        range_hints=range_hints,
    ))


def _print_verification(result: VerificationResult, *, show_diffs: int = 0) -> None:
    if result.label in {"NOT COMPARED", "FAIL"}:
        print(f"{result.rel} {result.label}: {result.notes}")
        return
    if result.label == "missing":
        print(
            f"{result.rel}\n"
            f"  MISSING (tv: {result.tv_exists}, engine: {result.eng_exists})"
        )
        return
    if result.cut_rows:
        print(f"{result.rel}: cut by the list's own end, {len(result.cut_rows)}")
    for side, t in result.cut_rows:
        entry, exit_ = (datetime.fromtimestamp(s, tz=timezone.utc) for s in (t.entry_time, t.exit_time))
        print(f"  {side} #{t.trade_num} entry {entry:%Y-%m-%d %H:%M} exit {exit_:%Y-%m-%d %H:%M} UTC")
    check = lambda b: "OK" if b else "X"
    count_line = (
        f"  Count delta:           {result.count_delta * 100:8.4f}%  "
        f"({check(result.count_ok)}; abs={result.count_abs_delta}; "
        f"net={result.net_count_abs_delta})\n"
    )
    if result.no_aligned_trades:
        print(
            f"{result.rel}: TV={result.tv_raw_count} engine={result.eng_raw_count} "
            f"matched=0  (no aligned trades)\n{count_line}  -> {result.label}"
        )
        return

    match_pct = 100.0 * result.matched_count / max(result.tv_raw_count, 1)
    interior_line = ""
    if result.bounds is not None:
        interior_line = (
            f"  Interior-only: tv={result.tv_gate_count} eng={result.eng_gate_count} "
            f"matched={result.gating_matched_count} "
            f"(trim_bars={result.trim_bars}, warmup_bars={result.warmup_bars})\n"
        )
    qty_line = ""
    if result.qty_mismatches:
        qty_suffix = f"; {_format_qty_mismatches(result.qty_mismatches)}"
        qty_line = (
            f"  Qty mismatches:        {len(result.qty_mismatches):8d}   "
            f"({check(result.qty_ok)}{qty_suffix})\n"
        )
    remark_lines = "".join(f"  {remark}\n" for remark in result.remarks)
    hint_lines = "".join(f"  {hint}\n" for hint in result.range_hints)
    said = result.every_trade.said()
    if result.every_trade_ok and not result.distinct_entry_identity_ok:
        said += (f". But {result.distinct_entry_mismatches} of the entries that TradingView made by separate orders "
                 "at one bar and price can't be told apart in ours")
    print(
        f"{result.rel}\n"
        f"{hint_lines}"
        f"  {result.label}: {said}\n"
        f"  Profile:       {result.profile}\n"
        f"  TV trades:     {result.tv_count}  (raw {result.tv_raw_count})\n"
        f"  Engine trades: {result.eng_count}  (raw {result.eng_raw_count})\n"
        f"  Matched:       {result.matched_count} ({match_pct:.1f}% of TV)\n"
        f"{interior_line}"
        f"{count_line}"
        f"  Entry-price p90 delta: {result.entry_p90  * 100:8.4f}%  ({check(result.entry_ok)})\n"
        f"  Exit-price  p90 delta: {result.exit_p90   * 100:8.4f}%  ({check(result.exit_ok)})\n"
        f"  PnL         p90 delta: {result.pnl_p90    * 100:8.4f}%  ({check(result.pnl_ok)})\n"
        f"  Coverage:              {result.coverage * 100:8.1f}%  ({check(result.coverage_ok)}; unmatched={result.unmatched_total} of {result.coverage_tv_count} TV)\n"
        f"{qty_line}"
        f"{remark_lines}"
        f"  -- report-only (not gated; MAE/MFE are intrabar-path-limited) --\n"
        f"  Entry/Exit  p99 delta:  {percentile(result.entry_deltas,0.99)*100:.4f}% / {percentile(result.exit_deltas,0.99)*100:.4f}%\n"
        f"  Entry/Exit/PnL p100:   {result.entry_p100*100:.4f}% / {result.exit_p100*100:.4f}% / {result.pnl_p100*100:.4f}%\n"
        f"  Qty   p90/p100 delta:  {percentile(result.qty_deltas,0.90)*100:.4f}% / {result.qty_p100*100:.4f}%\n"
        f"  PnL%  p90/p100 (pts):  {percentile(result.pnlpct_deltas,0.90):.4f} / {result.pnlpct_p100:.4f}\n"
        f"  MFE/MAE p90 delta:     {result.mfe_p90*100:.4f}% / {result.mae_p90*100:.4f}%\n"
        f"  Unmatched-in-window:   {result.unmatched_in_window}\n"
        f"  Range-end mark pairs:  {result.open_mark_pairs}  (TV 'Open' row <-> engine range-end row of one lot; "
        f"matched, entry gated, exit/pnl not; P&L at cents: {result.open_mark_pnl_cent_exact}/{result.open_mark_pairs} exact, "
        f"max miss ${result.open_mark_pnl_max_abs_usd:.2f})\n"
        f"  -> {result.label}"
    )
    if show_diffs > 0 and result.every_trade.differences:
        shown = result.every_trade.differences[:show_diffs]
        print(f"\n  the first {len(shown)} of {len(result.every_trade.differences)} differences:")
        for difference in shown:
            print(f"    {difference.said}")


def verify_one(strategy_dir: Path, *, verbose: bool = True, show_diffs: int = 0) -> str:
    """Compatibility wrapper returning the tier and optionally printing it."""
    result = analyze_strategy(strategy_dir)
    if verbose:
        _print_verification(result, show_diffs=show_diffs)
    elif result.label in {"NOT COMPARED", "FAIL"}:
        print(f"{result.rel} {result.label}: {result.notes}")
    return result.label


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    ap.add_argument("strategy_dir", nargs="?", help="Single strategy folder, e.g. corpus/basic/greedy")
    ap.add_argument("--corpus-root", type=Path, default=None,
                    help="Mounted corpus root (default: checkout corpus/).")
    ap.add_argument("--derived-workspace", type=Path, default=None,
                    help="Derived-feed workspace (accepted for bundle-wide CLI parity).")
    ap.add_argument("--harness-dir", type=Path, default=None,
                    help="Installed harness directory (accepted for bundle-wide CLI parity).")
    ap.add_argument("--all", action="store_true",
                    help="Verify all reference-tier strategies (basic/, community/, validation/). "
                         "parity-anomalies/ is excluded unless --include-anomalies is given.")
    ap.add_argument("--category", choices=["basic", "community", "validation", "parity-anomalies"],
                    help="Verify all strategies in one category")
    ap.add_argument("--include-anomalies", action="store_true",
                    help="With --all, also include parity-anomalies/ probes. These deliberately "
                         "surface TV-side non-determinism and are documented in "
                         "pineforge-utils/parity-anomalies/. Folding them in degrades the headline "
                         "tier counts, so off by default.")
    ap.add_argument("--show-diffs", type=int, default=0,
                    help="With single-strategy mode, show this many of the trades that differ")
    ap.add_argument("--quiet", action="store_true", help="Print only summary")
    args = ap.parse_args()

    paths = resolve_paths(corpus_root=args.corpus_root,
                          derived_workspace=args.derived_workspace,
                          harness_dir=args.harness_dir)
    corpus_root = paths.corpus_root

    if args.strategy_dir:
        label = verify_one(Path(args.strategy_dir).resolve(),
                           show_diffs=args.show_diffs)
        # `anomaly` and `engine_only` are documented success outcomes
        # (probe is meeting its declared expected_tier).
        return 0 if label in {"excellent", "strong", "anomaly", "engine_only"} else 1

    if args.all or args.category:
        if args.category:
            cats = [args.category]
        else:
            cats = ["basic", "community", "validation"]
            if args.include_anomalies:
                cats.append("parity-anomalies")
        if not corpus_root.is_dir():
            print(
                f"error: corpus root is missing or not a directory: {corpus_root}",
                file=sys.stderr,
            )
            return 1
        n_total = 0
        counts = {k: 0 for k in ("excellent", "strong", "moderate", "weak",
                                  "minimal", "anomaly", "engine_only", "missing")}
        n_fail: list[str] = []
        for cat in cats:
            cat_root = corpus_root / cat
            if not cat_root.is_dir():
                continue
            for strat in sorted(cat_root.iterdir()):
                if not strat.is_dir():
                    continue
                # Skip the symbol-specified/ container — its children
                # require non-default OHLCV + per-symbol syminfo (pending
                # pineforge-data). Excluded from corpus headline; engine
                # correctness for those surfaces is validated via ctest.
                if (strat / "strategy.pine").is_file() is False and \
                   strat.name == "symbol-specified":
                    continue
                label = verify_one(strat, verbose=not args.quiet)
                if not args.quiet:
                    print()
                n_total += 1
                counts[label] = counts.get(label, 0) + 1
                # `anomaly` and `engine_only` are documented success outcomes
                # (declared via inputs.json::expected_tier) — not failures.
                if label not in {"excellent", "strong", "anomaly", "engine_only"}:
                    n_fail.append(f"{cat}/{strat.name}")
        if n_total == 0:
            print(
                f"error: refused corpus root {corpus_root}: "
                "zero strategies discovered",
                file=sys.stderr,
            )
            return 1
        print()
        print(
            "Verified "
            f"{n_total} strategies — "
            f"excellent={counts['excellent']}, strong={counts['strong']}, "
            f"moderate={counts['moderate']}, weak={counts['weak']}, "
            f"minimal={counts['minimal']}, anomaly={counts['anomaly']}, "
            f"engine_only={counts['engine_only']}, missing={counts['missing']}"
        )
        print(EXCELLENT_MEANS)
        # Emit a one-liner about parity-anomalies/ when --all skipped them, so
        # the user knows there's more to inspect on demand.
        anomaly_dir = corpus_root / "parity-anomalies"
        if args.all and not args.include_anomalies and anomaly_dir.is_dir():
            n_anomaly = sum(1 for d in anomaly_dir.iterdir() if d.is_dir())
            if n_anomaly:
                print(
                    f"(skipped {n_anomaly} probe(s) in parity-anomalies/ — these surface "
                    "TV-side non-determinism, see corpus/parity-anomalies/README.md; "
                    "rerun with --include-anomalies to fold them in)"
                )
        if n_fail:
            print()
            print("Below strong tier:")
            for s in n_fail:
                print(f"  {s}")
        return 0 if not n_fail else 1

    ap.print_help()
    return 2


if __name__ == "__main__":
    try:
        sys.exit(main())
    except UnitsError as stop:
        # The whole check stops: a grade in other units would say something else.
        sys.exit(f"error: {stop}")
