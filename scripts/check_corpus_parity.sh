#!/usr/bin/env bash
# scripts/check_corpus_parity.sh — the TradingView parity gate, in one command.
#
# No scripts/ci_verify.py profile builds a single corpus strategy
# (PINEFORGE_BUILD_CORPUS_STRATEGIES is OFF in every one), so this is the only
# thing in the repository that re-derives the engine's TradingView parity and
# judges it. It is what .github/workflows/corpus-parity.yml runs.
#
#   1. check the corpus submodule out AT the gitlink this repository records,
#      and refuse to start if a pinned INPUT under validation/ is modified;
#   2. build the runtime and all 312 corpus strategies and re-run every one
#      (scripts/run_corpus.sh);
#   3. byte-identity: every engine_trades.csv must hash to what
#      scripts/corpus_parity_baseline.txt pins, with the first differing rows
#      printed for a probe that moved (scripts/corpus_trades_identity.py);
#   4. tiers: scripts/verify_corpus.py must still print its pinned headline.
#
# The baseline, not the corpus tape, is the byte oracle: pineforge-corpus
# 442d497 re-transpiled every generated.cpp without re-running the tapes, so
# its committed engine_trades.csv are an older harness generation (see
# scripts/corpus_trades_identity.py). The tape is still the locator, and its
# header is still enforced.
#
# --subset — THE HALF A PULL REQUEST CAN WAIT FOR. The whole sweep is ~32 min,
# so it cannot hold a merge (docs/ci.md). With --subset this builds and re-runs
# only the 54 probes scripts/corpus_parity_subset.txt names, in parallel, and
# judges them against the SAME pinned sha256 rows. Measured on a 16-core laptop
# at JOBS=8, corpus 442d497, under sibling load, when the list held its first 30
# probes: derive 2 s (a no-op when the feeds are fresh), build the runtime +
# the 30 strategy .so 68 s from clean,
# run 45 s wall for 80 s of probe CPU, judge <1 s — 94 s end to end over an
# up-to-date build directory, plus the sink-on pass of about the same length
# as the run phase, against 1792 s for the run phase alone in full
# mode. That fits the ~25 min a required check is budgeted for, which is why
# .github/workflows/ci.yml can make it a dependency of the required `build`
# context.
#
# What --subset does NOT prove: the other 258 probes, and the tier headline
# (scripts/verify_corpus.py grades the whole population, so a subset run cannot
# print its line). Both stay with the nightly full sweep. The subset is a
# blocking floor, not a replacement.
#
# Environment:
#   BUILD_DIR        CMake build directory      (default: build-corpus-parity)
#   BUILD_TYPE       CMake build type           (default: Release)
#   JOBS             parallel build/run jobs    (default: nproc, or 4)
#   DIFF_FILES       drifted probes to expand   (default: 5)
#   DIFF_LINES       lines per drifted probe    (default: 20)
#   EXPECTED_VERIFY  the pinned verifier headline
#   SUBSET_FILE      the probe list --subset reads
#                    (default: scripts/corpus_parity_subset.txt)
#   SKIP_BUILD=1     reuse an existing BUILD_DIR (developer loop only)
#   SKIP_RUN=1       judge the trades already on disk (developer loop only)
#   PINEFORGE_SUBSET_SINK=0  skip the default second, sink-on subset pass
#                           (developer loop only; also skipped by SKIP_RUN=1)
#   PINEFORGE_CANARY_LOG  optional sink_canary:/sink_kept: log, checked against
#                        the probes run; full mode delegates to run_corpus.sh
#                        (subset sink-on default: "$BUILD_DIR/sink_canary.log")
#   The sink-on subset keeps the first five probes' sinks in "$BUILD_DIR/sink-kept".
#   A built and run subset then runs test_report_channel_off_identity (Linux only)
#   on the same libraries; SKIP_BUILD=1 or SKIP_RUN=1 skips it.
#
# Exit codes: 0 parity holds, 1 parity drifted, 2 the check could not run.

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

MODE=full
while (( $# > 0 )); do
    case "$1" in
        --subset) MODE=subset ;;
        -h|--help) sed -n '2,63p' "${BASH_SOURCE[0]}"; exit 0 ;;
        *) printf 'check_corpus_parity: unknown argument %s\n' "$1" >&2; exit 2 ;;
    esac
    shift
