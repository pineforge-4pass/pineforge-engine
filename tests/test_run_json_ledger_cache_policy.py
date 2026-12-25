"""Real C descriptor/consumer projection and exact ctypes layout."""
import argparse
import ctypes
import importlib.util
import os
from pathlib import Path
import sys

import pytest

PROJECT_DIR = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(PROJECT_DIR / "scripts"))
sys.path.insert(0, str(PROJECT_DIR / "docker"))


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    # Dataclasses used by both wrappers resolve their defining module here.
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


@pytest.fixture(params=["docker/run_json.py", "scripts/run_strategy.py"])
def wrapper(request):
    return load("ledger_policy_" + Path(request.param).stem, PROJECT_DIR / request.param)


def test_exact_existing_c_layout(wrapper):
    # A baseline behavioral failure (24 != 32 on LP64), not a missing new API.
    assert ctypes.sizeof(wrapper.CachePolicyEntryC) == 16
    assert ctypes.sizeof(wrapper.CachePolicyC) == 32
    assert wrapper.CachePolicyEntryC.kind.offset == 0
    assert wrapper.CachePolicyEntryC.reserved.offset == 4
    assert wrapper.CachePolicyEntryC.capacity_bytes.offset == 8
    assert wrapper.CachePolicyC.entries.offset == 16
    assert wrapper.CachePolicyC.reserved.offset == 24


def test_run_json_total_memory(runtime, monkeypatch, capsys):
    wrapper = load("memory_limit_run_json", PROJECT_DIR / "docker/run_json.py")
    key = "PINEFORGE_MEMORY_LIMIT_BYTES"
    monkeypatch.delenv(key, raising=False)
    state = runtime.ledger_fixture_create()
    wrapper._bind_cache_policy(runtime)
    original = runtime.strategy_set_cache_policy_v1
    sent = []

    def record(handle, pointer):
        policy = ctypes.cast(pointer, ctypes.POINTER(wrapper.CachePolicyC)).contents
        assert policy.entry_count == 1
        entry = policy.entries[0]
        sent.append((entry.kind, entry.capacity_bytes))
        return original(handle, pointer)

    monkeypatch.setattr(runtime, "strategy_set_cache_policy_v1", record)

    def apply(*argv):
        args = wrapper._parse_output_series_limit(argparse.ArgumentParser(), list(argv))
        wrapper._apply_memory_limit(runtime, state, args)

    try:
        apply()
        assert sent == []
        apply("--memory-limit", "1000000")
        monkeypatch.setenv(key, "2000000")
        apply()
        monkeypatch.setenv(key, "bad")
        apply("--memory-limit=3000000")
        for argv in ([], ["--memory-limit", "1.5"], ["--memory-limit", str(1 << 64)]):
            with pytest.raises(SystemExit) as bad:
                apply(*argv)
            assert bad.value.code == 2
        assert sent == [(32, 1000000), (32, 2000000), (32, 3000000)]
        with pytest.raises(wrapper.StrategyLibraryError):
            wrapper._apply_memory_limit(MissingSetterAPINegativeFixture(), state, args=argparse.Namespace(
                memory_limit=1000000))
        # expectation corrected: refused -> the smallest total in its place, because
        # docs/pages/memory-management.md now says that the programs take it and go on.
        capsys.readouterr()
        apply("--memory-limit=1")
        (_, first), (kind, least) = sent[3:]
        assert (first, kind) == (1, 32) and least > 1
        assert capsys.readouterr().err == (
            "run_json: the memory limit of 1 bytes for the engine's stores is below the smallest one; "
            f"they get {least} bytes\n")
    finally:
        runtime.ledger_fixture_free(state)


class MissingSetterAPINegativeFixture:
    """API-negative object only; not a runtime or memory measurement."""

    def __init__(self):
        self.lookups = []

    def __getattr__(self, name):
        self.lookups.append(name)
        if name == "strategy_set_cache_policy_v1":
            raise AttributeError(name)
        raise AssertionError(f"unexpected runtime API access: {name}")


def reject_policy_work(*args, **kwargs):
    raise AssertionError("unexpected policy binding or construction")


def test_missing_setter_api_negative_controls_detect_access():
    lib = MissingSetterAPINegativeFixture()
    with pytest.raises(AssertionError, match="unexpected runtime API access"):
        getattr(lib, "strategy_get_last_error_code")
    assert lib.lookups == ["strategy_get_last_error_code"]
    with pytest.raises(AssertionError, match="unexpected policy binding or construction"):
        reject_policy_work()


@pytest.mark.parametrize("capacity", [None, 4096, 0], ids=["omitted-auto", "finite", "zero"])
def test_wrapper_requires_setter_for_every_policy_request(wrapper, monkeypatch, capacity):
    # Reject every explicit replacement request before policy/native work.
    # These sentinels detect accesses; they supply no policy or runtime result.
    lib = MissingSetterAPINegativeFixture()
    monkeypatch.setattr(wrapper, "CachePolicyEntryC", reject_policy_work)
    monkeypatch.setattr(wrapper, "CachePolicyC", reject_policy_work)
    if hasattr(wrapper, "_bind_cache_policy"):
        monkeypatch.setattr(wrapper, "_bind_cache_policy", reject_policy_work)
    error_type = getattr(wrapper, "StrategyLibraryError", RuntimeError)
    with pytest.raises(
        error_type, match="ledger cache policy requires strategy_set_cache_policy_v1"
    ) as refused:
        wrapper.apply_ledger_cache_policy(lib, object(), capacity)
    assert type(refused.value) is error_type
    if hasattr(wrapper, "StrategyLibraryError"):
        assert refused.value.code == "strategy_library_incompatible"
        assert refused.value.code_args == {"reason": "setter_missing"}
    assert lib.lookups == ["strategy_set_cache_policy_v1"]


