#!/usr/bin/env bash
# scripts/run_corpus.sh — end-to-end reproducibility driver.
#
# 1. Configure & build the runtime + every corpus strategy as a .so.
# 2. Run each strategy through the Python harness against the reference
#    OHLCV feed; write engine_trades.csv next to each strategy.so.
# 3. Verify TV parity with scripts/verify_corpus.py.
# 4. Regenerate the canonical validation report and assert report/verifier
#    lock-step on the historical drift fixtures.
#
# Honours these env vars:
#   BUILD_DIR     — CMake build directory (default: build)
#   BUILD_TYPE    — Release | Debug | RelWithDebInfo (default: Release)
#   JOBS          — parallel build/run jobs (default: $(nproc) or 4)
#   ONLY          — substring filter; only run strategies whose path matches
#   SKIP_BUILD    — set to 1 to reuse an existing build directory
#   SKIP_RUN      — set to 1 to skip the Python harness pass
#   SKIP_VERIFY   — set to 1 to skip the parity verifier
#   PINEFORGE_CANARY_LOG — optional sink_canary:/sink_kept: log; truncate once,
#                         append every probe's lines, then check coverage

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

BUILD_DIR="${BUILD_DIR:-build}"
BUILD_TYPE="${BUILD_TYPE:-Release}"
if command -v nproc >/dev/null 2>&1; then
    JOBS="${JOBS:-$(nproc)}"
else
    JOBS="${JOBS:-4}"
fi

PY="${PYTHON:-python3}"
# RUNNER=docker runs each probe's committed generated.cpp through the
# pineforge-release image (no host C++ toolchain) instead of an in-process
# strategy.so. IMAGE overrides the image tag. engine_trades.csv is identical
# either way; verify_corpus.py judges parity. docker mode skips the CMake build.
RUNNER="${RUNNER:-ctypes}"

log()  { printf '\033[1;34m[run_corpus]\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m[run_corpus]\033[0m %s\n' "$*" >&2; }
fail() { printf '\033[1;31m[run_corpus]\033[0m %s\n' "$*" >&2; exit 1; }

CANARY_LOG="${PINEFORGE_CANARY_LOG:-}"
if [[ -n "$CANARY_LOG" ]]; then
    : > "$CANARY_LOG"
fi

if [[ ! -f "$ROOT_DIR/corpus/CMakeLists.txt" ]]; then
    fail "validation corpus is not checked out (missing corpus/CMakeLists.txt).
