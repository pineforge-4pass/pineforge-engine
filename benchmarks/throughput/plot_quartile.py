#!/usr/bin/env python3
import argparse
import json
import sys
from pathlib import Path
import numpy as np
import matplotlib.pyplot as plt

def fail(words: str) -> None:
    """No measured numbers, no chart."""
    print(f"Error: {words}", file=sys.stderr)
    sys.exit(1)

def load_dynamic_data(json_path: Path) -> dict[str, float]:
    """Load throughput results from Google Benchmark JSON output."""
    try:
        with open(json_path, "r") as f:
            bench_json = json.load(f)

        results = {}
        for b in bench_json.get("benchmarks", []):
            name = b.get("name", "")
            # Filter specifically for throughput / no_magnifier tests
            if "throughput/no_magnifier" in name:
                # Extract strategy slug from name (e.g., '01-sma-cross/throughput/no_magnifier/...')
                slug = name.split("/")[0]
                # Extract items_per_second and convert to Millions of items per second (M/s)
                items_sec = b.get("items_per_second")
                if items_sec is not None:
                    results[slug] = float(items_sec) / 1e6
    except (OSError, ValueError, TypeError, AttributeError) as e:
        fail(f"the results in '{json_path}' can't be read: {e}")
    if not results:
        fail(f"no throughput/no_magnifier results in '{json_path}'")
    return results

def load_subproc_data(json_path: Path) -> dict[str, float]:
    """Load throughput results from the docker --bench driver
    (time_throughput_docker.py): {slug: {m_per_s, ...}} → {slug: M/s}.

    This is the SECONDARY, no-toolchain path. The from-source GBench JSON
    (load_dynamic_data) stays authoritative for the published chart.
    """
    try:
        with open(json_path, "r") as f:
            raw = json.load(f)
        results = {}
        for slug, rec in raw.items():
            m = rec.get("m_per_s") if isinstance(rec, dict) else rec
            if m is not None:
                results[slug] = float(m)
    except (OSError, ValueError, TypeError, AttributeError) as e:
        fail(f"the results in '{json_path}' can't be read: {e}")
    if not results:
        fail(f"no m_per_s entries in '{json_path}'")
    return results


def main():
    ap = argparse.ArgumentParser(description="PineForge throughput quartile plot")
    ap.add_argument("--results", type=Path, default=None,
                    help="results JSON (default: benchmark_results.json next to this script)")
    ap.add_argument("--format", choices=["gbench", "subproc"], default="gbench",
                    help="gbench=from-source GBench JSON (default/authoritative); "
                         "subproc=docker --bench driver output (time_throughput_docker.py)")
    args = ap.parse_args()

    json_path = args.results or (Path(__file__).parent / "benchmark_results.json")
    if args.format == "subproc":
        results = load_subproc_data(json_path)
    else:
        results = load_dynamic_data(json_path)

    data = list(results.values())
    data.sort()

    # Calculate exact quartiles
    min_v = data[0]
    q1 = np.percentile(data, 25)
    med = np.percentile(data, 50)
    q3 = np.percentile(data, 75)
    max_v = data[-1]

    print("\n--- THROUGHPUT ANALYSIS ---")
    print(f"Total Strategies (N): {len(data)}")
    print(f"Minimum: {min_v:.3f} M/s")
    print(f"Q1 (25th Percentile): {q1:.3f} M/s")
    print(f"Median (50th Percentile): {med:.3f} M/s")
    print(f"Q3 (75th Percentile): {q3:.3f} M/s")
    print(f"Maximum: {max_v:.3f} M/s")

    # Render boxplot using Matplotlib
    plt.figure(figsize=(10, 6))

    # Set dark theme styling
    plt.style.use('seaborn-v0_8-whitegrid' if 'seaborn-v0_8-whitegrid' in plt.style.available else 'default')

    bp = plt.boxplot(data, vert=False, patch_artist=True, widths=0.4,
                     boxprops=dict(facecolor="#58a6ff", color="#1f6feb", linewidth=2),
                     whiskerprops=dict(color="#1f6feb", linewidth=2),
                     capprops=dict(color="#1f6feb", linewidth=2),
                     medianprops=dict(color="#d12420", linewidth=3),
                     flierprops=dict(marker='o', markerfacecolor='#f78166', markersize=8, markeredgecolor='none'))

    # Individual scatter points (jittered slightly for visibility)
    y_jitter = np.random.normal(1, 0.04, size=len(data))
    plt.scatter(data, y_jitter, color="#f78166", alpha=0.4, label="Individual Strategy", zorder=3, edgecolors='none', s=40)

    # Label key metrics on the chart
    plt.text(min_v, 1.25, f"Min\n{min_v:.2f}", ha='center', fontweight='bold', color="#1f6feb")
    plt.text(q1, 0.73, f"Q1\n{q1:.2f}", ha='center', fontweight='bold', color="#1f6feb")
    plt.text(med, 1.25, f"Median\n{med:.2f}", ha='center', fontweight='bold', color="#d12420")
    plt.text(q3, 0.73, f"Q3\n{q3:.2f}", ha='center', fontweight='bold', color="#1f6feb")
    plt.text(max_v, 1.25, f"Max\n{max_v:.2f}", ha='center', fontweight='bold', color="#1f6feb")

    plt.title(f"PineForge Strategy Backtest Throughput Distribution (N={len(data)})", fontsize=14, fontweight='bold', pad=20)
    plt.xlabel("Backtest Throughput (Millions of Bars per Second - M/s)", fontsize=12, labelpad=10)
    plt.yticks([], []) # Hide standard y-axis numbers
    plt.ylim(0.5, 1.6)
    plt.legend(loc="lower right", frameon=True, facecolor="white", edgecolor="#e1e4e8")
    plt.tight_layout()

    output_path = Path(__file__).parent / "throughput_quartiles.png"
    plt.savefig(output_path, dpi=150)
    print(f"\nMatplotlib chart successfully saved to: {output_path.resolve()}")

if __name__ == "__main__":
    main()
