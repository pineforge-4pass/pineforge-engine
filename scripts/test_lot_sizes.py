#!/usr/bin/env python3
"""The lists of lot sizes keep their form: a head that says what was read and when, every name once and in order, every
size above zero."""

import datetime
import json
import math
import re
import sys
import unittest
from pathlib import Path

LISTS = Path(__file__).resolve().parent.parent / "share" / "pineforge" / "lot-sizes"
HEAD = ["schema", "name", "checked", "source", "lot_sizes", "not_on_tradingview"]
TICKER = re.compile(r"[A-Z0-9]+:[^\s:]+")


def pairs(items):
    """An object as its pairs: json would keep the last of two equal names and say nothing."""
    names = [name for name, _ in items]
    twice = {name for name in names if names.count(name) > 1} if len(set(names)) < len(names) else set()
    if twice:
        raise ValueError(f"more than once: {sorted(twice)}")
    return dict(items)


def check(text):
    """The list in `text`, or a ValueError that says what is wrong with it."""
    listed = json.loads(text, object_pairs_hook=pairs)
    if list(listed) != HEAD:
        raise ValueError(f"the head has {list(listed)}, not {HEAD}")
    if listed["schema"] != "pineforge-lot-sizes/v1":
        raise ValueError(f"unknown schema {listed['schema']}")
    for word in ("name", "source"):
        if not isinstance(listed[word], str) or not listed[word].strip():
            raise ValueError(f"{word} is empty")
    if datetime.date.fromisoformat(listed["checked"]).isoformat() != listed["checked"]:
        raise ValueError(f"checked is not a day: {listed['checked']}")
    sizes, missing = listed["lot_sizes"], listed["not_on_tradingview"]
    for names in (list(sizes), missing):
        wrong = [name for name in names if not TICKER.fullmatch(name)]
        if wrong:
            raise ValueError(f"no TradingView names: {wrong[:5]}")
        if names != sorted(set(names)):
            raise ValueError("the names are not in order, or one stands there twice")
    if not sizes:
        raise ValueError("no lot size at all")
    wrong = [name for name, size in sizes.items()
             if isinstance(size, bool) or not isinstance(size, (int, float)) or not math.isfinite(size) or size <= 0]
    if wrong:
        raise ValueError(f"no size above zero: {wrong[:5]}")
    if set(sizes) & set(missing):
        raise ValueError(f"with a lot size and not on TradingView: {sorted(set(sizes) & set(missing))[:5]}")
    return listed


class LotSizes(unittest.TestCase):
    def test_every_list(self):
        files = sorted(LISTS.glob("*.json"))
        self.assertTrue(files, f"no list in {LISTS}")
        for path in files:
            with self.subTest(path.name):
                check(path.read_text(encoding="utf-8"))

    def test_what_is_refused(self):
        good = {"schema": "pineforge-lot-sizes/v1", "name": "n", "checked": "2026-10-03", "source": "s",
                "lot_sizes": {"BINANCE:AUSDT": 1, "BINANCE:BUSDT.P": 0.001}, "not_on_tradingview": ["BINANCE:CUSDC"]}
        text = json.dumps(good)
        self.assertEqual(check(text), good)
        for old, new, says in (
            ('"BINANCE:BUSDT.P"', '"BINANCE:AUSDT"', "more than once"),
            ('"BINANCE:AUSDT": 1, "BINANCE:BUSDT.P": 0.001', '"BINANCE:BUSDT.P": 0.001, "BINANCE:AUSDT": 1',
             "not in order"),
            ("0.001", "0", "no size above zero"),
            ("0.001", "-1", "no size above zero"),
            ("0.001", '"0.001"', "no size above zero"),
            ("0.001", "NaN", "no size above zero"),
            ("0.001", "true", "no size above zero"),
            ("2026-10-03", "3 October", "Invalid isoformat"),
            ('"name": "n"', '"name": " "', "name is empty"),
            ("BINANCE:CUSDC", "BINANCE:AUSDT", "not on TradingView"),
            ("BINANCE:CUSDC", "CUSDC", "no TradingView names"),
            ("lot-sizes/v1", "lot-sizes/v2", "unknown schema"),
            ('"source": "s", ', "", "the head has"),
        ):
            with self.subTest(says=says, new=new):
                self.assertIn(old, text)
                with self.assertRaisesRegex(ValueError, says):
                    check(text.replace(old, new, 1))


if __name__ == "__main__":
    sys.exit(unittest.main())
