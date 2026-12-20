#!/usr/bin/env python3
"""Check the inert trade digest used by the seeded-risk experiment."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory
import unittest


class SeededRiskExperiment(unittest.TestCase):
    def test_inert_run_uses_the_lot_identity_digest(self):
        scripts = Path(__file__).resolve().parent
        shell = (scripts / 'check_seeded_risk_experiment.sh').read_text()
        # Run the two real readers without building the corpus strategies.
        start = shell.index('  pinned=')
        readers = shell[start:shell.index('  line=', start)]

        with TemporaryDirectory(dir=scripts.parent) as directory:
            work = Path(directory)
            staged = work / 'src/scripts'
            staged.mkdir(parents=True)
            shutil.copy(scripts / 'corpus_trades_identity.py', staged)
            base = work / 'out/base'
            base.mkdir(parents=True)
            header = 'Signal,Engine entry incarnation,Price\n'
            (base / 'sample.csv').write_text(header + 'buy,82,10.00\nsell,82,11.00\n')
            ranked = header + 'buy,1,10.00\nsell,1,11.00\n'
            pin = hashlib.sha256(ranked.encode()).hexdigest()
            (staged / 'corpus_parity_baseline.txt').write_text(
                f'{pin}  validation/sample/engine_trades.csv\n')

            values = subprocess.check_output(
                ['bash', '-eu', '-c', readers + 'printf "%s\\n" "$pinned" "$got"'],
                cwd=work, env={**os.environ, 'WORK': str(work), 'p': 'sample'}, text=True)
            self.assertEqual(values.splitlines(), [pin, pin])


if __name__ == '__main__':
    unittest.main()