@pytest.fixture
def runtime():
    path = os.environ.get("PF_LEDGER_CACHE_POLICY_FIXTURE")
    if not path:
        pytest.fail("the real ledger fixture is required; no mocked green control")
    lib = ctypes.CDLL(path)
    lib.ledger_fixture_create.restype = ctypes.c_void_p
    lib.ledger_fixture_free.argtypes = [ctypes.c_void_p]
    lib.ledger_fixture_policy.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    lib.ledger_fixture_policy.restype = ctypes.c_int
    lib.ledger_fixture_run.argtypes = [ctypes.c_void_p, ctypes.c_uint64]
    lib.ledger_fixture_run.restype = ctypes.c_int
    lib.ledger_fixture_initial_rows.restype = ctypes.c_uint64
    lib.ledger_fixture_default_rows.restype = ctypes.c_uint64
    lib.ledger_fixture_capacity.argtypes = [ctypes.c_uint64]
    lib.ledger_fixture_capacity.restype = ctypes.c_uint64
    lib.ledger_fixture_rows.argtypes = [ctypes.c_void_p]
    lib.ledger_fixture_rows.restype = ctypes.c_uint64
    lib.ledger_fixture_read.argtypes = [ctypes.c_void_p, ctypes.c_uint64]
    lib.ledger_fixture_read.restype = ctypes.c_uint64
    lib.strategy_get_last_error_code.argtypes = [ctypes.c_void_p]
    lib.strategy_get_last_error_code.restype = ctypes.c_char_p
    lib.strategy_get_last_error_args.argtypes = [ctypes.c_void_p]
    lib.strategy_get_last_error_args.restype = ctypes.c_char_p
    return lib


def test_real_descriptor_presence_and_repeated_run_setup(wrapper, runtime):
    state = runtime.ledger_fixture_create()
    initial = runtime.ledger_fixture_initial_rows()
    # Omission holds the byte default's rows (the fixture derives them
    # independently of the runtime); an explicit finite value holds exactly the
    # rows its bytes convert to, so the two differ and presence is not guessed
    # from equality with the default.
    default_rows = runtime.ledger_fixture_default_rows()
    assert default_rows != initial
    finite = runtime.ledger_fixture_capacity(initial)
    try:
        for capacity in (None, finite, 0, None, finite):
            # Disable shared history pages so a ledger miss reaches the backing file.
            settings = [wrapper.CachePolicyEntryC(kind=16, reserved=0, capacity_bytes=0)]
            if capacity is not None:
                settings.append(wrapper.CachePolicyEntryC(kind=1, reserved=0, capacity_bytes=capacity))
            entries = (wrapper.CachePolicyEntryC * len(settings))(*settings)
            policy = wrapper.CachePolicyC(
                struct_size=ctypes.sizeof(wrapper.CachePolicyC), version=1,
                entry_count=len(entries), entries=entries)
            assert runtime.ledger_fixture_policy(state, ctypes.byref(policy)) == 0
            assert runtime.ledger_fixture_run(state, initial + 3) == 0
            assert runtime.ledger_fixture_rows(state) == (
                default_rows if capacity is None else 0 if capacity == 0 else initial)
            # The run has read each row once. expectation corrected: without a size 0 reads -> some,
            # because pineforge.h says of it: "The run keeps the newest rows then, and more of them
            # up to this size when readers come back."
            assert 0 < runtime.ledger_fixture_read(state, 0) < (1 << 64) - 1
            if capacity is None:
                # Who goes from page to page of 256 rows once more finds them all from then on.
                for index in range(256, 2048, 256):
                    runtime.ledger_fixture_read(state, index)
                assert runtime.ledger_fixture_read(state, 0) == 0
    finally:
        runtime.ledger_fixture_free(state)


def test_wrapper_helper_projects_intent_without_default_literal(wrapper, runtime):
    state = runtime.ledger_fixture_create()
    try:
        # Both wrapper helpers call the genuine runtime setter. Omission
        # selects the runtime's own default, never a guessed copy of today's
        # default byte value.
        initial = runtime.ledger_fixture_initial_rows()
        default_rows = runtime.ledger_fixture_default_rows()
        assert default_rows != initial
        for capacity in (None, runtime.ledger_fixture_capacity(initial), 0):
            wrapper.apply_ledger_cache_policy(runtime, state, capacity)
            assert runtime.ledger_fixture_run(state, initial + 3) == 0
            assert runtime.ledger_fixture_rows(state) == (
                default_rows if capacity is None else initial if capacity else 0)
        with pytest.raises(Exception) as refused:
            wrapper.apply_ledger_cache_policy(runtime, state, 1)
        assert "value_below_minimum" in str(refused.value)
        assert runtime.strategy_get_last_error_code(state) == b"setting_rejected"
        assert b"value_below_minimum" in runtime.strategy_get_last_error_args(state)
        # Rejection is atomic: the preceding explicit zero remains zero.
        assert runtime.ledger_fixture_run(state, initial + 3) == 0
        assert runtime.ledger_fixture_rows(state) == 0
    finally:
        runtime.ledger_fixture_free(state)


@pytest.mark.parametrize("value", [-1, 1 << 64, True, 1.5, "auto"])
def test_wrapper_does_not_wrap_invalid_bytes(wrapper, runtime, value):
    state = runtime.ledger_fixture_create()
    try:
        with pytest.raises((TypeError, ValueError)):
            wrapper.apply_ledger_cache_policy(runtime, state, value)
    finally:
        runtime.ledger_fixture_free(state)
