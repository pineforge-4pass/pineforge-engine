#!/usr/bin/env python3
"""Make up a week of prices for the tutorial: 672 bars of 15 minutes that no market ever had.

    python3 tutorial/data/make_prices.py                       writes made_up_15m_7d.csv beside this file
    python3 tutorial/data/make_prices.py --seed 7 -o my.csv    another week

The same seed gives the same file on every computer, so the numbers on the pages are the same for
everybody. The prices rise and fall in stretches, calm ones and lively ones. They say nothing about how
a strategy would do on a real market: for that take prices of your own.
"""
from __future__ import annotations

import argparse
import random
from pathlib import Path

FIRST_BAR = 1777486500000  # 29 April 2026, 18:15 UTC, in milliseconds
QUARTER_HOUR = 900_000
STEPS = 15  # price changes inside one bar


def make(seed: int, bars: int) -> str:
    # random() alone and whole numbers: these are the same in every version of Python.
    chance = random.Random(seed).random
    pick = lambda low, high: low + int(chance() * (high - low + 1))
    price, lean, liveliness, left = 100_000, 0, 60, 0  # in hundredths
    lines = ["timestamp,open,high,low,close,volume"]
    for n in range(bars):
        if left == 0:  # a new stretch: its length in bars, where it leans to and how lively it is
            left, lean, liveliness = pick(12, 72), pick(-2, 2), pick(30, 90)
        left -= 1
        path = [price]
        for _ in range(STEPS):
            price = max(1_000, price + lean + pick(-liveliness, liveliness))
            path.append(price)
        volume = sum(abs(b - a) for a, b in zip(path, path[1:])) * pick(80, 120)
        o, h, l, c = path[0], max(path), min(path), path[-1]
        lines.append(f"{FIRST_BAR + n * QUARTER_HOUR},{o / 100:.2f},{h / 100:.2f},{l / 100:.2f},{c / 100:.2f},{volume / 1000:.3f}")
    return "\n".join(lines) + "\n"


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--bars", type=int, default=672, help="672 bars of 15 minutes are seven days")
    ap.add_argument("-o", "--output", type=Path, default=Path(__file__).resolve().parent / "made_up_15m_7d.csv")
    args = ap.parse_args()
    with args.output.open("w", newline="\n") as f:
        f.write(make(args.seed, args.bars))
    print(f"wrote {args.bars} made-up bars: {args.output}")


if __name__ == "__main__":
    main()
