"""Days off and short days given to the public runner: a built strategy that
requests its own symbol shows what they change, the image's driver how a bad
list is refused."""
import contextlib
from datetime import datetime
import io
import json
import os
from pathlib import Path
import sys
from unittest import mock

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "scripts"), str(ROOT / "docker")]
import pf_release_run
import run_json
import run_strategy

HALF_HOUR = 1_800_000
LISTS = {"session_corrections": [[20110106, "0930-1200"]], "session_holidays": [20110107]}


def prepare(tmp_path, lists, opening="2011-01-{:02}T09:30+00:00", days=(3, 4, 6, 10, 12),
            session="0930-1600:23456", kind="stock"):
    """A chart with the first two half hours of each day, and the settings of its run."""
    chart = tmp_path / "chart.csv"
    opens = [int(datetime.fromisoformat(opening.format(day)).timestamp()) * 1000 for day in days]
    chart.write_text("timestamp,open,high,low,close,volume\n" + "".join(
        f"{at},100,100,100,100,1\n" for first in opens for at in (first, first + HALF_HOUR)))
    return run_strategy.inputs_run_kwargs(
        {"input_tf": "30", "script_tf": "30",
         "runtime_overrides": {"timezone": "UTC", "session": session, "type": kind, **lists}},
        tmp_path, chart, env={})


def finished_periods(library, period, chart, settings):
    counts = []
    run_strategy.Strategy(Path(os.environ[library])).run(
        chart, {"period": period}, **settings,
        on_report=lambda report: counts.append(report.security_eval_complete_total))
    return counts[0]


@pytest.mark.parametrize("period, lists, market, counts", [
    # The bars alone make the pairs 3 4 | 6 10 | 12. With the 7th off every other scheduled
    # day counts, also without a bar: 3 4 | 5 6 | 10 11 | 12. The last pair stays open.
    ("2D", {"session_holidays": [20110107]}, {}, (2, 3)),
    # The last day stops at 09:00, two hours early. It is over there only when it is listed.
    ("1D", {"session_corrections": [[20300103, "0800-0900"]]},
     {"opening": "2030-01-{:02}T08:00+00:00", "days": (2, 3), "session": "0800-1100:23456",
      "kind": "cfd"}, (1, 2)),
], ids=["day-off", "short-day"])
def test_a_listed_day_changes_the_periods_of_a_request(tmp_path, period, lists, market, counts):
    assert counts == tuple(
        finished_periods("PF_OWN_FEEDS_SO", period, *prepare(tmp_path, given, **market))
        for given in ({}, lists))


@pytest.mark.parametrize("library, lists", [
    ("PF_OWN_FEEDS_SO", {"session_holidays": 20110107}),
    ("PF_OWN_FEEDS_SO", {"session_holidays": ["2011-01-07"]}),
    ("PF_OWN_FEEDS_SO", {"session_holidays": [20110229]}),
    ("PF_OWN_FEEDS_SO", {"session_corrections": [20110107]}),
    ("PF_OWN_FEEDS_SO", {"session_corrections": [[20110229, "0930-1200"]]}),
    ("PF_NO_OWN_FEEDS_SO", {"session_holidays": [20110107]}),
], ids=["no-list", "no-number", "unknown-day", "no-hours", "unknown-short-day", "no-setter"])
def test_a_bad_list_is_refused_in_the_words_of_the_image(tmp_path, library, lists):
    with pytest.raises(RuntimeError) as refused:
        finished_periods(library, "2D", *prepare(tmp_path, lists))
    error = refused.value
    facts = tmp_path / "syminfo.json"
    facts.write_text(json.dumps(lists))
    with contextlib.redirect_stdout(io.StringIO()) as output:
        run_json.main(["--so", os.environ[library], "--ohlcv", str(tmp_path / "chart.csv"),
                       "--syminfo", str(facts)])
    line = json.loads(output.getvalue())
    assert ((str(error), error.run_failure_code, json.loads(error.run_failure_args))
            == (line["error"], line["code"], line["args"]))


def test_the_image_gets_the_lists_as_given(tmp_path):
    (tmp_path / "generated.cpp").touch()
    chart, settings = prepare(tmp_path, LISTS)
    with mock.patch.object(pf_release_run, "run_release", return_value={}) as launch:
        run_strategy._run_via_docker(tmp_path, chart, {}, settings, None, None)
    handed = launch.call_args.kwargs["syminfo"]
    assert {name: handed.get(name) for name in LISTS} == LISTS


def test_the_record_of_a_run_names_the_lists(tmp_path):
    record = run_strategy.build_runtime_provenance(prepare(tmp_path, LISTS)[1], None)
    assert {name: record.get(name) for name in LISTS} == LISTS