done

BUILD_DIR="${BUILD_DIR:-build-corpus-parity}"
BUILD_TYPE="${BUILD_TYPE:-Release}"
if command -v nproc >/dev/null 2>&1; then
    JOBS="${JOBS:-$(nproc)}"
else
    JOBS="${JOBS:-4}"
fi
DIFF_FILES="${DIFF_FILES:-5}"
DIFF_LINES="${DIFF_LINES:-20}"
SUBSET_FILE="${SUBSET_FILE:-scripts/corpus_parity_subset.txt}"
PY="${PYTHON:-python3}"

# The parity headline this engine is pinned to; changes require measured evidence.
# expectation corrected: excellent=311, strong=0 -> excellent=303, strong=8,
# because the excellent-only rule requires zero gross unmatched TV + engine
# trades (#836); measured 2026-11-19 on corpus 93d956a2, and all 312 pinned
# strategy trade outputs still match the baseline hashes.
# expectation corrected: excellent=303, strong=8 -> excellent=304, strong=7,
# because tied-rank RCI changed the output of ta-rci-14-zero-cross-01.
# No other strategy output moved; the verifier total anomaly=1 is unchanged.
# expectation corrected: excellent=304, anomaly=1 -> excellent=305, anomaly=0
# (#1212: the parity run declares the symbol's quantity step); it moved the
# trade outputs of 27 strategies, re-recorded in corpus_parity_baseline.txt.
# expectation corrected: excellent=311, strong=1 -> excellent=310, strong=2,
# because corpus c112dcbf re-recorded TradingView trade lists and one more
# strategy now grades strong; all 312 pinned strategy trade outputs still
# match the baseline hashes (moved=0).
# corpus 0a9d7144 re-fetched data/ohlcv_ETH-USDT-USDT_1m.csv from TradingView;
# it moved the trade outputs of 1 strategies, re-recorded in
# corpus_parity_baseline.txt.
# expectation corrected: excellent=310, strong=2 -> excellent=307, strong=5,
# because the verifier now counts a quantity mismatch on a matched trade as
# an unmatched trade, so three strategies grade strong; all 312 pinned
# strategy trade outputs still match the baseline hashes (moved=0).
# expectation corrected: excellent=307, strong=5 -> excellent=308, strong=4,
# because na-deep-history-int-na-01 declares its range start (#1344): only
# its trade output moved (re-recorded in corpus_parity_baseline.txt), and it
# now grades excellent.
# expectation corrected: excellent=308, strong=4 -> excellent=310, strong=2,
# because a stop entry with an explicit quantity that fills into its own side
# after its opposite position was closed keeps its reversal carry (#1435):
# only the trade outputs of order-opposite-entry-close-same-pass-01 and
# pyramid-flip-stop-pyramiding-2-01 moved (re-recorded in
# corpus_parity_baseline.txt).
# expectation corrected: excellent=310, strong=2 -> excellent=311, strong=1,
# because order-stop-entry-cancel-opposite-01 declares its range start in
# corpus e6e71ddf: only its trade output moved (re-recorded in
# corpus_parity_baseline.txt), and one more strategy now grades excellent.
# expectation corrected: excellent=311, strong=1 -> excellent=312, strong=0,
# because chart scripts start at the declared series origin (#1421): only
# the trade output of ta-stochastic-rsi-cross-01 moved (re-recorded in
# corpus_parity_baseline.txt), where the first trade's exit and the second
# trade's reversal entry now fall on TradingView's bar, and it now grades
# excellent.
# scripts/verify_corpus.py prints this line verbatim.
EXPECTED_VERIFY="${EXPECTED_VERIFY:-Verified 312 strategies — excellent=312, strong=0, moderate=0, weak=0, minimal=0, anomaly=0, engine_only=0, missing=0}"

log()  { printf '\033[1;34m[corpus-parity]\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m[corpus-parity]\033[0m %s\n' "$*" >&2; }
fail() { printf '\033[1;31m[corpus-parity]\033[0m %s\n' "$*" >&2; exit 1; }
unrunnable() { printf '\033[1;31m[corpus-parity]\033[0m %s\n' "$*" >&2; exit 2; }

