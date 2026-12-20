"""Released C++ enum numbers are immutable; execute on the lab box."""
import json
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
HEADER = "include/pineforge/run_failure_codes.hpp"
RELEASED_FIXTURE = Path(__file__).with_name("run_failure_code_numbers_v1_6_3.json")
V170_ADDITIONS = {
    "report_mode_unsupported": 65,
    "report_sink_failed": 66,
    "scratch_capacity_exceeded": 67,
    "scratch_configuration_invalid": 68,
    "scratch_io_failed": 69,
}
# The 1.9.0 group is numbered by name, after the released prefix.
V190_ADDITIONS = {
    "diagnostic_budget_exceeded": 70,
    "report_budget_exceeded": 71,
    "report_channel_failed": 72,
    "run_deadline_exceeded": 73,
    "run_descriptor_limit_exceeded": 74,
    "run_isolation_unavailable": 75,
    "run_process_refused": 76,
    "run_producer_failed": 77,
    "run_quota_configuration_invalid": 78,
    "run_resource_quota_exceeded": 79,
}
# The first group after 1.9.0 ships in 1.11.0 (no 1.10.1 was released), so the
# generator orders it by name. These are contract pins, not measured output.
V1110_ADDITIONS = {
    "pine_map_capacity_exceeded": 80,
    "runtime_history_budget_exhausted": 81,
    "runtime_storage_observation_incomplete": 82,
}
# The 1.12.0 group is numbered by name after the selected-capacity suffix below.
# These are contract pins, not measured output.
V1120_ADDITIONS = {
    "pine_timezone_error": 88,
}
# The 1.13.0 group is numbered by name after the 1.12.0 group.
# These are contract pins, not measured output.
V1130_ADDITIONS = {
    "currency_conversion_rate_unavailable": 89,
}
# The 2.0.0 group is numbered by name after the 1.13.0 group.
# These are contract pins, not measured output.
V200_ADDITIONS = {
    "max_unfilled_orders_exceeded": 90,
}
# The selected-capacity additions are an independently closed membership list.
# The generator orders same-release additions by name, so this tuple also pins
# the contiguous suffix after the released map code without reading the
# catalog or generated enum to discover its members.
SELECTED_CAPACITY_ADDITIONS = (
    "selected_auxiliary_rows_limit_exceeded",
    "selected_bytes_limit_exceeded",
    "selected_primary_rows_limit_exceeded",
    "selected_script_bars_limit_exceeded",
    "selected_source_rows_limit_exceeded",
)
# expectation corrected: 90 -> 91, because the catalog adds
# max_unfilled_orders_exceeded (2.0.0).
EXPECTED_ENUMERATOR_COUNT = 91
sys.path.insert(0, str(ROOT / "scripts"))

import check_run_failure_codes as registry


def numbers(text):
    body = text.split("enum class RunFailureCode : std::uint16_t {", 1)[1].split("};", 1)[0]
    rows = re.findall(r"^\s+([a-z][a-z0-9_]*) = ([0-9]+),$", body, re.MULTILINE)
    assert rows and len(rows) == len({name for name, _ in rows})
    return {name: int(number) for name, number in rows}


def released_numbers():
    # Copied from the released tag, independently of the generator and HEAD.
    # Only fixed, repository-owned paths are followed, never an argv path.
    print(f"release enum fixture input: {RELEASED_FIXTURE}", flush=True)
    released = json.loads(RELEASED_FIXTURE.read_text(encoding="utf-8"))
    assert len(released) == 65
    assert released["none"] == 0 and max(released.values()) == 64
    assert set(released.values()) == set(range(65))

    # Snapshots always use the fixture; available history also checks its source.
    try:
        tag = subprocess.run(
            ["git", "-C", str(ROOT), "rev-parse", "--verify", "v1.6.3"],
            capture_output=True, text=True, check=False)
    except FileNotFoundError:
        tag = None
    if tag is not None and tag.returncode == 0:
        print(f"release enum tag input: v1.6.3:{HEADER}", flush=True)
        result = subprocess.run(
            ["git", "-C", str(ROOT), "show", f"v1.6.3:{HEADER}"],
            capture_output=True, text=True, check=False)
        assert result.returncode == 0, result.stderr
        assert released == numbers(result.stdout), "fixture differs from v1.6.3 header"
    return released


