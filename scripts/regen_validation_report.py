#!/usr/bin/env python3
"""Regenerate `corpus/validation_report.md` from the current corpus state.

Standalone Python (stdlib only) that imports `verify_corpus.py`'s tier-
classification machinery and emits the canonical Markdown report for the
single-tree `corpus/validation/` layout introduced post-publication.

Probe links resolve to the public GitHub blob URL by default
(``CORPUS_REPO_BLOB``). Override via ``--blob-url`` for forks / mirrors,
or pass ``--blob-url ""`` to fall back to local relative paths.

Sections:
  1. Headline       — total + tier counts, generation date, commit SHAs.
  2. Anomalies      — every probe NOT excellent, with one-line reason.
  3. Per-category   — summary table (category | total | excellent | ...).
  4. Per-strategy   — full table sorted by category, then slug.

Usage:
  scripts/regen_validation_report.py
  scripts/regen_validation_report.py --output /tmp/foo.md

Categories are derived from the leading hyphen-token of each probe slug
(e.g. `ta-bb-rsi-...` -> `ta`). Mirrors how strategies are grouped on disk
under `corpus/validation/`.
"""
from __future__ import annotations

import argparse
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path

# Reuse verify_corpus.py's tier classifier so the report stays in lock-step
# with whatever the canonical aggregate verifier is currently emitting.
SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))
import verify_corpus as vc  # noqa: E402

CORPUS_ROOT = SCRIPT_DIR.parent / "corpus"
VALIDATION_ROOT = CORPUS_ROOT / "validation"

TIER_ORDER = ["excellent", "strong", "moderate", "weak", "minimal",
              "anomaly", "engine_only", "missing"]


def _git_sha(path: Path) -> str:
    try:
        out = subprocess.check_output(
            ["git", "-C", str(path), "rev-parse", "--short", "HEAD"],
            stderr=subprocess.DEVNULL,
        )
        return out.decode().strip()
    except Exception:
        return "unknown"


def _category_of(slug: str) -> str:
    """Leading hyphen-token of the slug.

    `ta-bb-rsi-mean-reversion-01` -> `ta`
    `udt-method-default-param-kwargs-01` -> `udt`
    """
    return slug.split("-", 1)[0] if "-" in slug else slug


def _verify_probe(strategy_dir: Path) -> dict:
    """Adapt the canonical structured analysis to one report row."""
    return vc.analyze_strategy(strategy_dir).report_row()


def _fmt_pct(x: float) -> str:
    return f"{x*100:.4f}%"


def _fmt_metric(row: dict, metric: str, statistic: str) -> str:
    key = f"{metric}_{statistic}"
    if key not in row:
        return "not reported"
    observations = row.get("metric_observations", {}).get(metric)
    missing = row.get("metric_missing", {}).get(metric)
    if row[key] is None or observations == 0 or missing is True:
        return "no eligible observations"
    return _fmt_pct(row[key])


def _fmt_observations(row: dict, metric: str) -> str:
    count = row.get("metric_observations", {}).get(metric)
    return "not reported" if count is None else str(count)


def _fmt_policy(row: dict) -> str:
    """Display the applied snapshot; never reconstruct it from a profile."""
    policy = row.get("grading_policy")
    if not policy:
        return "not recorded"
    fields = [
        f"{key}={policy.get(key, 'not recorded')}"
        for key in ("excellent", "profile", "aggregation", "scope", "count_rule", "comparison")
    ]
    percentile = policy.get("percentile")
    if (
        isinstance(percentile, (int, float))
        and not isinstance(percentile, bool)
        and 0 <= percentile <= 1
    ):
        fields.append(f"percentile={percentile * 100:g}%")
    else:
        fields.append("percentile=not recorded")
    limits = {
        metric: f"={_fmt_pct(value) if value is not None else 'not recorded'}"
        for metric, value in (policy.get("thresholds") or {}).items()
    }
    # Where the market's steps are known they have judged, and not these shares.
    prices, pnl = policy.get("price_limits") or {}, policy.get("pnl_ticks")
    limits.update({m: f"<={prices[m]:g}" for m in ("entry", "exit") if m in prices})
    if pnl:
        limits["pnl"] = f"<={pnl['limit']:g} price steps"
    fields.append("thresholds: " + (
        ", ".join(metric + limit for metric, limit in limits.items()) or "not recorded"))
    return "; ".join(fields)


