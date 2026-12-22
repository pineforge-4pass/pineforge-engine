#!/usr/bin/env python3
"""Hand tables for the per-run resource fit."""

import csv
from io import StringIO
import json
from pathlib import Path
import sys
import unittest

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))

from fit_resource_model import fit, nnls, write_tsv  # noqa: E402


def table(probes, scans=None, *, drop=None, **columns):
    data = StringIO()
    writer = csv.writer(data, delimiter="\t")
    writer.writerow(["probe", *columns, "status"])
    for i, probe in enumerate(probes):
        writer.writerow([probe, *(values[i] for values in columns.values()), "ok"])
    data.seek(0)
    if scans is None:
        scans = [{} for _ in probes]
    inventory = StringIO()
    for groups in scans:
        counts = {key: len(rows) for key, rows in groups.items() if key != "body_tokens"}
        inventory.write(json.dumps({"counts": counts, **groups}) + "\n")
    inventory.seek(0)
    paths = StringIO("".join(f"set/{probe}/generated.cpp\n" for probe in probes))
    report, rows = fit(data, inventory, paths, drop=drop)
    return report["targets"], rows


class FormulaTests(unittest.TestCase):
    def test_relative_fit_hand_table(self):
        # For b + a*x, divide each residual by y. Multiplying the two normal
        # equations by 16 gives 21b + 6a = 28 and 6b + 8a = 16.
        result = nnls({"base": [1, 1, 1], "x": [0, 1, 2]}, [1, 2, 4])
        self.assertAlmostEqual(result["base"], 32 / 33)
        self.assertAlmostEqual(result["x"], 14 / 11)

    def test_negative_slope_stays_at_zero(self):
        # At a = 0 the optimum is b = (1/4 + 1/2 + 1) / (1/16 + 1/4 + 1).
        result = nnls({"base": [1, 1, 1], "x": [0, 1, 2]}, [4, 2, 1])
        self.assertEqual(result["x"], 0)
        self.assertAlmostEqual(result["base"], 4 / 3)

    def test_merge_both_signs_of_correlation(self):
        # The input count is not proportional: r = 11.5 / sqrt(5 * 26.75).
        targets, _ = table("abcd", peak_rss_bytes=[5, 8, 11, 14], bars=[1, 2, 3, 4],
                           input_bars=[2, 4, 6, 9], trades=[4, 3, 2, 1])
        rss = targets["peak_rss_bytes"]
        self.assertEqual(rss["merged"], {"input_bars": "bars", "trades": "bars"})
        self.assertEqual(set(rss["coefficients"]), {"constant", "bars"})
        self.assertAlmostEqual(rss["coefficients"]["bars"], 3)

    def test_sum_of_two_counts_is_dependent_even_without_pairwise_merge(self):
        # x and y are uncorrelated; each correlates with x+y by only 1/sqrt(2).
        # The measured values are 5 + 2*x + 3*y before scaling the counts.
        for scale, extra in ((1, 0), (10**10, 1)):
            with self.subTest(scale=scale):
                targets, _ = table("abcd", peak_rss_bytes=[10, 13, 12, 15],
                                   bars=[scale, scale, 2 * scale, 2 * scale],
                                   input_bars=[scale, 2 * scale, scale, 2 * scale],
                                   trades=[2 * scale, 3 * scale, 3 * scale, 4 * scale + extra])
                rss = targets["peak_rss_bytes"]
                self.assertEqual(rss["dependent"], ["trades"])
                self.assertNotIn("trades", rss["coefficients"])
                self.assertAlmostEqual(rss["coefficients"]["bars"] * scale, 2)
                self.assertAlmostEqual(rss["coefficients"]["input_bars"] * scale, 3)

    def test_even_odd_check_uses_sorted_probes_and_training_rows_only(self):
        # Training on a,c predicts 10. Both b,d exceed 12.5. In reverse,
        # training on b,d predicts 20. The pooled fit predicts 12.
        targets, _ = table("dbac", run_seconds=[20, 20, 10, 10])
        time = targets["run_seconds"]
        for key, count, rate in (("even_to_odd", 2, 1), ("odd_to_even", 0, 0)):
            check = time["checks"][key]
            self.assertEqual((check["n"], check["exceed"], check["rate"]), (2, count, rate))
        self.assertAlmostEqual(time["largest_ratio"], 20 / 12)

    def test_absent_and_partly_empty_counts_drop_only_dependent_terms(self):
        targets, _ = table("ab", run_seconds=[1, 2], script_bars=[7, ""], bars=[3, 5])
        time = targets["run_seconds"]
        self.assertEqual(time["dropped"]["loop_bars"], ["script_bars"])
        self.assertEqual(time["dropped"]["indicator_bars"], ["script_bars"])
        self.assertEqual(time["dropped"]["token_bars"], ["script_bars"])
        self.assertEqual(time["dropped"]["trades"], ["trades"])
        self.assertEqual(time["n"], 2)
        self.assertIn("bars", time["terms"])

    def test_script_bars_scale_helper_tokens_and_evaluator_sites(self):
        # One second of setup, half a second per token per bar, three per site per bar.
        site = dict(line=8, body="evaluate_request", depth=0)
        constructor = dict(site, line=2, body="GeneratedStrategy")
        scans = [dict(body_tokens={"on_bar": 1, "user_fn": 1, "GeneratedStrategy": 30},
                      indicator_calls=[constructor] + [site] * n)
                 for n in (0, 0, 1, 1)]
        targets, _ = table("abcd", scans, script_bars=[1, 2, 1, 2],
                           calculation_calls=[""] * 4, run_seconds=[2, 3, 5, 9])
        rates = targets["run_seconds"]["coefficients"]
        self.assertAlmostEqual(rates["constant"], 1)
        self.assertAlmostEqual(rates["token_bars"], 0.5)
        self.assertAlmostEqual(rates["indicator_bars"], 3)

    def test_join_by_directory_keeps_full_measurement_names(self):
        data = StringIO("probe\tstatus\trun_seconds\nvalidation/b\tok\t10\nvalidation/a\tok\t1\n")
        paths = StringIO("validation/a/generated.cpp\nvalidation/b/generated.cpp\n")
        report, rows = fit(data, StringIO("{}\n{}\n"), paths)
        self.assertEqual(report["join"]["ok"], 2)
        self.assertEqual([row["probe"] for row in rows], ["validation/a", "validation/b"])
        trace, = report["targets"]["run_seconds"]["trace"]
        self.assertEqual((trace["probe"], trace["scan_line"]), ("validation/b", 2))

    def test_duplicate_directory_on_either_side_is_not_compared(self):
        for measure, scan in (("other/a", "other/b"), ("other/b", "other/a")):
            with self.subTest(measure=measure, scan=scan):
                data = StringIO(f"probe\tstatus\nvalidation/a\tok\n{measure}\tok\n")
                paths = StringIO(f"validation/a/generated.cpp\n{scan}/generated.cpp\n")
                with self.assertRaisesRegex(ValueError, "NOT COMPARED.*validation/a.*other/a"):
                    fit(data, StringIO("{}\n{}\n"), paths)

    def test_join_keeps_source_lines_and_excludes_failed_probes(self):
        data = StringIO("status\trun_seconds\tprobe\nok\t3\tb\nok\t4\ta\nfail\t5\tc\n")
        paths = StringIO("c/generated.cpp\nb/generated.cpp\nd/generated.cpp\n")
        report, rows = fit(data, StringIO("{}\n" * 3), paths)
        join = report["join"]
        self.assertEqual((join["matched"], join["ok"]), (2, 1))
        self.assertEqual((join["measure_only_count"], join["scan_only_count"]), (1, 1))
        self.assertEqual(join["measure_only"][0]["line"], 3)
        self.assertEqual(join["scan_only"], [{"probe": "d", "line": 3}])
        self.assertEqual(join["excluded"], [{"probe": "c", "line": 4, "status": "fail"}])
        self.assertEqual([row["probe"] for row in rows], ["b"])

    def test_scan_list_cannot_shift_json_lines(self):
        with self.assertRaisesRegex(ValueError, "NOT COMPARED.*1.*2"):
            fit(StringIO("probe\tstatus\nb\tok\n"), StringIO("{}\n"),
                StringIO("a/generated.cpp\nb/generated.cpp\n"))

    def test_trace_keeps_helper_growth_and_omits_constructor_and_members(self):
        site = dict(line=17, body="user_fn", depth=1, extent=["length"], op="resize")
        skipped = [dict(site, line=2, body=None), dict(site, line=4, body="GeneratedStrategy")]
        scans = [{"growth": skipped + [site] * n} for n in (1, 1, 1, 2, 3)]
        # 30/10 for growth beats 120/100 for input despite the smaller count.
        targets, _ = table("abcde", scans, script_bars=[10] * 5, input_bars=[100, 100, 100, 120, 120],
                           peak_rss_bytes=[10, 10, 10, 10, 100])
        trace, = targets["peak_rss_bytes"]["trace"]
        self.assertEqual((trace["probe"], trace["top_term"]), ("e", "growth_bars"))
        self.assertEqual((trace["term_value"], trace["median"]), (30, 10))
        self.assertIn("M16", trace["model_rows"])
        self.assertEqual(trace["scanner_rows"], [
            dict(group="growth", line=17, body="user_fn", depth=1, extent=["length"])
        ] * 3)

    def test_loop_depth_weights_over_zero_median_and_optional_counts(self):
        outer = dict(line=3, body="evaluate_request", depth=0)
        inner = dict(line=5, body="evaluate_request", depth=1)
        skipped = [dict(outer, line=1, body=None), dict(outer, line=2, body="GeneratedStrategy")]
        scans = [{"loops": skipped + [outer, inner] * n} for n in (0, 0, 0, 1, 1)]
        targets, _ = table("abcde", scans, run_seconds=[1, 1, 1, 1, 10],
                           script_bars=[7] * 5, security_feeds_total=[3] * 5,
                           eval_complete_count=[2] * 5, eval_partial_count=[1] * 5,
                           magnifier_sample_ticks_total=[12] * 5)
        time = targets["run_seconds"]
        self.assertEqual(time["terms"]["evaluations"]["columns"],
                         ["eval_complete_count", "eval_partial_count"])
        self.assertIn("magnification", time["terms"])
        self.assertIn("feed_events", time["terms"])
        trace, = time["trace"]
        # The outer loop contributes one and the inner loop two on each of seven bars.
        self.assertEqual((trace["top_term"], trace["term_value"], trace["median"]),
                         ("loop_bars", 21, 0))
        self.assertEqual([(s["line"], s["body"], s["depth"]) for s in trace["scanner_rows"]],
                         [(3, "evaluate_request", 0), (5, "evaluate_request", 1)])

    def test_unexplained_arena_excess_in_both_outputs(self):
        targets, rows = table("abcd", arena_high_water=[10, 10, 10, 100], trades=[3, 3, 3, 1])
        trace, = targets["arena_high_water"]["trace"]
        self.assertEqual((trace["probe"], trace["mark"]), ("d", "UNEXPLAINED"))
        output = StringIO()
        write_tsv(output, rows)
        output.seek(0)
        records = list(csv.DictReader(output, delimiter="\t"))
        self.assertEqual([r["mark"] for r in records], ["", "", "", "UNEXPLAINED"])
        self.assertEqual(records[-1]["top_term"], "")
        self.assertAlmostEqual(float(records[-1]["ratio"]), 100 / float(records[-1]["prediction"]))

    def test_idle_arena_is_distinct_from_missing_and_has_no_relative_weight(self):
        targets, _ = table("abc", arena_high_water=[0, "", 10], peak_rss_bytes=[8, 9, 11])
        arena = targets["arena_high_water"]
        self.assertEqual(arena["n"], 1)
        self.assertEqual([row["value"] for row in arena["excluded"]], [0, None])
        self.assertIn("NOT COMPARED", arena["checks"]["even_to_odd"]["reason"])
        self.assertEqual(targets["peak_rss_bytes"]["n"], 3)

    def test_drop_trade_counts_from_every_target_before_fitting(self):
        values = [10, 10, 10, 100]
        targets, _ = table("abcd", drop="trades,open_trades", trades=[0, 0, 0, 9],
                           open_trades=[0, 1, 0, 2], peak_rss_bytes=values,
                           arena_high_water=values, run_seconds=values)
        for name, target in targets.items():
            with self.subTest(target=name):
                for term in ("trades", "open_trades"):
                    self.assertEqual(target["dropped"][term], "flag")
                    self.assertNotIn(term, target["terms"])
                self.assertEqual(set(target["coefficients"]), {"constant"})
                trace, = target["trace"]
                self.assertEqual((trace["probe"], trace["mark"]), ("d", "UNEXPLAINED"))

    def test_unknown_drop_name_fails_before_reading_measurements(self):
        with self.assertRaisesRegex(ValueError, "unknown.*trade_typo"):
            fit(StringIO(), StringIO(), StringIO(), drop="trades,trade_typo")

    def test_drop_intercept_keeps_a_constant_predictor(self):
        targets, _ = table("ab", drop="constant", bars=[3, 3], run_seconds=[9, 9])
        time = targets["run_seconds"]
        self.assertNotIn("constant", time["coefficients"])
        self.assertAlmostEqual(time["coefficients"]["bars"], 3)


if __name__ == "__main__":
    unittest.main()