def assert_selected_capacity_suffix(values):
    first = max(V1110_ADDITIONS.values()) + 1
    assert [values.get(name) for name in SELECTED_CAPACITY_ADDITIONS] == list(
        range(first, first + len(SELECTED_CAPACITY_ADDITIONS)))


def test_run_failure_code_numbers_stable():
    released = released_numbers()
    current = numbers((ROOT / HEADER).read_text())
    assert {name: current.get(name) for name in released} == released
    assert len(set(current.values())) == len(current)
    assert all(value > 64 for name, value in current.items() if name not in released)
    assert {name: current.get(name) for name in V170_ADDITIONS} == V170_ADDITIONS
    assert {name: current.get(name) for name in V190_ADDITIONS} == V190_ADDITIONS
    assert {name: current.get(name) for name in V1110_ADDITIONS} == V1110_ADDITIONS
    assert {name: current.get(name) for name in V1120_ADDITIONS} == V1120_ADDITIONS
    assert {name: current.get(name) for name in V1130_ADDITIONS} == V1130_ADDITIONS
    assert {name: current.get(name) for name in V200_ADDITIONS} == V200_ADDITIONS
    assert_selected_capacity_suffix(current)
    assert set(current.values()) == set(range(EXPECTED_ENUMERATOR_COUNT))
    header = (ROOT / HEADER).read_text()
    assert re.search(r"kRunFailureCodeCount = ([0-9]+);", header).group(1) == str(
        EXPECTED_ENUMERATOR_COUNT)


def test_run_failure_generator_appends_after_released_numbers():
    released = released_numbers()
    catalogue, _ = registry.load_catalog(ROOT)
    generated = numbers(registry.render_codes_header(catalogue))
    assert {name: generated.get(name) for name in released} == released
    assert {name: generated.get(name) for name in V170_ADDITIONS} == V170_ADDITIONS
    assert {name: generated.get(name) for name in V190_ADDITIONS} == V190_ADDITIONS
    assert {name: generated.get(name) for name in V1110_ADDITIONS} == V1110_ADDITIONS
    assert {name: generated.get(name) for name in V1120_ADDITIONS} == V1120_ADDITIONS
    assert {name: generated.get(name) for name in V1130_ADDITIONS} == V1130_ADDITIONS
    assert {name: generated.get(name) for name in V200_ADDITIONS} == V200_ADDITIONS
    assert_selected_capacity_suffix(generated)
    for path, rendered in registry.generated(catalogue).items():
        assert (ROOT / path).read_text(encoding="utf-8") == rendered, str(path)
    # A future alphabetically earlier addition cannot shift any existing code.
    future = {**catalogue, "codes": {
        **catalogue["codes"],
        "aaa_future_code": {
            "class": "unsupported", "retryable": False, "args": {},
            "english": ["Future mode."], "description": "A future mode.",
            "since": "99.0.0",
        },
    }}
    appended = numbers(registry.render_codes_header(future))
    assert {name: appended.get(name) for name in generated} == generated
    assert appended["aaa_future_code"] == max(generated.values()) + 1


def test_run_failure_generator_orders_later_release_groups_numerically():
    catalogue, _ = registry.load_catalog(ROOT)
    current = numbers(registry.render_codes_header(catalogue))
    future = {**catalogue, "codes": dict(catalogue["codes"])}
    for name, since in (("aaa_tenth_release", "10.0.0"),
                        ("zzz_third_release", "3.0.0"),
                        ("aaa_third_release", "3.0.0")):
        future["codes"][name] = {
            "class": "unsupported", "retryable": False, "args": {},
            "english": ["Future mode."], "description": "A future mode.",
            "since": since,
        }
    appended = numbers(registry.render_codes_header(future))
    assert {name: appended.get(name) for name in current} == current
    first = max(current.values()) + 1
    assert [appended[name] for name in (
        "aaa_third_release", "zzz_third_release", "aaa_tenth_release",
    )] == [first, first + 1, first + 2]