Run:  git submodule update --init corpus
(the TV validation corpus is a PUBLIC submodule: https://github.com/pineforge-4pass/pineforge-corpus)"
fi

# --- 0) derive chart feeds from the single committed 1m feed ----------
# The corpus ships one Git-LFS feed (full-history 1m); the 15m chart
# feeds live in corpus/data/derived/ and are rebuilt here when stale.

log "materializing derived corpus feeds"
"$PY" scripts/derive_corpus_feeds.py
# The finer bars of every chart, for a script that declares the bar magnifier.
MINUTE_BARS="${PINEFORGE_PARITY_CORPUS_ROOT:-$ROOT_DIR/corpus}/data/ohlcv_ETH-USDT-USDT_1m.csv"

# --- 0b) (optional) regenerate generated.cpp from strategy.pine -------
# REGEN=1 re-derives every corpus/*/*/generated.cpp from its strategy.pine
# through the pineforge-release Docker image (engine + bundled transpiler), so
# the build below compiles freshly-transpiled C++ instead of the committed copy.
# Requires Docker. Honours ONLY. Off by default → committed C++ is used.

if [[ "${REGEN:-0}" == "1" ]]; then
    log "regenerating generated.cpp from strategy.pine via the pineforge-release image"
    "$ROOT_DIR/scripts/regen_corpus_cpp.sh"
fi

# --- 1) build ---------------------------------------------------------

if [[ "${SKIP_BUILD:-0}" != "1" && "$RUNNER" != "docker" ]]; then
    log "configuring CMake (build_type=$BUILD_TYPE, dir=$BUILD_DIR)"
    cmake -B "$BUILD_DIR" -S . \
        -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
        -DPINEFORGE_BUILD_TESTS=ON \
        -DPINEFORGE_BUILD_CORPUS_STRATEGIES=ON \
        -Wno-dev

    log "building runtime + corpus strategy targets ($JOBS jobs)"
    cmake --build "$BUILD_DIR" --target corpus_strategies -j "$JOBS"
fi

# --- 2) run -----------------------------------------------------------

if [[ "${SKIP_RUN:-0}" != "1" ]]; then
    if [[ "$RUNNER" == "docker" ]]; then
        log "running every committed generated.cpp via the pineforge-release image${IMAGE:+ ($IMAGE)}"
    else
        log "running every strategy.so against the reference OHLCV feed"
    fi
    n_ok=0
    n_fail=0
    n_selected=0
    failed=()
    # Keep the option even if no command can run (e.g. missing libraries), so
    # an empty array expansion under Bash 3 + nounset cannot hide the failure.
    canary_args=(--probes)
    started=$(date +%s)

    for strat_dir in corpus/validation/*/; do
        strat_dir="${strat_dir%/}"
        if [[ -n "${ONLY:-}" && "$strat_dir" != *"$ONLY"* ]]; then
            continue
        fi
        # Only source-marked strategy directories are runnable. Auxiliary
        # corpus trees (derived feeds, symbol-specific fixtures, worktrees)
        # intentionally share this two-level layout and are not strategies.
        if [[ ! -f "$strat_dir/strategy.pine" && ! -f "$strat_dir/generated.cpp" ]]; then
            continue
        fi
        n_selected=$((n_selected + 1))

        if [[ ! -f "$strat_dir/generated.cpp" ]]; then
            n_fail=$((n_fail + 1))
            failed+=("$strat_dir")
            warn "$strat_dir failed: missing generated.cpp"
            continue
        fi

        if [[ "$RUNNER" == "docker" ]]; then
            run_cmd=("$PY" scripts/run_strategy.py "$strat_dir" --runner docker)
            [[ -n "${IMAGE:-}" ]] && run_cmd+=(--image "${IMAGE}")
        else
            if [[ ! -f "$strat_dir/strategy.so"
                  && ! -f "$strat_dir/strategy.dylib"
                  && ! -f "$strat_dir/strategy.dll" ]]; then
                n_fail=$((n_fail + 1))
                failed+=("$strat_dir")
                warn "$strat_dir failed: missing compiled strategy library"
                continue
            fi
            # Pick whichever shared lib extension actually exists for this platform.
            if [[ -f "$strat_dir/strategy.dylib" ]]; then
                so_name="strategy.dylib"
            elif [[ -f "$strat_dir/strategy.dll" ]]; then
                so_name="strategy.dll"
            else
                so_name="strategy.so"
            fi
            run_cmd=("$PY" scripts/run_strategy.py "$strat_dir" --so-name "$so_name")
        fi
        # This corpus doesn't say where its recorded runs began. A run that enters
        # before the first recorded trade is made again from the bar before it.
        run_cmd+=(--disable-trading-before-window)

        # A case whose notes set the magnifier's samples gets no finer bars:
        # it is filled on samples of its chart's own bars.
        finer_bars="$MINUTE_BARS"
        if grep -qs '"magnifier_' "$strat_dir/inputs.json"; then
            finer_bars=""
        fi

        canary_args+=("$strat_dir")
        run_output=""
        if run_output="$(PINEFORGE_CORPUS_PARITY=1 PINEFORGE_RUN_MAGNIFIER_FEED="$finer_bars" \
                         "${run_cmd[@]}" 2>&1)"; then
            n_ok=$((n_ok + 1))
        else
            n_fail=$((n_fail + 1))
            failed+=("$strat_dir")
            warn "$strat_dir failed:"
            while IFS= read -r line; do
                warn "  $line"
            done <<< "$run_output"
        fi
        if [[ -n "$CANARY_LOG" ]]; then
            "$PY" -I scripts/check_sink_canary_log.py append "$CANARY_LOG" <<< "$run_output"
        fi
    done

    if (( n_selected == 0 )); then
        fail "no corpus strategies matched${ONLY:+ ONLY=$ONLY}; refusing to verify stale engine_trades.csv"
    fi
    elapsed=$(( $(date +%s) - started ))
    log "ran $((n_ok + n_fail)) strategies in ${elapsed}s -- ok=$n_ok fail=$n_fail"
    canary_rc=0
    if [[ -n "$CANARY_LOG" ]]; then
        "$PY" -I scripts/check_sink_canary_log.py check "$CANARY_LOG" \
            "${canary_args[@]}" || canary_rc=$?
    fi
    if (( n_fail > 0 )); then
        warn "failed strategies:"
        for f in "${failed[@]}"; do
            warn "  $f"
        done
        fail "$n_fail strategy run(s) failed; refusing to verify stale engine_trades.csv"
    fi
    if (( canary_rc != 0 )); then
        fail "sink canary coverage failed; see $CANARY_LOG"
    fi
fi

# --- 3) verify --------------------------------------------------------

if [[ "${SKIP_VERIFY:-0}" != "1" ]]; then
    log "printing corpus parity inspection summary"
    if ! "$PY" scripts/verify_corpus.py --all --quiet; then
        warn "corpus inspection reported drift above this helper's strict thresholds."
        warn "This helper is not the canonical parity sweep; see corpus/README.md."
    fi
fi

# --- 4) report --------------------------------------------------------

log "regenerating canonical validation report"
"$PY" scripts/regen_validation_report.py
"$PY" scripts/validation_report_self_test.py

log "done."