# --- 1) the corpus, at the gitlink this repository records -------------

GITLINK="$(git rev-parse HEAD:corpus 2>/dev/null || true)"
if [[ ! "$GITLINK" =~ ^[0-9a-f]{40}$ ]]; then
    unrunnable "HEAD pins no corpus submodule (git rev-parse HEAD:corpus)"
fi
log "recorded corpus gitlink: $GITLINK"

if [[ ! -f corpus/CMakeLists.txt ]] || [[ "$(git -C corpus rev-parse HEAD)" != "$GITLINK" ]]; then
    log "checking the corpus out at the gitlink"
    git submodule update --init corpus
fi
HAVE="$(git -C corpus rev-parse HEAD)"
if [[ "$HAVE" != "$GITLINK" ]]; then
    unrunnable "corpus is at $HAVE, not at the recorded gitlink $GITLINK"
fi

# The sweep's INPUTS must be the pinned ones: generated.cpp, strategy.pine,
# tv_trades.csv, inputs.json. engine_trades.csv is the sweep's OUTPUT and is
# expected to be modified after any previous run, so it is excluded here and
# judged in step 3. The four files that run_strategy.py writes beside it are
# excluded too. data/ is excluded too: the Git-LFS chart feed is routinely
# stat-dirty in a working checkout.
if [[ "${SKIP_RUN:-0}" != "1" ]]; then
    DIRTY_INPUTS="$(git -C corpus status --porcelain -- validation \
                      | grep -v -E "/engine_trades((_full|_tv_digits|_tv_percent)?\.csv|_tv_figures\.json)$" || true)"
    if [[ -n "$DIRTY_INPUTS" ]]; then
        warn "pinned corpus inputs are modified; the sweep would not measure the pin:"
        printf '%s\n' "$DIRTY_INPUTS" | head -n "$DIFF_LINES" >&2
        unrunnable "restore them first: git -C corpus checkout -- validation"
    fi
fi

# --- 2) build every corpus strategy (or the subset) and re-run them ----

if [[ "$MODE" == full ]]; then
    log "running the corpus sweep (build_dir=$BUILD_DIR, jobs=$JOBS)"
    BUILD_DIR="$BUILD_DIR" JOBS="$JOBS" \
        SKIP_BUILD="${SKIP_BUILD:-0}" SKIP_RUN="${SKIP_RUN:-0}" SKIP_VERIFY=1 \
        ./scripts/run_corpus.sh
