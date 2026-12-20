import json
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]
GATES = json.loads((ROOT / 'tests/pine_input_domain_gates.json').read_text())
PINS = GATES['adapter'] + GATES['former_order_gates']


class PineInputDomainGates(unittest.TestCase):
    def test_every_adapter_gate_keeps_its_non_mode_qualifications(self):
        source = (ROOT / 'src/source/pine_adapter.cpp').read_text()
        # expectation corrected: [2778, 15397, 15398] -> [15397, 15398], because
        # the pair sampler left the adapter. Only the two cap gates remain.
        self.assertCountEqual([pin['line'] for pin in GATES['adapter']], [15397, 15398])
        self.assertEqual([pin['line'] for pin in GATES['former_order_gates']].count(2778), 1)
        for pin in GATES['adapter']:
            with self.subTest(rule=pin['rule'], baseline_line=pin['line']):
                self.assertTrue(pin['window'] in source, pin['rule'])

        # Keep the recorded qualification changes for both sets of gates.
        for pin in PINS:
            with self.subTest(rule=pin['rule'], baseline_line=pin['line']):
                self.assertIn(pin['new'], pin['window'])
                old = pin['old']
                if pin['class'] == 'T':
                    expected = old.replace('!stream_mode_', 'modeled_input()').replace(
                        'stream_mode_', '!modeled_input()')
                    expected = expected.replace(
                        'detail::run_state(require_host()).phase == NativeRunPhase::Warmup',
                        '!modeled_input() && detail::run_state(require_host()).phase == NativeRunPhase::Warmup')
                    expected = expected.replace('state.phase == NativeRunPhase::Warmup',
                                                '!modeled_input() && state.phase == NativeRunPhase::Warmup')
                    expected = expected.replace('state.phase != NativeRunPhase::Realtime', 'modeled_input()')
                else:
                    expected = old.replace(' && !stream_mode_', '').replace('!stream_mode_ && ', '')
                    expected = expected.replace('stream_mode_ || ', '').replace(' || stream_mode_', '')
                    expected = expected.replace('state.phase == NativeRunPhase::Batch && ', '')
                    expected = expected.replace(' && state.phase == NativeRunPhase::Batch', '')
                    expected = expected.replace('                && state.phase == NativeRunPhase::Batch', '')
                self.assertEqual(pin['new'], expected)
                self.assertTrue(pin['evidence'])

    def test_wave_gates_are_measured_pins(self):
        pinned = {pin['line'] for pin in PINS}
        self.assertTrue({14178, 15016, 18762, 21206}.issubset(pinned))

    def test_input_domain_depends_only_on_price_provenance(self):
        header = (ROOT / 'include/pineforge/source/pine_input_domain.hpp').read_text()
        # Derived from the rule; the old value had no TradingView reading.
        self.assertNotIn('return provenance != NativePriceProvenance::ObservedPrint;', header)
        self.assertNotIn('is_stream', header)

    def test_tick_derived_close_calculations_keep_the_observed_input_domain(self):
        source = (ROOT / 'src/source/pine_adapter.cpp').read_text()
        self.assertIn('if (input_scheduler_ && input_scheduler_->input_is_observed_ticks())', source)
        self.assertIn('input_scheduler_ = pine_host ? &pine_host->scheduler_ : nullptr;', source)
        predicate = source.split('bool PineExecutionAdapter::modeled_input() const {', 1)[1].split('\n}', 1)[0]
        self.assertNotIn('dynamic_cast', predicate)
        self.assertNotIn('stream_mode_', predicate)
        scheduler = (ROOT / 'src/source/pine_scheduler_native.cpp').read_text()
        self.assertIn('input_is_observed_ticks_ = true;', scheduler)
        self.assertIn('input_is_observed_ticks_ = false;', scheduler)
        hashing = (ROOT / 'src/source/pine_state_hash.cpp').read_text()
        self.assertIn('if (retained_.is_stream) f.b(input_is_observed_ticks_);', hashing)

    def test_known_confirmed_script_label_is_not_rewritten_at_handoff(self):
        source = (ROOT / 'src/source/pine_scheduler_native.cpp').read_text()
        self.assertNotIn('script_bar.timestamp = expected_open;', source)

    def test_session_setter_does_not_discard_warmup_settings(self):
        source = (ROOT / 'src/source/pine_strategy_host.cpp').read_text()
        self.assertIn('void source::PineStrategyHost::set_syminfo_session(const std::string& session) {\n'
                      '    BacktestEngine::set_syminfo_session(session);\n}', source)


if __name__ == '__main__':
    unittest.main()
