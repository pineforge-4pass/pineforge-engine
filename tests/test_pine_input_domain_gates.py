from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]


class PineInputDomainGates(unittest.TestCase):
    def test_scheduler_keeps_whether_its_input_is_observed_ticks(self):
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