def test_report_channel_catalog_contract():
    # Independent literals from the report-channel contract's catalog table.
    # The released 1.8.0 is already the baseline; these rows target 1.9.0.
    integer = {"kind": "integer"}
    optional_integer = {"kind": "integer", "optional": True}
    expected = {
        "report_budget_exceeded": (
            "resource",
            {
                "channel": {"kind": "vocab", "values": ["json", "aggregate"]},
                "cap_bytes": integer, "used_bytes": integer, "requested_bytes": integer,
            },
            "The report exceeds its admitted byte budget.",
        ),
        "diagnostic_budget_exceeded": (
            "resource",
            {"cap_bytes": integer, "used_bytes": integer, "requested_bytes": integer},
            "The diagnostics exceed their admitted byte budget.",
        ),
        "report_channel_failed": (
            "resource",
            {
                "channel": {"kind": "vocab", "values": [
                    "report", "sink", "candidate", "diagnostic", "status",
                ]},
                "reason": {"kind": "vocab", "values": [
                    "setup", "io", "peer_closed", "deadline", "protocol",
                ]},
            },
            "A report transport could not complete.",
        ),
        "run_isolation_unavailable": (
            "unsupported",
            {"reason": {"kind": "vocab", "values": ["platform", "policy", "descriptor"]}},
            "The requested report isolation is unavailable.",
        ),
        "run_process_refused": (
            "resource",
            {"operation": {"kind": "vocab", "values": ["fork", "vfork", "clone", "clone3"]}},
            "The native process attempted forbidden process creation.",
        ),
        "run_deadline_exceeded": (
            "resource",
            {"stage": {"kind": "vocab", "values": [
                "prepare", "compile", "run", "finalize", "publish",
            ]}},
            "The admitted channel lifetime expired.",
        ),
        "run_producer_failed": (
            "resource",
            {
                "reason": {"kind": "vocab", "values": ["exit", "signal", "claim"]},
                "exit_status": optional_integer, "signal": optional_integer,
            },
            "The native report producer did not complete successfully.",
        ),
    }
    catalogue, _ = registry.load_catalog(ROOT)
    released = released_numbers()
    expected_names = (
        (set(released) - {"none"})
        | set(V170_ADDITIONS)
        | set(V190_ADDITIONS)
        | set(V1110_ADDITIONS)
        | set(V1120_ADDITIONS)
        | set(V1130_ADDITIONS)
        | set(V200_ADDITIONS)
        | set(SELECTED_CAPACITY_ADDITIONS)
    )
    assert set(catalogue["codes"]) == expected_names
    for name, (cls, args, english) in expected.items():
        entry = catalogue["codes"].get(name)
        assert entry is not None, name
        assert entry["class"] == cls, name
        assert entry["retryable"] is False, name
        assert entry["since"] == "1.9.0", name
        assert entry["args"] == args, name
        assert entry["english"] == [english], name


def test_cr559_map_capacity_catalog_contract():
    catalogue, _ = registry.load_catalog(ROOT)
    entry = catalogue["codes"]["pine_map_capacity_exceeded"]
    assert entry["class"] == "strategy_limit"
    assert entry["retryable"] is False
    assert entry["since"] == "1.11.0"
    assert entry["args"] == {
        "bar_index": {"kind": "integer"}, "code": {"kind": "identifier"},
        "maxSize": {"kind": "integer"}, "currSize": {"kind": "integer"}}
    assert entry["english"] == [
        "Error on bar {bar_index}: A map cannot have more than {maxSize} "
        "key-value pairs. The current size is {currSize}.",
        "Error before the first bar: A map cannot have more than {maxSize} "
        "key-value pairs. The current size is {currSize}."]
