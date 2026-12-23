"""Hand-counted inventories of small generated fragments."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))

from scan_generated_resources import scan  # noqa: E402


class ScanGeneratedResourcesTest(unittest.TestCase):
    def test_history_owners(self):
        # Three rings, one history of collections, one keyed store and one key site.
        result = scan("""
            Series<double> quote;
            Series<bool> flag{17};
            Series<int64_t> clock{depth};
            _PFLocalArrayHistory<std::vector<int>> old{3};
            std::unordered_map<std::string, Series<double>> pool;
            void _eval_security_7(const Bar& b, bool done) {
                pool.try_emplace("x", 29).first->second.push(b.open);
            }
        """)
        self.assertEqual([s["capacity"] for s in result["series"]], [500, 17, None])
        self.assertEqual(result["series"][2]["extent"], ["depth"])
        self.assertEqual(result["histories"][0]["capacity"], 3)
        self.assertEqual(result["counts"]["maps"], 1)
        self.assertEqual(result["growth"][0]["capacity"], 29)
        self.assertEqual(result["counts"]["arrays"], 0)

    def test_collections(self):
        # Two arrays, one map, two matrices; seven possible allocations or grows.
        result = scan("""
            std::vector<double> a;
            _PFSliceArray<int> b;
            PineMap<std::string, int> dict;
            PineMatrix square;
            PineGenericMatrix<bool> mask;
            void on_source_bar(const Bar& b0) {
                a = std::vector<double>{4., 5.};
                a.insert(a.end(), a.begin(), a.end());
                b.push_back(1);
                dict.put_all(other);
                square = PineMatrix::new_(3, 5, 0.);
                mask = PineGenericMatrix<bool>::new_(n, width(2, 1), false);
                mask.add_col(0, flags);
            }
        """)
        self.assertEqual([result["counts"][k] for k in ("arrays", "maps", "matrices", "growth")],
                         [2, 1, 2, 7])
        self.assertEqual([r["capacity"] for r in result["growth"]],
                         [2, None, None, None, 15, None, None])
        self.assertEqual(result["growth"][5]["extent"], ["n", "width(2, 1)"])

    def test_nested_allocation(self):
        # One append and one six-cell temporary; no named matrix variable.
        result = scan("""
            std::vector<PineMatrix> stack;
            stack.push_back(PineMatrix::new_(2, 3, 0.0));
        """)
        self.assertEqual(result["counts"]["matrices"], 0)
        self.assertEqual([r["capacity"] for r in result["growth"]], [None, 6])

    def test_checked_array_size_and_journal(self):
        # One array; the checked constructor has one size, despite two return paths.
        result = scan("""
            std::vector<int> a;
            _PFArrayJournal log;
            a = [&](auto _pf_array_new_size, auto _pf_array_new_value) {
                if (is_na(_pf_array_new_size)) return std::vector<int>();
                return std::vector<int>((size_t)(_pf_array_new_size), _pf_array_new_value);
            }((limit(8, 9)), (0));
            log.push(a, 3);
            log.concat(a, a.end(), b.begin(), b.end());
        """)
        self.assertEqual(result["counts"]["arrays"], 1)
        self.assertEqual([r["op"] for r in result["growth"]], ["new", "push", "concat"])
        self.assertEqual(result["growth"][0]["extent"], ["limit(8, 9)"])

    def test_shared_collection_history(self):
        # One version ring with two write sites, no extra live matrix.
        result = scan("""
            _PFCachedCollectionHistory<PineMatrix> past;
            void on_source_bar(const Bar& x) {
                past.open_slot(owner, true, versions);
                past.close(owner, versions);
            }
        """)
        self.assertEqual(result["histories"][0]["capacity"], 500)
        self.assertEqual(result["counts"]["history_writes"], 2)
        self.assertEqual(result["counts"]["matrices"], 0)

    def test_indicator_sites_and_cache(self):
        # Two state objects, three lexical evaluations, one cache of n results.
        result = scan("""
            ta::Crossover _ta_cross_8;
            pineforge::source::PineFixedSma _ta_sma_9;
            std::vector<double> _precalc__ta_sma_9;
            void precalculate(const Bar* x, int n) {
                _precalc__ta_sma_9.resize(n);
                _ta_sma_9 = pineforge::source::PineFixedSma(23);
                _precalc__ta_sma_9[0] = _ta_sma_9.compute(x[0].low);
            }
            void on_source_bar(const Bar& x) {
                auto v = fresh ? _ta_cross_8.compute(x.low, x.high)
                               : _ta_cross_8.recompute(x.low, x.high);
            }
        """)
        self.assertEqual(result["counts"]["indicators"], 2)
        self.assertEqual(result["indicators"][1]["constructors"], [["23"]])
        self.assertEqual(result["precalc"][0]["extent"], ["n"])
        self.assertEqual(result["counts"]["arrays"], 0)
        self.assertEqual([c["body"] for c in result["indicator_calls"]],
                         ["precalculate", "on_source_bar", "on_source_bar"])

    def test_context_alternatives(self):
        # Three static ids (four branches), one runtime template, two lower buffers.
        result = scan("""
            std::tuple<std::vector<int>, std::vector<bool>> _req_sec_lower_tf_3{};
            struct _RuntimeSec4 : pineforge::RuntimeContextEvaluator {
                decltype(GeneratedStrategy::seed) seed;
            };
            register_security_eval(1, "W", input_tf_, true, false);
            register_security_eval(1, _pf_symbol, "W", input_tf_, true, false, false);
            register_security_chart_eval(2, tf(a,b), input_tf_, true, true, false);
            register_security_lower_tf_eval(3, "2", input_tf_);
        """)
        self.assertEqual(result["counts"]["feeds"], 4)
        self.assertEqual(result["feeds"][0]["timeframes"], ['"W"'])
        self.assertEqual(result["feeds"][1]["timeframes"], ["tf(a,b)"])
        self.assertEqual(result["feeds"][3]["members"], ["seed"])
        self.assertEqual(result["counts"]["arrays"], 2)

    def test_constructor_and_schedule(self):
        # One fixed window and one extra calculation mode; no script loop.
        result = scan("""
            class GeneratedStrategy : public Base {
            public:
                math::Sum _ta_sum_7;
                explicit GeneratedStrategy() : _ta_sum_7(31) {
                    cfg.calc_on_order_fills = true;
                }
                void _pf_set_input_checked() {
                    for (auto& option : options) { use(option); }
                }
            };
        """)
        self.assertEqual(result["indicators"][0]["constructors"], [["31"]])
        self.assertTrue(result["flags"]["calc_on_order_fills"])
        self.assertEqual(result["counts"]["loops"], 0)

    def test_nested_loop_bounds(self):
        # Three nested loops; three order sites at different depths.
        result = scan("""
            void on_source_bar(const Bar& x) {
                int stop = (span);
                for (int j = 1; j <= stop; j += 2) {
                    for (auto [key, value] : pairs) {
                        while (ready(key, next(value))) { strategy_entry(key, true); }
                    }
                    strategy_exit_with_leg_comments(id, target, price, note);
                }
                strategy_close_all(note);
            }
        """)
        self.assertEqual([r["depth"] for r in result["loops"]], [0, 1, 2])
        self.assertEqual(result["loops"][0]["bindings"]["stop"], "(span)")
        self.assertEqual(result["loops"][1]["bound"], "pairs")
        self.assertEqual(result["loops"][2]["bound"], "ready(key, next(value))")
        self.assertEqual([r["depth"] for r in result["orders"]], [3, 1, 0])

    def test_exit_alert_maker(self):
        # Two exits, only the first with a separate body for its four texts.
        result = scan("""
            void on_source_bar(const Bar& b) {
                strategy_exit_with_leg_comments(id, target, price, stop, n, n, n, 100,
                    note, n, group, n, n, std::nullopt, std::nullopt, std::nullopt,
                    [&]() -> pineforge::source::ExitAlertTexts {
                        return {format(b.close, 2), "up, up", "", trail};
                    });
                strategy_exit_with_leg_comments(id, target, price, stop, n, n, n, 100,
                    note, n, group, n, n, std::nullopt, std::nullopt, std::nullopt);
            }
        """)
        made, plain = result["orders"]
        self.assertEqual([len(made["args"]), len(plain["args"])], [17, 16])
        self.assertEqual(made.get("alert_texts"), ["format(b.close, 2)", '"up, up"', '""', "trail"])
        self.assertNotIn("alert_texts", plain)

    def test_excludes_support_and_receipt_text(self):
        # Only the strategy owns a ring and issues a write. One checkpoint field.
        result = scan(r'''
            void helper() { for (;;) { unused.push_back(0); } }
            class GeneratedStrategy : public Base {
            public:
                Series<int> live{9};
                struct _PFScriptState { decltype(GeneratedStrategy::live) _pf_value_0; };
                void on_source_bar(const Bar& x) override {
                    /* Series<double> ghost; */ live.push(1); // list.insert(3);
                    auto text = "for (;;) { mask.add_row(0, \"fake\"); }";
                }
            };
            void receipt() { const char* s = R"(Series<int> fake;)"; }
        ''')
        self.assertEqual([result["counts"][k] for k in
                          ("series", "history_writes", "checkpoints", "growth", "loops")],
                         [1, 1, 1, 0, 0])

    def test_alternative_headers_share_one_body(self):
        # Two possible headers share one body containing a single four-token call.
        result = scan("""
            class GeneratedStrategy : public Base {
            public:
            #ifdef HAS_DETAILS
                template <typename Details>
                void record(const char* message, Details details) noexcept {
            #else
                void record(const char* message) noexcept {
            #endif
                    notify();
                }
            };
        """)
        self.assertEqual(result["body_tokens"], {"record": 4})

    def test_public_fixture_constructor(self):
        # A class member and a nonempty constructor both belong to the generated class.
        fixture = Path(__file__).parent / "fixtures" / "cr559_cli_pair" / "generated.cpp"
        result = scan(fixture.read_text(encoding="utf-8"))
        self.assertGreater(result["body_tokens"]["GeneratedStrategy"], 0)
        self.assertIn("values", [row["name"] for row in result["maps"]])

    def test_nested_first_branches(self):
        # Only the first nested ring and the ring after both groups survive.
        result = scan("""
            #ifndef OUTER
                #if INNER
                    Series<int> kept{3};
                #elif SECOND
                    Series<int> skipped{4};
                #else
                    Series<int> fallback{5};
                #endif
            #else
                #if OTHER
                    Series<int> hidden{6};
                #endif
                Series<int> still_hidden{7};
            #endif
            Series<int> after{8};
        """)
        self.assertEqual([(row["name"], row["line"]) for row in result["series"]],
                         [("kept", 4), ("after", 16)])


if __name__ == "__main__":
    unittest.main()