CORPUS_REPO_BLOB = (
    "https://github.com/pineforge-4pass/pineforge-corpus/tree/main"
)


def _probe_link(slug: str, blob_url: str) -> str:
    """Render probe slug as Markdown link. Uses GitHub blob URL when set;
    falls back to local relative path when ``blob_url`` is empty."""
    if blob_url:
        return f"[`{slug}`]({blob_url}/validation/{slug}/)"
    return f"[`{slug}`](./validation/{slug}/)"


def _emit(rows: list[dict], engine_sha: str, corpus_sha: str,
          blob_url: str = CORPUS_REPO_BLOB) -> str:
    counts = {k: 0 for k in TIER_ORDER}
    for r in rows:
        counts[r["tier"]] = counts.get(r["tier"], 0) + 1
    total = len(rows)
    excellent_pct = (counts["excellent"] / total * 100.0) if total else 0.0

    cats: dict[str, list[dict]] = {}
    for r in rows:
        cats.setdefault(_category_of(r["slug"]), []).append(r)

    lines: list[str] = []
    lines.append("# PineForge Corpus Validation Report")
    lines.append("")
    today = datetime.now(timezone.utc).strftime("%Y-%m-%d")
    lines.append(f"**Generated:** {today} (UTC) — engine `{engine_sha}`, corpus `{corpus_sha}`")
    lines.append("")
    lines.append("All probes live under `corpus/validation/`; categories below are derived")
    lines.append("from each slug's leading hyphen-token (e.g. `ta-...`, `composite-...`).")
    lines.append("")

    # 1. Headline.
    lines.append("## Headline")
    lines.append("")
    lines.append(f"- **Total probes verified:** {total}")
    lines.append(f"- **Excellent:** {counts['excellent']} ({excellent_pct:.1f}%)")
    lines.append(f"- **Strong:** {counts['strong']}")
    lines.append(f"- **Moderate:** {counts['moderate']}")
    lines.append(f"- **Weak:** {counts['weak']}")
    lines.append(f"- **Minimal:** {counts['minimal']}")
    lines.append(f"- **Anomaly (TV-side, expected):** {counts['anomaly']}")
    lines.append(f"- **Engine-only by design:** {counts['engine_only']}")
    lines.append(f"- **Missing:** {counts['missing']}")
    lines.append("")

    # 2. Anomalies & non-excellent.
    non_excellent = [r for r in rows if r["tier"] != "excellent"]
    lines.append("## Anomalies & Non-Excellent")
    lines.append("")
    if not non_excellent:
        lines.append("_All probes verified at the `excellent` tier — no anomalies surfaced._")
    else:
        lines.append("Each row points at a probe under `corpus/validation/`; rationale is")
        lines.append("captured in the probe's `inputs.json` notes field where present.")
        lines.append("")
        lines.append("| Tier | Probe | TV | Eng | Count Δ | PnL p90 | Reason |")
        lines.append("|---|---|---:|---:|---:|---:|---|")
        for r in sorted(non_excellent, key=lambda x: (x["tier"], x["slug"])):
            link = _probe_link(r['slug'], blob_url)
            lines.append(
                f"| **{r['tier']}** | {link} | {r['tv']} | {r['eng']} | "
                f"{_fmt_pct(r['count_delta'])} | {_fmt_metric(r, 'pnl', 'p90')} | "
                f"{r['notes']} |"
            )
    lines.append("")

    # 3. Per-category summary.
    lines.append("## Per-Category Summary")
    lines.append("")
    lines.append("| Category | Total | Excellent | Strong | Moderate | Weak | Minimal | Anomaly | Engine-only |")
    lines.append("|---|---:|---:|---:|---:|---:|---:|---:|---:|")
    for cat in sorted(cats.keys()):
        cat_rows = cats[cat]
        cnt = {k: 0 for k in TIER_ORDER}
        for r in cat_rows:
            cnt[r["tier"]] = cnt.get(r["tier"], 0) + 1
        lines.append(
            f"| `{cat}` | {len(cat_rows)} | {cnt['excellent']} | {cnt['strong']} | "
            f"{cnt['moderate']} | {cnt['weak']} | {cnt['minimal']} | "
            f"{cnt['anomaly']} | {cnt['engine_only']} |"
        )
    lines.append("")

    # 4. Per-strategy table.
    lines.append("## Per-Strategy Detail")
    lines.append("")
    lines.append("Sorted by category, then slug. `count Δ` is `|tv-eng|/max(tv,eng)`;")
    lines.append("`entry/exit/pnl p90` are 90th-percentile relative deltas across eligible,")
    lines.append("effective metric observations; `p100` is each metric's effective worst delta.")
    lines.append("Observation counts are per metric and can differ from matched trades and")
    lines.append("from each other after eligibility filtering or FIFO schedule replacement.")
    lines.append("PnL excludes scratch trades with `|tv_pnl| < $0.01`.")
    lines.append("`no eligible observations` means a null metric or a recorded empty population;")
    lines.append("`not reported` means a field is absent from a legacy row.")
    lines.append("Applied grading policy is the recorded per-probe configuration; an absent")
    lines.append("policy is `not recorded`. Profile reflects the resolved configuration.")
    lines.append("`excellent=every_trade`: the best grade needs every trade to be the same in both")
    lines.append("lists; no percentile and no limit decides it. The limits mark the percentiles.")
    lines.append("A limit with `<=` is in steps of the market: half a price step for the entry and")
    lines.append("the exit, and for the PnL what half a step is worth for the size of the trade. One")
    lines.append("in percent judges them where the step isn't known. Both profiles have the same.")
    lines.append("The p100 columns are report-only and do not change the recorded tier.")
    lines.append("")
    lines.append("| Slug | Category | Tier | Applied grading policy | Profile | TV | Engine | Matched | Count Δ | Entry p90 | Exit p90 | PnL p90 | Entry p100 | Exit p100 | PnL p100 | Entry observations | Exit observations | PnL observations |")
    lines.append("|---|---|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|")
    for r in sorted(rows, key=lambda x: (_category_of(x["slug"]), x["slug"])):
        link = _probe_link(r['slug'], blob_url)
        lines.append(
            f"| {link} | `{_category_of(r['slug'])}` | {r['tier']} | "
            f"{_fmt_policy(r)} | "
            f"`{r.get('profile','strict')}` | "
            f"{r['tv']} | {r['eng']} | {r['matched']} | "
            f"{_fmt_pct(r['count_delta'])} | {_fmt_metric(r, 'entry', 'p90')} | "
            f"{_fmt_metric(r, 'exit', 'p90')} | {_fmt_metric(r, 'pnl', 'p90')} | "
            f"{_fmt_metric(r, 'entry', 'p100')} | {_fmt_metric(r, 'exit', 'p100')} | "
            f"{_fmt_metric(r, 'pnl', 'p100')} | "
            f"{_fmt_observations(r, 'entry')} | {_fmt_observations(r, 'exit')} | "
            f"{_fmt_observations(r, 'pnl')} |"
        )
    lines.append("")

    return "\n".join(lines) + "\n"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--output", type=Path,
                    default=CORPUS_ROOT / "validation_report.md",
                    help="Output path (default: corpus/validation_report.md)")
    ap.add_argument("--blob-url", type=str, default=CORPUS_REPO_BLOB,
                    help=(f"Base URL for probe links (default: {CORPUS_REPO_BLOB!r}). "
                          "Pass empty string to fall back to local relative paths."))
    args = ap.parse_args()

    if not VALIDATION_ROOT.is_dir():
        print(f"ERROR: {VALIDATION_ROOT} not found", file=sys.stderr)
        return 1

    engine_sha = _git_sha(SCRIPT_DIR.parent)
    corpus_sha = _git_sha(CORPUS_ROOT)

    # Skip the symbol-specified/ container — its children require non-default
    # OHLCV + per-symbol syminfo (pending pineforge-data integration).
    # Excluded from corpus headline; engine correctness for those surfaces
    # is validated via ctest, not corpus parity.
    probes = sorted(p for p in VALIDATION_ROOT.iterdir()
                    if p.is_dir() and p.name != "symbol-specified")
    rows: list[dict] = []
    for p in probes:
        rows.append(_verify_probe(p))

    md = _emit(rows, engine_sha, corpus_sha, blob_url=args.blob_url)
    args.output.write_text(md, encoding="utf-8")
    counts = {k: 0 for k in TIER_ORDER}
    for r in rows:
        counts[r["tier"]] = counts.get(r["tier"], 0) + 1
    print(
        f"Wrote {args.output} — {len(rows)} probes — "
        + ", ".join(f"{k}={v}" for k, v in counts.items() if v)
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
