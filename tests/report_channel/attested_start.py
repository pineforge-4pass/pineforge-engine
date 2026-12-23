# SPDX-License-Identifier: Apache-2.0
"""Start the report supervisor as if a host vouched for the run.

usage: attested_start.py SCRIPT [its arguments]

SCRIPT is docker/pineforge_report_supervise.py, or docker/run_json.py, which
hands over to it. The supervisor starts nothing until a host vouches for the
isolation around the run, and no host does so yet. The tests isolate nothing
either: PF_REPORT_TEST_ATTESTATION holds what such a host would say, as JSON.
The finalizer also gets the names that observe_finalizer.c reads.
"""
import json
import os
from pathlib import Path
import runpy
import sys

ATTESTATION = json.loads(os.environ.pop("PF_REPORT_TEST_ATTESTATION"))
OBSERVER = (
    "LD_PRELOAD", "PF_REPORT_TEST_TRACE", "PF_REPORT_TEST_PAUSE_PROBE",
    "PF_REPORT_TEST_STDOUT_AUDIT", "PF_REPORT_TEST_HOLD_RECEIPT",
    "PF_REPORT_TEST_FAIL_AFTER_RECEIPT", "PF_REPORT_TEST_CORRUPT_STDOUT",
    "PF_REPORT_TEST_EXCESS_STDOUT", "PF_REPORT_TEST_IGNORE_TERM",
    "PF_REPORT_TEST_HOLD_OVERFLOW", "PF_REPORT_TEST_OUTPUT_AFTER_TERM")

del sys.argv[0]
SCRIPT = Path(sys.argv[0]).absolute()
# The place where Python puts the folder of the script that it starts.
sys.path[0] = str(SCRIPT.parent)
import pineforge_report_supervise as supervise  # noqa: E402


class Attested(supervise.Supervisor):
    def attestation(self):
        return ATTESTATION

    def validator_environment(self):
        return {**super().validator_environment(),
                **{name: os.environ[name] for name in OBSERVER if name in os.environ}}


supervise.Supervisor = Attested
if SCRIPT.name == "run_json.py":
    # Its own import of the supervisor finds the one above.
    runpy.run_path(str(SCRIPT), run_name="__main__")
else:
    sys.exit(supervise.main())
