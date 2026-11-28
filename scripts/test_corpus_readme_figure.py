#!/usr/bin/env python3
"""Verify that README.md and docs/ci.md match the pinned corpus parity figure."""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
EXPECTED_VERIFY_RE = re.compile(
    r'^EXPECTED_VERIFY="\$\{EXPECTED_VERIFY:-'
    r'(Verified (\d+) strategies '
    "\u2014"
    r' excellent=(\d+), strong=(\d+), moderate=(\d+), weak=(\d+), '
    r'minimal=(\d+), anomaly=(\d+), engine_only=(\d+), missing=(\d+))'
    r'\}"$',
    re.MULTILINE,
)


@dataclass(frozen=True)
class PinnedHeadline:
    text: str
    total: int
    excellent: int
    strong: int
    moderate: int
    weak: int
    minimal: int
    anomaly: int
    engine_only: int
    missing: int


def read_pinned_headline(parity_script: Path) -> PinnedHeadline:
    text = parity_script.read_text(encoding="utf-8")
    matches = list(EXPECTED_VERIFY_RE.finditer(text))
    if len(matches) != 1:
        raise ValueError(
            f"{parity_script}: expected 1 EXPECTED_VERIFY pin, found {len(matches)}"
        )
    match = matches[0]
    counts = [int(match.group(index)) for index in range(2, 11)]
    return PinnedHeadline(match.group(1), *counts)


def baseline_probe_count(baseline_path: Path) -> int:
    return sum(
        1
        for line in baseline_path.read_text(encoding="utf-8").splitlines()
        if line.strip() and not line.lstrip().startswith("#")
    )


def check_readme_and_ci_docs(
    readme_text: str, ci_doc_text: str, pinned: PinnedHeadline
) -> list[str]:
    findings: list[str] = []
    public_rows = [
        line for line in readme_text.splitlines() if line.startswith("| **Public**")
    ]
    if len(public_rows) != 1:
        findings.append(
            f"README.md: expected 1 Public board table row, found {len(public_rows)}"
        )
    else:
        row = public_rows[0]
        expected_board = (
            f"**{pinned.excellent} excellent + {pinned.strong} strong "
            f"+ {pinned.anomaly} declared anomaly**"
        )
        if f"| {pinned.total} reference strategies " not in row:
            findings.append(
                f"README.md Public board row does not state {pinned.total} reference strategies"
            )
        if expected_board not in row:
            findings.append(
                f"README.md Public board row does not match pinned figure {expected_board!r}"
            )
        if "./scripts/check_corpus_parity.sh" not in row:
            findings.append(
                "README.md Public board row does not name measuring command "
                "./scripts/check_corpus_parity.sh"
            )

    expected_reproduce = (
        "`scripts/check_corpus_parity.sh` pins that headline: "
        f"{pinned.excellent} excellent, {pinned.strong} strong, {pinned.anomaly} anomaly."
    )
    if expected_reproduce not in readme_text:
        findings.append(
            f"README.md reproduce section does not match pinned headline {expected_reproduce!r}"
        )

    if f"`{pinned.text}`" not in ci_doc_text:
        findings.append(
            f"docs/ci.md does not cite exact pinned headline {pinned.text!r}"
        )
    expected_summary = (
        f"`excellent={pinned.excellent}, strong={pinned.strong}, "
        f"moderate={pinned.moderate}, anomaly={pinned.anomaly}`"
    )
    if expected_summary not in ci_doc_text:
        findings.append(
            f"docs/ci.md does not match pinned tier summary {expected_summary!r}"
        )
    return findings


class CorpusReadmeFigureTests(unittest.TestCase):
    def setUp(self) -> None:
        self.pinned = read_pinned_headline(ROOT / "scripts" / "check_corpus_parity.sh")
        self.readme = (ROOT / "README.md").read_text(encoding="utf-8")
        self.ci_doc = (ROOT / "docs" / "ci.md").read_text(encoding="utf-8")

    def test_pinned_headline_sums_to_baseline_population(self) -> None:
        tier_sum = (
            self.pinned.excellent
            + self.pinned.strong
            + self.pinned.moderate
            + self.pinned.weak
            + self.pinned.minimal
            + self.pinned.anomaly
            + self.pinned.engine_only
            + self.pinned.missing
        )
        self.assertEqual(tier_sum, self.pinned.total)
        self.assertEqual(
            baseline_probe_count(ROOT / "scripts" / "corpus_parity_baseline.txt"),
            self.pinned.total,
        )

    def test_readme_and_ci_docs_match_pinned_corpus_figure(self) -> None:
        self.assertEqual(
            check_readme_and_ci_docs(self.readme, self.ci_doc, self.pinned), []
        )

    def test_stale_figures_or_missing_command_are_rejected(self) -> None:
        stale_board = self.readme.replace(
            f"**{self.pinned.excellent} excellent + {self.pinned.strong} strong "
            f"+ {self.pinned.anomaly} declared anomaly**",
            "**303 excellent + 8 strong + 1 declared anomaly**",
            1,
        )
        self.assertTrue(check_readme_and_ci_docs(stale_board, self.ci_doc, self.pinned))

        no_command = self.readme.replace("./scripts/check_corpus_parity.sh", "2026-11-19")
        self.assertTrue(check_readme_and_ci_docs(no_command, self.ci_doc, self.pinned))

        stale_reproduce = self.readme.replace(
            f"{self.pinned.excellent} excellent, {self.pinned.strong} strong, "
            f"{self.pinned.anomaly} anomaly.",
            "311 excellent, 1 anomaly.",
            1,
        )
        self.assertTrue(
            check_readme_and_ci_docs(stale_reproduce, self.ci_doc, self.pinned)
        )

        stale_ci = self.ci_doc.replace(
            f"excellent={self.pinned.excellent}, strong={self.pinned.strong}",
            "excellent=303, strong=8",
        )
        self.assertTrue(check_readme_and_ci_docs(self.readme, stale_ci, self.pinned))


if __name__ == "__main__":
    unittest.main()