else
    if [[ ! -f "$SUBSET_FILE" ]]; then
        unrunnable "no subset list at $SUBSET_FILE"
    fi
    # One corpus-relative probe directory per line, '#' starts a comment. The
    # spelling is checked here and not only by the identity checker: these
    # names become CMake target names and shell words below.
    PROBES=()
    while IFS= read -r line; do
        entry="${line%%#*}"
        entry="$(printf '%s' "$entry" | tr -d '[:space:]')"
        [[ -z "$entry" ]] && continue
        if [[ ! "$entry" =~ ^validation/[A-Za-z0-9][A-Za-z0-9._-]*$ ]]; then
            unrunnable "$SUBSET_FILE names an unusable probe: $entry"
        fi
        if [[ ! -f "corpus/$entry/generated.cpp" ]]; then
            unrunnable "$SUBSET_FILE names $entry, which the corpus does not build"
        fi
        PROBES+=("$entry")
    done < "$SUBSET_FILE"
    if (( ${#PROBES[@]} == 0 )); then
        unrunnable "$SUBSET_FILE names no probe"
    fi
    log "subset parity over ${#PROBES[@]} probes from $SUBSET_FILE (build_dir=$BUILD_DIR, jobs=$JOBS)"

    # The derived 15m chart feeds are rebuilt from the committed 1m Git-LFS
    # feed. Do it ONCE, before anything fans out: a rebuild writes through a
    # temporary and renames, so two probes materializing at the same time race
    # (corpus/CLAUDE.md, "Concurrency"). Fresh, this is a no-op.
    if [[ "${SKIP_RUN:-0}" != "1" ]]; then
        log "materializing derived corpus feeds"
        "$PY" scripts/derive_corpus_feeds.py
    fi

    if [[ "${SKIP_BUILD:-0}" != "1" ]]; then
        # corpus/CMakeLists.txt derives one target per probe directory:
        # validation/<probe> -> strategy_validation_<probe with - as _>.
        TARGETS=()
        for probe in "${PROBES[@]}"; do
            TARGETS+=("strategy_$(printf '%s' "$probe" | tr '/-' '__')")
        done
        # The targets go to CMake as one list and are built as ONE aggregate
        # target (pineforge_corpus_parity_subset in the top-level CMakeLists.txt).
        # Named one by one on the build line, a Makefile generator builds them
        # serially, whatever -j says: 54 libraries took 6 min 53 s of a 9 min 6 s
        # build on a 4-core runner. As the dependencies of one target they build
        # $JOBS at a time. A target the corpus does not define stops CMake here.
        log "configuring CMake (build_type=$BUILD_TYPE, dir=$BUILD_DIR)"
        cmake -B "$BUILD_DIR" -S . \
            -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
            -DPINEFORGE_BUILD_TESTS=ON \
            -DPINEFORGE_BUILD_CORPUS_STRATEGIES=ON \
            "-DPINEFORGE_CORPUS_PARITY_SUBSET_TARGETS=$(IFS=';'; printf '%s' "${TARGETS[*]}")" \
            -Wno-dev
        log "building the runtime + ${#TARGETS[@]} strategy libraries ($JOBS jobs)"
        cmake --build "$BUILD_DIR" -j "$JOBS" --target pineforge_corpus_parity_subset
    fi

    if [[ "${SKIP_RUN:-0}" != "1" ]]; then
        # Which shared-library extension this platform produced.
        SO_NAME=strategy.so
        if [[ -f "corpus/${PROBES[0]}/strategy.dylib" ]]; then
            SO_NAME=strategy.dylib
        elif [[ -f "corpus/${PROBES[0]}/strategy.dll" ]]; then
            SO_NAME=strategy.dll
        fi
        # The finer bars of every chart, for a script that declares the bar magnifier.
        MINUTE_BARS="${PINEFORGE_PARITY_CORPUS_ROOT:-$ROOT_DIR/corpus}/data/ohlcv_ETH-USDT-USDT_1m.csv"
        run_subset_probes() {
            local run_rc=0 started elapsed
            rm -rf "$RUN_LOGS" || return 2
            mkdir -p "$RUN_LOGS" || return 2
            log "re-running the subset ($SO_NAME, $JOBS at a time)"
            started=$(date +%s)
            # The probes write into disjoint directories and share only the
            # read-only feeds, so the run phase parallelises exactly; the full
            # sweep's serial loop is what puts it out of a pull-request budget.
            # One probe per child, passed as $1 -- NOT through xargs -I, whose
            # replacement string is capped at 255 bytes on BSD xargs ("command
            # line cannot be assembled, too long").
            # A case whose notes set the magnifier's samples gets no finer bars.
            # SC2016: the child's body is deliberately unexpanded here — PF_PY,
            # PF_SO, PF_LOGS and PF_FINER are read from its own environment, exported above.
            # shellcheck disable=SC2016
            printf '%s\n' "${PROBES[@]}" \
                | PF_PY="$PY" PF_SO="$SO_NAME" PF_LOGS="$RUN_LOGS" PF_FINER="$MINUTE_BARS" \
                  xargs -P "$JOBS" -n 1 sh -c '
                      probe="$1"
                      log="$PF_LOGS/$(printf %s "$probe" | tr / _).log"
                      if grep -qs "\"magnifier_" "corpus/$probe/inputs.json"; then PF_FINER=""; fi
                      if ! PINEFORGE_CORPUS_PARITY=1 PINEFORGE_RUN_MAGNIFIER_FEED="$PF_FINER" \
                              "$PF_PY" scripts/run_strategy.py "corpus/$probe" \
                              --so-name "$PF_SO" --disable-trading-before-window \
                              > "$log" 2>&1; then
                          printf "FAILED %s\n" "$probe" >&2
                          cat "$log" >&2
                          exit 1
                      fi' corpus-parity-subset || run_rc=$?
            elapsed=$(( $(date +%s) - started ))
            log "ran ${#PROBES[@]} probes in ${elapsed}s"
            return "$run_rc"
        }
        RUN_LOGS="$BUILD_DIR/subset-run-logs"
        PINEFORGE_REPORT_SINK=0 run_subset_probes \
            || unrunnable "a subset probe failed to run; refusing to judge stale trades"
    fi
fi

status=0

# --- 3) byte-identity against the recorded baseline --------------------

log "byte-identity against scripts/corpus_parity_baseline.txt"
identity_rc=0
if [[ "$MODE" == subset ]]; then
    "$PY" scripts/corpus_trades_identity.py --corpus corpus \
        --subset "$SUBSET_FILE" \
        --files "$DIFF_FILES" --lines "$DIFF_LINES" || identity_rc=$?
else
    "$PY" scripts/corpus_trades_identity.py --corpus corpus \
        --files "$DIFF_FILES" --lines "$DIFF_LINES" || identity_rc=$?
fi
if (( identity_rc == 2 )); then
    unrunnable "the byte-identity check could not run"
fi
if (( identity_rc != 0 )); then
    status=1
fi

# --- 4) the verifier headline ------------------------------------------

if [[ "$MODE" == subset ]]; then
    # scripts/verify_corpus.py grades the whole population and prints one
    # headline for it; 30 re-runs cannot produce that line, and grading the
    # 282 stale tapes beside them would judge the corpus's own generation,
    # not this engine. The tier gate stays with the nightly full sweep.
    log "subset mode: the tier headline is the nightly sweep's, not judged here"
else
    log "verifying TradingView parity"
    verify_log="$BUILD_DIR/verify_corpus.log"
    mkdir -p "$BUILD_DIR"
    verify_rc=0
    "$PY" scripts/verify_corpus.py --all --quiet > "$verify_log" 2>&1 || verify_rc=$?
    headline="$(grep -m1 '^Verified ' "$verify_log" || true)"
    printf '%s\n' "$headline"
    if [[ "$headline" != "$EXPECTED_VERIFY" ]]; then
        warn "the verifier headline moved"
        warn "  expected: $EXPECTED_VERIFY"
        warn "  actual:   ${headline:-<no headline; see $verify_log>}"
        tail -n "$DIFF_LINES" "$verify_log" >&2
        status=1
    fi
    if (( verify_rc != 0 )); then
        warn "scripts/verify_corpus.py exited $verify_rc"
        tail -n "$DIFF_LINES" "$verify_log" >&2
        status=1
    fi
fi

if (( status != 0 )); then
    if [[ "$MODE" == subset ]]; then
        fail "TradingView parity DRIFTED on the subset at corpus $GITLINK"
    fi
    fail "TradingView parity DRIFTED at corpus $GITLINK"
fi

# --- 5) subset sink-on proof, only after the sink-off judgement passed --

if [[ "$MODE" == subset ]]; then
    if [[ "${PINEFORGE_SUBSET_SINK:-1}" == "0" ]]; then
        log "sink-on subset: skipped (PINEFORGE_SUBSET_SINK=0)"
    elif [[ "${SKIP_RUN:-0}" == "1" ]]; then
        log "sink-on subset: skipped (SKIP_RUN=1)"
    else
        (
            CANARY_LOG="${PINEFORGE_CANARY_LOG:-$BUILD_DIR/sink_canary.log}"
            KEPT_DIR="$BUILD_DIR/sink-kept"
            mkdir -p "$KEPT_DIR" \
                || unrunnable "could not create the kept sink directory: $KEPT_DIR"
            KEPT_DIR="$(cd "$KEPT_DIR" && pwd)" \
                || unrunnable "could not resolve the kept sink directory"
            KEEP_PROBES=("${PROBES[@]:0:5}")
            KEEP_IDS=""
            for probe in "${KEEP_PROBES[@]}"; do
                # The validated subset spelling forbids whitespace, so the
                # basename is exactly run_strategy.py's _probe_id here.
                KEEP_IDS+="${KEEP_IDS:+,}${probe##*/}"
            done
            : > "$CANARY_LOG" \
                || unrunnable "could not truncate the sink-on canary log: $CANARY_LOG"
            export PINEFORGE_REPORT_SINK=1 PINEFORGE_CANARY_LOG="$CANARY_LOG"
            export PINEFORGE_KEEP_REPORT_SINK="$KEEP_IDS" TMPDIR="$KEPT_DIR"
            RUN_LOGS="$BUILD_DIR/subset-sink-run-logs"
            log "running the sink-on subset with the same strategy libraries"
            run_rc=0
            run_subset_probes || run_rc=$?
            # Collect only after every child finishes: no concurrent append
            # to the shared log, and failed probes keep their lines too.
            probe_logs=()
            for probe in "${PROBES[@]}"; do
                probe_logs+=("$RUN_LOGS/$(printf %s "$probe" | tr / _).log")
            done
            "$PY" -I scripts/check_sink_canary_log.py append "$CANARY_LOG" "${probe_logs[@]}" \
                || unrunnable "could not collect sink-on canaries; see $RUN_LOGS"
            if (( run_rc != 0 )); then
                unrunnable "a sink-on subset probe failed to run; refusing to judge stale trades"
            fi
            log "sink-on byte-identity against scripts/corpus_parity_baseline.txt"
            identity_rc=0
            "$PY" scripts/corpus_trades_identity.py --corpus corpus \
                --subset "$SUBSET_FILE" \
                --files "$DIFF_FILES" --lines "$DIFF_LINES" || identity_rc=$?
            if (( identity_rc == 2 )); then
                unrunnable "the sink-on byte-identity check could not run"
            fi
            if (( identity_rc != 0 )); then
                fail "sink-on subset byte-identity DRIFTED at corpus $GITLINK"
            fi
            "$PY" -I scripts/check_sink_canary_log.py check "$CANARY_LOG" \
                --probes "${PROBES[@]}" --subset-summary \
                || fail "sink canary coverage failed; see $CANARY_LOG"
            "$PY" -I scripts/check_sink_canary_log.py kept "$CANARY_LOG" \
                --directory "$KEPT_DIR" --probes "${KEEP_PROBES[@]}" \
                || fail "kept sink coverage failed; see $CANARY_LOG"
        )
    fi
fi

# --- 6) the report-off identity test, on the subset's own libraries ----

if [[ "$MODE" == subset ]]; then
    if [[ "${SKIP_BUILD:-0}" == "1" || "${SKIP_RUN:-0}" == "1" ]]; then
        log "report-off identity: skipped (SKIP_BUILD=1 or SKIP_RUN=1)"
    elif [[ "$(uname -s)" != "Linux" ]]; then
        log "report-off identity: skipped (the test exists only on Linux)"
    else
        # The test runs the runner of one fixed commit beside this tree's. A
        # shallow checkout does not have that commit, so fetch it alone.
        off_base="$(sed -n 's/^BASE = "\([0-9a-f]\{40\}\)"$/\1/p' \
                      tests/report_channel/test_off_identity.py)"
        [[ -n "$off_base" ]] || unrunnable "the report-off identity test names no base commit"
        if ! git cat-file -e "$off_base^{commit}" 2>/dev/null; then
            [[ "$(git rev-parse --is-shallow-repository)" == "true" ]] \
                || unrunnable "this clone has no commit $off_base"
            log "fetching the report-off reference commit $off_base"
            git fetch --quiet --no-tags --depth 1 origin "$off_base" \
                || unrunnable "could not fetch the report-off reference commit"
        fi
        log "running the report-off identity test"
        cmake --build "$BUILD_DIR" -j "$JOBS" --target report_off_input_strategy \
            || unrunnable "could not build the report-off input strategy"
        off_started=$(date +%s)
        ctest --test-dir "$BUILD_DIR" -R '^test_report_channel_off_identity$' \
            --no-tests=error --output-on-failure \
            || fail "the report-off identity test failed"
        log "report-off identity holds in $(( $(date +%s) - off_started ))s"
    fi
fi

if [[ "$MODE" == subset ]]; then
    log "TradingView parity holds on the ${#PROBES[@]}-probe subset at corpus $GITLINK"
else
    log "TradingView parity holds at corpus $GITLINK"
fi
