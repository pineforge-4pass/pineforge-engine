#!/usr/bin/env python3
"""Shared local/CI verification driver. Stdlib only. Not a command generator.

Profiles: release, debug, sanitizers, native, live-sanitizers, live-tsan, kernel. Default dir build-ci-PROFILE.
Source guards, explicit configure, rebuild, pinned e60/0e/v13/v14/v15/v16 ABI prepare/reuse,
CTest, release-only install+find_package+VERSION smoke, native help / required WebSocket.
Fail fast on configure/build. After a successful build collect independent
CTest and package failures in the same run. Never deletes source, tests, or
build trees; a mismatched ABI base is a refusal to a fresh --build-dir.
"""
from __future__ import annotations

import argparse
from contextlib import contextmanager
from dataclasses import dataclass
from decimal import Decimal
from functools import cached_property
import json
import os
from pathlib import Path
import re
import shlex
import shutil
from statistics import median
import subprocess
import sys
import tempfile
import threading
import time
from typing import Callable, Iterator
from private_fixture_policy import fixture_revision, private_fixtures_overlay
from prepare_settlement_cpp_abi_base import (
    BASE_COMMIT,
    BASE_TREE,
    PROVIDERS,
    read_cache,
    reusable_prepared_base,
)

ROOT = Path(__file__).resolve().parents[1]
PROFILES = ('release', 'debug', 'sanitizers', 'native', 'live-sanitizers', 'live-tsan', 'kernel')
LIVE_ONLY_PROFILES = frozenset(('live-sanitizers', 'live-tsan'))
DEFAULT_JOBS = 4
JOBS_MIN, JOBS_MAX = 1, 64
SCHEMA = 'pineforge-ci-verify/v1'
SANITIZER_FLAG = '-fsanitize=address,undefined'
# Kernel-row floor. The kernel profile registers only the source-free CTest
# rows (tests/CMakeLists.txt drops every test TU whose include closure reaches
# pineforge/source or compat/pine), so a lane whose native pin sits beside an
# adapter twin in one TU silently leaves the kernel-only gate. The floor pins
# the row count the profile is expected to run: adding source-free rows never
# trips it, losing them does, and a run that reports no count fails closed.
# 176 = the 158 rows the profile ran before lane N3, plus the six native halves
# N3 freed (L2 report truth, L4b margin hooks, L5 calc timing, L6 HTF
# subscriptions, L8/L8b price grid, L11a lot excursion) = 164, plus the ten
# example_* rows N4 brought into this profile when it turned
# PINEFORGE_BUILD_EXAMPLES on here, plus N5's test_native_host_hash_extension
# and N6's test_native_margin_fx_roll. N9 and N8 added no source-free TU of
# their own: both extended rows the profile already ran. Raise it when a new
# source-free row lands. --min-tests overrides it for any profile.
# 181 = those 176 rows plus gap wave B's five: N13's test_native_arm_options,
# N7's test_native_auxiliary_feed and test_native_auxiliary_feed_stream (its
# adapter twin is a source-layer TU and stays out), and N11's two source-guard
# rows test_adapter_spec_shadowing / _mutations, which are Python guards over
# the sources and so register in every profile. N10 and N12 added no
# source-free row: N10 re-pointed six trail TUs at a tests-only oracle header
# (they keep running here) and N12's differential is an adapter TU.
# 182 = those 181 plus N18's test_native_open_lots, plus N14's
# test_native_tail_override_seam, minus N14's test_market_admission_causality,
# which left this profile when the admission journal became source-layer state
# (it still runs in every profile that builds the source layer). N15 adds no
# CTest row: its corpus-parity gate is a ci_preflight stage and a CI job.
# 183 = those 182 plus gap lane P2's test_kernel_residuals, the Python guard
# that holds ADR-0001's residual-vocabulary table against libpineforge_kernel.a
# (a source-free row: it reads the archive every profile builds).
# 184 = those 183 plus P5's test_native_limit_fill_through (the market-if-
# touched geometry of Limit{price, fill_through}); P5's closed_trade(i) and
# liquidation-through-the-lots witnesses extend existing source-free TUs.
# 187 = those 184 plus audit lane P6's three example_* rows for the two
# features the adapter never declares: example_native_price_grid_strategy,
# example_native_price_grid_c and example_native_risk_limits_strategy.
# 189 = those 187 plus P6's two source-guard rows test_native_feature_rulings /
# _mutations, which are Python guards over the sources and so register in
# every profile, as N11's two do.
# 190 = those 189 plus lane P7's test_example_runner, the self-test of the
# runner every example_* row goes through; it registers wherever the examples
# do, so here and in release.
# expectation corrected: 190 -> 189, because lane Q12's floor counts only the
# rows that RAN (ctest_rows below), never a skipped one, and of those 190
# registered rows test_native_live_websocket skips (exit 77) wherever the
# linked libcurl has no WebSocket support -- a system libcurl; the native CI
# lane builds its own and refuses the skip -- so 189 run. A host whose
# libcurl has it runs 190.
# 193 = those 189 plus the four rows the R5 documentation wave registers in
# every profile that builds the examples: L14-A's two guard suites
# (test_doc_anchors, test_doc_lint) and L14-B's two example hosts
# (example_native_auxiliary_feed_strategy, example_native_open_lots_strategy).
# 194 registered, 193 run: the WebSocket row still skips on a system libcurl.
# 199 = those 193 plus the six TUs the native follow-up adds
# that this profile builds -- one per lane, measured on the integrated tree,
# not summed from the lanes' own bases:
#   +1 E1  test_native_anchored_trail_absent_arm
#   +1 E3  test_native_margin_fx_clock
#   +1 E4  test_abi_receipt_skips        (registers in every profile)
#   +1 E6  test_e6_entry_bar_mask_declaration
#   +1 E10 test_e10_dead_path_prefix
#   +1 E14 test_native_trail_best_seed
# Lanes E5 and E9 add a row each as well (test_offset_trail_quantized_arm,
# test_trail_activation_tick_reach), but both TUs reach the source layer, so
# they register in release only -- see RELEASE_MIN_TESTS. E2, E7, E8, E11,
# E12, E13 and E15 add no row: every one of their witnesses is a scenario
# inside a TU that already existed.
# 200 registered, 199 run: the WebSocket row still skips on a system libcurl.
# 202 run = those 199 plus the three TUs of the adapter follow-up,
# that this profile builds -- measured on the integrated tree, not
# summed from the lanes' own bases:
#   +1 E16 test_native_trail_stop_ladder
#   +1 E23 test_native_continuation_portable
#   +1 E24 test_native_continuation_digest_tail
# All three are source-free: each drives NativeStrategyHost alone, so the
# include-closure filter above keeps them. Lanes E19 and E25 add a row each
# (test_e19_excursion_path_order, test_session_islastbar_aggregation), but both
# TUs reach the source layer, so they register in release only -- see
# RELEASE_MIN_TESTS. E17 adds nothing: it ruled the engine not guilty and has
# no commit. E18, E20, E21 and E22 add no row either: every one of their
# witnesses is a scenario inside a TU that already existed.
# 203 registered, 202 run: the WebSocket row still skips on a system libcurl.
# The subsequent adapter changes leave this profile alone: one change updates
# src/source/pine_strategy_host.cpp and adds its checks to the TU lane E25
# already registered, and E27's witness includes pineforge/source/, so it
# registers in release only -- see RELEASE_MIN_TESTS. Still 203 registered,
# 202 run, recounted on the integrated tree.
# 213 run = those 202 plus the eleven TUs of the runtime and portability update that this
# profile builds -- measured on the integrated tree (ctest -N), not summed
# from the lanes' own bases:
#   +3 F12 example_native_fee_reserve_strategy, example_native_fx_roll_strategy,
#          example_native_broker_hash_strategy
#   +3 F6  test_f6_dead_kernel_members, test_timeframe_trace_switch_once,
#          test_removed_public_spellings (renamed by lane REL10)
#   +1 F3  test_native_bare_host_contracts
#   +1 F4  test_native_c_api_c99
#   +1 F5  test_native_session_day_facts
#   +1 F14 test_native_session_boundaries
#   +1 F2  test_pine_to_native_worked
# All eleven are source-free. Lanes F1, F5 and F9 add a release-only row each
# (their TUs reach the source layer -- see RELEASE_MIN_TESTS); F7 and F10 add
# no row. 214 registered, 213 run: the WebSocket row still skips on a system
# libcurl.
# 229 run = those 213 plus the sixteen TUs of the first performance update
# that this profile builds -- measured on the integrated tree (ctest -N), not
# summed from the lanes' own bases:
#   +1 P1    test_native_continuation_view
#   +3 P23   test_native_projection_witness, test_native_projection_compare,
#            test_native_callback_caches
#   +1 P4    test_native_command_history_read
#   +3 K3    test_native_match_rescan_scaling, test_native_match_row_reuse,
#            and one row since moved out of the public tree
#   +2 K24   test_native_intrabar_lower_lookup, test_native_batch_log_presize
#   +3 K1    test_native_calendar_hash_witness, test_native_calendar_memo,
#            test_native_calendar_memo_cost
#   +3 P5611 test_utc_month_key_arithmetic, test_local_time_fields,
#            test_local_time_lock_free_hit
# All sixteen are source-free. Lanes P1, P23, P4 and P5611 add five
# release-only rows between them (their TUs reach the source layer -- see
# RELEASE_MIN_TESTS). 230 registered, 229 run: the WebSocket row still skips
# on a system libcurl.
# 237 run = those 229 plus the eight TUs of the second performance update
# that this profile builds -- measured on the integrated tree (ctest -N), not
# summed from the lanes' own bases:
#   +5 L1 test_native_host_reads, test_native_lean_path,
#         test_native_intrabar_scratch, test_native_lookup_memos,
#         test_native_point_checks
#   +3 L5 test_native_match_band_witness, test_native_match_allocations,
#         test_native_match_band_precheck
# All eight are source-free. Lane L5 adds one release-only row and lane L4
# three (their TUs reach the source layer -- see RELEASE_MIN_TESTS). 238
# registered, 237 run: the WebSocket row still skips on a system libcurl.
# 242 run = those 237 plus the five source-free TUs of the technical-analysis update (the TA
# inputs TradingView has and the KC middle band on bar 0):
#   +5 TA1 test_ta_anchored_vwap, test_ta_alma_floor, test_ta_kc_basis,
#          test_ta_kc_range, test_ta_pivot_point_levels
# 243 registered, 242 run.
# 245 run = those 242 plus the three TUs of the hash, cohort and lookup-index update
# that this profile builds -- measured on the integrated tree (ctest -N), not
# summed from the lanes' own bases:
#   +1 V19-A    test_native_state_continuation
#   +1 K-COHORT test_native_cohort_sliced_close
#   +1 PERF-P7  test_native_definition_index
# All three are source-free. PERF-P7 adds four release-only rows (their TUs
# reach the source layer -- see RELEASE_MIN_TESTS); FPC adds no row. 246
# registered, 245 run: the WebSocket row still skips on a system libcurl.
# 249 run = those 245 plus the four TUs of the receipt and settlement update -- measured
# on the integrated tree (ctest -N), not summed from the lanes' own bases:
#   +2 V19-B   test_native_journal_window, test_native_event_retention
#   +2 PERF-L2 test_native_fused_settlement,
#              test_native_fused_settlement_allocations
# All four are source-free, so they register in release too. The receipt and settlement update retires no
# row: test_native_definition_index stays, re-targeted at the core's chain
# index. 250 registered, 249 run: the WebSocket row still skips on a system
# libcurl.
# 257 run = those 249 plus the eight TUs of the direct-command and hook update -- measured on
# the integrated tree (ctest -N), not summed from the lanes' own bases:
#   +2 L3   test_native_direct_mutation_allocations
#           and one row since removed
#   +6 D2-A test_native_command_after, test_native_quiet_point,
#           test_magnifier_ordered_sampler, test_magnifier_endpoints4,
#           test_native_bar_open_hook, test_native_precommit_hook
# All eight are source-free, so they register in release too; LAYOUT1 adds
# no row. 258 registered, 257 run: the WebSocket row still skips on a system
# libcurl.
# 262 run = those 257 plus the five source-free TUs for runtime context and handle-stable replacement,
# measured on the integrated tree (ctest -N), not summed from the
# lanes' own bases:
#   +1 D2-D  test_utc_month_memo
#   +3 D2-C  test_native_runtime_ambient, test_native_in_place_reads,
#            test_native_settlement_carry
#   +1 V19-D test_native_handle_stable_replace
# All five register in release too; the lanes' other rows reach the source
# layer (see RELEASE_MIN_TESTS). 263 registered, 262 run: the WebSocket row
# still skips on a system libcurl.
# 271 run = those 262 plus the nine source-free TUs for close quantities, adapter rules and gates,
# measured on the integrated tree (ctest -N),
# not summed from the lanes' own bases:
#   +1 K-ULP2    test_native_partial_close_split
#   +1 K-ULP3    test_native_exact_sum_close
#   +2 B-ENGINE  test_native_crossing_transact, test_str_number_format
#   +2 B-ADAPTER test_native_script_bucket_completions,
#                test_native_current_execution_rate
#   +3 B-GATES   test_benchmark_harness, test_benchmark_provenance,
#                test_docs_doxygen_retry
# All nine register in release too; the adapter's other four rows and the simultaneous
# dual-entry witness reach the source layer (see RELEASE_MIN_TESTS), and
# B-C-SURFACE and B-DOCS add no row. 272 registered, 271 run: the WebSocket
# row still skips on a system libcurl.
# 277 run = those 271 plus the six source-free TUs of the public C surface update --
# measured on the integrated tree (ctest -N), not summed from the lanes' own
# bases:
#   +1 C-SURFACE-1 test_native_c_api_int23_header (the INT23 frozen-header
#                  decision-tail witness)
#   +1 KERNEL-EDGE test_native_kernel_edge
#   +2 K-ULP4      test_native_unrepresentable_refusal,
#                  test_native_quantity_tolerance
#   +1 K-ULP5      test_native_group_absorption
#   +1 DOC-TRUTH-4 test_native_engine_complete_host (the guide's Complete host,
#                  extracted from the page and run)
# All six register in release too; RATIO-HARDEN, V19-FIX and K-IDX add no row.
# 278 registered, 277 run: the WebSocket row still skips on a system libcurl.
# 286 run = those 277 plus the nine source-free rows of the source parity update,
# counted with ctest -N on the integrated tree:
#   +1 H-MEASURE    test_native_acid_composite (the G1 acid composite, C++
#                   and C)
#   +3 H-DOCGATES   test_doc_reverts and test_kernel_seam_rows (the two gates'
#                   self-tests, Python rows every profile registers) and
#                   test_native_runtime_ambient_lifo (the runtime blocks' LIFO
#                   death row)
#   +1 K-OCA-KEEP   test_native_group_keep_handle
#   +1 PAR-ORDERS-2 test_native_current_cohort_refusal
#   +1 PAR-MARGIN   test_native_margin_intrabar_samples
#   +1 PAR-MARGIN-2 test_native_margin_post_fill_path
#   +1 PERF-KEDGE   test_native_session_day_utc (session-day facts on a UTC
#                   calendar without a calendar interval per bar)
# REL10 renames F6's row (test_deprecated_public_spellings ->
# test_removed_public_spellings); PAR-ORDERS and CI-FLAKE add no row. All
# nine register in release too. 287 registered, 286 run: the WebSocket row
# still skips on a system libcurl.
# 289 run = those 286 plus fill recalculation update's three source-free rows, counted with ctest
# -N on the integrated tree:
#   +1 PERF-ZONED   test_native_session_day_zoned (session-day facts on a
#                   certified cycle of an exchange zone without a calendar
#                   interval per bar: certificates at real transitions, the
#                   POSIX twin's facts at every decision point, the cost
#                   pinned)
#   +1 MAG-INTRABAR test_native_intrabar_turning_points (a retained lower bar
#                   walked through its four turning points; one print, once)
#   +1 K-DRAWSNAP   test_drawing_checkpoint (drawing arenas share records
#                   between checkpoint copies: the differential against the
#                   previous arena, the cost pins)
# All three register in release too. 290 registered, 289 run: the WebSocket
# row still skips on a system libcurl.
# 291 run = those 289 plus lane XSYM-D's two source-free rows, counted with
# ctest -N on the lane's tree:
#   +1 test_native_instrument_feed (another symbol's bars merged by interval:
#      a foreign session, a daily close seen a day late, weekend carry and its
#      clearing, a lower-timeframe feed under lookahead, history before the
#      first input, the raw label partition)
#   +1 test_run_strategy_requests (the harness's probe request data: the
#      manifest, the sha256 pins, the refusals by name)
# Both register in release too. 292 registered, 291 run: the WebSocket row
# still skips on a system libcurl.
# 293 run = those 291 plus lane K-SESSION-WINDOWS' two source-free rows,
# counted with ctest -N on the rebased tree (kernel profile, 294 registered):
#   +2 F6, F1 two rows since moved out of the public tree
# Both register in release too. 294 registered, 293 run: the WebSocket row
# still skips on a system libcurl.
# 295 run = those 293 plus lane RUN-HARNESS's two source-free harness suites,
# counted with ctest -N on the integrated tree (kernel profile, 296 registered):
#   +1 test_run_strategy_magnifier (a script declaring use_bar_magnifier = true
#      runs magnified over the runner-named finer feed)
#   +1 test_run_strategy_mincontract (the lane template's quantity step
#      supplies syminfo.mincontract when the probe does not declare it)
# Both register in release too. 296 registered, 295 run: the WebSocket row
# still skips on a system libcurl.
# 296 run = those 295 plus lane W11-ENG-TIME-COLOR's source-free row, counted
# with ctest -N on order and timing update's integrated tree (kernel profile, 297 registered):
#   +1 test_color_tapes (colours as TradingView reads them back)
# It registers in release too. 297 registered, 296 run: the WebSocket row
# still skips on a system libcurl.
# 298 run = those 296 plus lane W15-KERNEL-CAL's two source-free rows:
#   +1 test_calendar_bucket_closes_once (a D/W/M bucket completes once, on
#      its period's last input bar: NSE's weekend sessions)
#   +1 test_intraday_grid_late_day_open (a late-opening day's intraday grid
#      starts at the daily feed's stamp: NSE's Muhurat session)
# Both register in release too. 299 registered, 298 run: the WebSocket row
# still skips on a system libcurl.
# 300 run = those 298 plus lane XAU-CAL's two source-free rows:
#   +1 test_native_day_labels (a daily bar the installed daily feed dates is
#      labelled by its stamp: OANDA's 17:00 ET break stamps)
#   +1 test_symbol_calendar (TradingView's symbol calendar as a run input: the
#      tape converter, the loader, the harness's syminfo-metadata transport)
# Both register in release too. 300 registered, 299 run after parser removal: the WebSocket row
# still skips on a system libcurl. Lane SM-E1's rows follow EXCLUDED_REGISTERED_MIN below.
# KERNEL_MIN_TESTS itself is defined with RELEASE_MIN_TESTS below, both derived from
# PRIVATE_FIXTURE_PROFILE_FLOORS (the one place the numbers live).
# Release-row floor, the same gate for the default profile. Before lane P7
# only the kernel profile had one, so a row that left release alone (a
# source-bound TU dropped from TEST_SOURCES, a deleted twin or ABI row) left a
# smaller green run. 546 = the 545 rows release registered at b8e7976e plus
# P7's test_example_runner. The debug and sanitizers profiles register a
# subset of these rows (the same CMake without the examples), so a row they
# share cannot vanish unnoticed either. Raise it when a row lands in release;
# --min-tests overrides it.
# 553 = those 546 plus the release rows of the gap lanes integrated before P7:
# P2's test_kernel_residuals, P5's test_native_limit_fill_through, and P6's
# three example_* rows and two test_native_feature_rulings guard rows.
# Lane Q12 recounted it on the rows that ran, and it stays 553: under
# ci_verify no release row skips -- the four receipt-gated rows run with
# --require-receipts, which fails rather than skips, and the WebSocket row is
# a live-runner row this profile does not build.
# 554 = those 553 plus gap lane Q6's test_adapter_range_end_relower: its TU
# includes pineforge/source/, so it registers in release only and the kernel
# floor does not move.
# 558 = those 554 plus the same four documentation-wave rows: the two guard
# suites register wherever the tests do, the two example hosts wherever
# PINEFORGE_BUILD_EXAMPLES is ON. No release row skips, so 558 registered is
# 558 run.
# 566 = those 558 plus the eight TUs of the native follow-up:
# the six KERNEL_MIN_TESTS lists above, which register here too, plus the two
# source-bound ones the kernel profile does not build:
#   +1 E5  test_offset_trail_quantized_arm
#   +1 E9  test_trail_activation_tick_reach
# No release row skips, so 566 registered is 566 run.
# 571 = those 566 plus the five TUs of the adapter follow-up:
# the three KERNEL_MIN_TESTS lists above, which register here too, plus the two
# source-bound ones the kernel profile does not build:
#   +1 E19 test_e19_excursion_path_order
#   +1 E25 test_session_islastbar_aggregation
# No release row skips, so 571 registered is 571 run.
# 572 = those 571 plus the one TU of the subsequent adapter changes (runtime follow-up):
#   +1 E27 test_pooc_fill_stamp_aggregation
# Its TU reaches the source layer, so it registers in release only and the
# kernel floor does not move. Lane E26 adds no row: its witnesses are
# scenarios inside test_session_islastbar_aggregation, which lane E25
# already registered. No release row skips, so 572 registered is 572 run.
# 586 = those 572 plus the fourteen TUs of the runtime and portability update: the eleven
# KERNEL_MIN_TESTS lists above, which register here too, plus the three
# source-bound ones the kernel profile does not build:
#   +1 F1  test_aggregated_path_regressions
#   +1 F5  test_session_day_facts_adapter
#   +1 F9  test_adapter_recording_hash_witness
# No release row skips, so 586 registered is 586 run.
# 607 = those 586 plus the twenty-one TUs of the first performance update:
# the sixteen KERNEL_MIN_TESTS lists above, which register here too, plus the
# five source-bound ones the kernel profile does not build:
#   +1 P1    test_adapter_continuation_view
#   +1 P23   test_adapter_host_view_memo
#   +1 P4    a row since moved out of the public tree
#   +2 P5611 test_chart_day_key_arithmetic, test_aggregates_input_bars_literals
# No release row skips, so 607 registered is 607 run.
# 619 = those 607 plus the twelve rows of the second performance update: the
# eight KERNEL_MIN_TESTS lists above, which register here too, plus the four
# source-bound ones the kernel profile does not build:
#   +1 L5 test_adapter_command_allocations
#   +3 L4 test_adapter_quiet_bar, test_adapter_quiet_bar_probe,
#         test_adapter_quiet_bar_differential
# No release row skips, so 619 registered is 619 run.
# 624 = those 619 plus the five TA1 rows KERNEL_MIN_TESTS lists above, which
# register here too. No release row skips, so 624 registered is 624 run.
# 631 = those 624 plus the seven rows of hash and cohort update: the three KERNEL_MIN_TESTS
# lists above, which register here too, plus the four source-bound ones the
# kernel profile does not build:
#   +4 PERF-P7 test_adapter_lookup_index_witness, test_adapter_purge_index,
#              test_adapter_exit_leg_index, test_adapter_lookup_index_scaling
# No release row skips, so 631 registered is 631 run.
# 635 = those 631 plus the four receipt and settlement update rows KERNEL_MIN_TESTS lists above, which
# register here too; neither lane adds a release-only row. No release row
# skips, so 635 registered is 635 run.
# 637 = those 635 plus the adapter retirement update's two rows, counted with ctest -N on the
# integrated tree; their TUs reach the source layer, so they register in
# release only and the kernel floor does not move (CORPUS2 adds no row):
#   +2 V19-E test_adapter_live_state_equivalence, test_adapter_live_state_scaling
# No release row skips, so 637 registered is 637 run.
# 645 = those 637 plus the eight direct-command and hook update rows KERNEL_MIN_TESTS lists above,
# which register here too, counted with ctest -N on the integrated tree;
# neither L3 nor D2-A adds a release-only row and LAYOUT1 adds no row. No
# release row skips, so 645 registered is 645 run.
# 658 = those 645 plus the five runtime context update rows KERNEL_MIN_TESTS lists above, which
# register here too, and eight source-bound rows the kernel profile does not
# build, counted with ctest -N on the integrated tree:
#   +2 D2-D  test_chart_day_memo, test_publication_witness
#   +3 D2-C  test_adapter_runtime_ambient, test_adapter_in_place_reads,
#            test_adapter_settlement_carry
#   +3 V19-D test_adapter_reissue_binding, test_bracket_roster_parking,
#            test_adapter_margin_revival_erasure
# No release row skips, so 658 registered is 658 run.
# 672 = those 658 plus the nine close-quantity and adapter update rows KERNEL_MIN_TESTS lists above, which
# register here too, and five source-bound rows the kernel profile does not
# build, counted with ctest -N on the integrated tree:
#   +4 B-ADAPTER test_adapter_fill_qty_probe,
#                test_adapter_typed_entry_admission,
#                test_adapter_range_end_fx,
#                a row since moved out of the public tree
#   +1 close-quantity and adapter update     test_adapter_dual_entry_tie (the ruling on typed entry admission's
#                finding 1)
# B-C-SURFACE's witnesses are rows inside test_native_c_api.
# 678 = those 672 plus the six public C surface update rows KERNEL_MIN_TESTS lists
# above -- C-SURFACE-1 +1, KERNEL-EDGE +1, K-ULP4 +2, K-ULP5 +1, DOC-TRUTH-4 +1
# -- which register here too, counted with ctest -N on the integrated tree; no
# wave-G lane adds a source-bound row (the K-ULP4 and K-ULP5 C checks and
# V19-FIX's scaling rows are rows inside existing TUs). No release row skips,
# so 678 registered is 678 run.
# 702 = those 678 plus the source parity update's twenty-four, counted with ctest -N on
# the integrated tree: the nine KERNEL_MIN_TESTS lists above, which register
# here too, H-MEASURE's eleven source-bound rows the kernel profile does not
# build (adapter-retention coverage) and current-execution order checks' three tape rows:
#   +1 G2-09/-10/-12/-13, E20 f1  test_adapter_margin_schedule_differential
#   +3 G2-15, G2-18, E5/E14       test_pyramiding_count_differential,
#                                 test_zero_trail_sibling_stop,
#                                 test_pending_entry_trail_tapes
#   +4 G2-22, G2-21, G2-32, G2-36 test_e19_excursion_tape,
#                                 test_short_seed_report_swap,
#                                 test_pine_dust_sweep_paired,
#                                 a row since moved out of the public tree
#   +3 F1(e), F1 magnified, G2-23 test_aggregated_entry_bar_index_tape,
#                                 test_magnified_aggregated_tape,
#                                 test_adapter_security_route_conditions
#   +3 PAR-ORDERS-2 items 1-3     test_flat_coof_exit_tapes,
#                                 test_second_extreme_order_tapes,
#                                 test_pooc_reversing_stop_tapes
#   +1 PAR-CASHFEE                a row since moved out of the public tree
# PAR-MARGIN's own count also held the margin differential, which that lane
# had cherry-picked for its pins; it counts once, as H-MEASURE's. No release
# row skips, so 702 registered is 702 run.
# 703 = those 702 plus source parity update round 2's source-bound tape row,
# test_pooc_stop_reentry_bracket_tapes (the gate sweep's lost re-entry
# bracket); 703 registered is 703 run.
# 716 = those 703 plus fill recalculation update's thirteen, counted with ctest -N on the
# integrated tree: the three KERNEL_MIN_TESTS rows above, which register here
# too, and ten source-bound rows the kernel profile does not build:
#   +1 K-RUNERR     test_security_finer_than_feed (a request.security finer
#                   than every supplied feed reads na)
#   +1 TV-DEFAULTS  test_tv_strategy_defaults (TradingView's Pine v6
#                   strategy() defaults, replayed under the configuration the
#                   generated constructor declares)
#   +2 MAG-INTRABAR test_magnifier_tradingview_intrabars (the table, the grid
#                   and the ownership of TradingView's intrabars),
#                   test_adapter_magnifier_intrabar_tapes (TradingView's tapes)
#   +1 PAR-ORDERS-3 test_pooc_limit_close_tapes (a process_orders_on_close
#                   limit entry at the close that placed it)
#   +2 K-DRAWSNAP   test_coof_drawing_checkpoint_cost (a drawing
#                   calc_on_order_fills run's checkpoint cost through the Pine
#                   host), test_coof_drawing_rollback_tape (TradingView's
#                   drawing-rollback tape)
#   +3 K-TA-DYNLEN  test_ta_series_length_extremes,
#                   test_ta_series_length_supertrend, test_ta_simple_length
#                   (ta.* with a simple or series length, on TradingView's
#                   tapes)
# No release row skips, so 716 registered is 716 run.
# 720 = those 716 plus lane XSYM-D's four, counted with ctest -N on the lane's
# tree: the two KERNEL_MIN_TESTS rows above, which register here too, and two
# source-bound rows the kernel profile does not build:
#   +1 test_native_instrument_feed_twin (the Pine adapter's request sites of
#      another symbol against the kernel's delivery rule)
#   +1 test_symbol_request_data (the symbol-data C ABI, the recorded series
#      store, the stream refusal)
# 724 = those 720 plus lane K-SESSION-WINDOWS' four, counted with ctest -N on
# the rebased tree: its two KERNEL_MIN_TESTS rows above, which register here
# too, and two source-bound rows:
#   +2 F2, F7 two rows since moved out of the public tree
# No release row skips, so 724 registered is 724 run.
# 748 = those 724 plus the order and margin update's twenty-two source-bound rows and the run harness's
# two kernel-profile rows above, counted with ctest -N on the integrated tree
# (the kernel profile builds none of the twenty-two):
#   +1 TVDEF-DROPS        test_tvdef_drops_tapes
#   +1 W3-ENG-EXIT-ALLOC  test_exit_queue_tapes (W3B-ENG-GRID adds its rows
#                         to this one)
#   +1 W3B-ENG-GRID       test_grid_close_tapes
#   +1 W5-ENG-MARGIN-V6   test_margin_v6_tapes
#   +1 W6-ENG-FILL-ORDER  test_same_point_entries_tapes (W6B-ENG-PAIRS adds
#                         its rows to this one)
#   +1 W8C-SECURITY       test_ltf_lookahead_calling_open_tapes
#   +1 W8D-NOTRADES       test_coof_refill_waypoint_tapes
#   +1 W8E-EXITS          test_ki62_same_id_cover
#   +6 W4-ENG-POOC-SAMEPASS test_pooc_samepass_tapes,
#                         test_global_exit_fill_size_tapes,
#                         test_coof_reissued_exit_tapes,
#                         test_coof_fill_bar_exit_tapes,
#                         test_pooc_margin_call_sizing_tapes,
#                         test_pooc_short_slip_admission_tapes
#   +4 W8A-SIGSTATE-1     test_intraday_loss_open_fill_tape,
#                         test_pyramiding_open_order_tape,
#                         test_pooc_same_pass_close_tape,
#                         test_limit_entry_affordability_tape
#   +2 R1-CONSOLIDATE     test_same_bar_reissue_tapes,
#                         test_open_fill_order_tapes
#   +1 RUN-HARNESS        test_run_harness_window_tapes
#   +1 INT28              test_int28_rule_compositions (two lanes' rules in
#                         one run, on TradingView's tapes)
# No release row skips, so 748 registered is 748 run.
# 751 = those 748 plus admission and margin corrections' three source-bound rows, counted the same
# way (the kernel profile builds none of them):
#   +1 reversal close_all association     test_reversal_close_all_tapes
#   +1 margin residuals                  test_margin_residual_tapes (included with admission and margin corrections)
#   +1 slipped short admission           test_slipped_short_tapes (later admission and opening-fill checks add their rows
#                         to this one)
# No release row skips, so 751 registered is 751 run.
# 752 = those 751 plus admission and margin corrections round 3's source-bound row, counted the same
# way (the kernel profile builds none):
#   +1 fill recalculation security       test_coof_recalc_security_tapes
# No release row skips, so 752 registered is 752 run.
# 759 = those 752 plus order and timing update's seven rows, counted the same way on the
# integrated tree (the kernel profile builds only the first):
#   +1 W11-ENG-TIME-COLOR test_color_tapes
#   +4 W10-DIAG-UNKNOWN   test_coqueued_open_margin_tapes (COQ),
#                         test_intraday_cap_tv_tapes (CAP-ORDER, CAP-ON),
#                         test_pooc_gap_stop_tapes (GAPSTOP),
#                         test_same_open_reversal_tapes (SAMEOPEN-REV)
#   +1 W13-ENG-MARGIN-OPP test_margin_opposite_tapes (CP, CQ, CU, CW)
#   +1 INT29              test_int29_rule_compositions (W10's and W5B's
#                         margin rules at one open, on TradingView's tape)
# No release row skips, so 759 registered is 759 run.
# 761 = those 759 plus the two W15-KERNEL-CAL rows KERNEL_MIN_TESTS lists
# above, which register here too. No release row skips, so 761 registered
# is 761 run.
# 785 = those 761 plus combined fill update's twenty-four source-bound rows, counted with
# ctest -N on the integrated tree (the kernel profile builds none of them):
#   +1 TAIL-A  test_security_multi_day_buckets_tapes (N-day request.security)
#   +1 TAIL-B  test_add_sibling_margin_tapes (AS, AC, LF)
#   +1 TAIL-G  test_foreign_break_stamp_tapes (other symbols' requests on a
#              daily chart stamped in its session's break)
#   +10 TAIL-D test_coof_immediate_close_tapes (M1),
#              test_coof_same_point_exits_tapes (M1e),
#              test_coof_resting_bracket_tapes (M2),
#              test_coof_timeframe_change_tapes (M3),
#              test_exit_fifo_cross_tapes (M6),
#              test_coof_open_limit_tapes (FP17),
#              test_exit_reissue_na_tapes (X1),
#              test_pooc_pair_gross_tapes (H1),
#              test_whole_lot_tie_tapes (JD),
#              test_coof_inflight_cancel_tapes (M7)
#   +1 TAIL-H  test_exit_reservation_tapes (PS, PK)
#   +2 TAIL-E  test_time_bars_back_tapes (M4),
#              test_coof_immediate_close_final_tapes (M5)
#   +7 TAIL-C  test_open_entry_fee_charged (W8E rule A),
#              test_coof_w2_refill_tapes (W2),
#              test_coof_open_newborn_exit_tape (OPEN),
#              test_magnified_coof_refill_tape (MAG),
#              test_pooc_add_close_tape (POOC),
#              test_explicit_market_admission_tapes (ADM),
#              test_nonfinite_entry_qty_tape (INF)
#   +1 INT30   test_int30_rule_compositions (TAIL-B's AS, AC and LF beside
#              TAIL-H's PK, on TradingView's tapes)
# No release row skips, so 785 registered is 785 run.
# 786 = those 785 plus lane TAIL-I's source-bound row, counted with ctest -N
# on the lane's tree (the kernel profile builds none):
#   +1 TAIL-I  test_margin_open_print_tapes (an all-in commissioned and
#              slipped short's calls from the opening print, every point of
#              the path, the follow-up of a call of any size)
# No release row skips, so 786 registered is 786 run.
# 790 = those 786 plus lane XAU-CAL's four rows: the two KERNEL_MIN_TESTS
# lists above and two source-bound ones, counted the same way (the kernel
# profile builds neither):
#   +1 XAU-CAL  test_daily_magnifier_tapes (the bar magnifier on a daily
#               chart, dated by the daily stamps)
#   +1 XAU-CAL  test_symbol_calendar_tapes (the bar after the current one on
#               TradingView's symbol calendar)
# No release row skips, so 790 registered is 790 run.
# 792 = those 790 plus lane FIX-E1E2's two source-bound rows, counted the
# same way (the kernel profile builds neither):
#   +1 FIX-E1E2 test_report_timeframe_ratio (the report's script_tf_ratio
#               and needs_aggregation on every run route)
#   +1 FIX-E1E2 test_aggregated_admission_receipt_tapes (an aggregated
#               chart's admission receipts in their command's bar space)
# No release row skips, so 792 registered is 792 run (SM-E1: below EXCLUDED_REGISTERED_MIN).
# RELEASE_MIN_TESTS itself is defined with KERNEL_MIN_TESTS below, both derived from
# PRIVATE_FIXTURE_PROFILE_FLOORS (the one place the numbers live).
# ADR-0001 ruled-count floors, beside the ctest floors:
# check_kernel_residuals.py counts the rulings
# its vocabulary reads -- 174 identifiers and 45 texts on the lane's tree: the
# 175 counted by the coverage audit, less the bare word `Pine`, and the 3 feed texts plus
# the 42 texts the lane rules by their exact words (6 deprecated-alias texts,
# map.hpp's 4 static_assert texts, the runtime's 32 dotted argument checks).
# A row the vocabulary reads cannot leave silently -- its name turns unruled
# -- unless its name left in the same change; the floor makes that drop an
# edit of this file. A lane that adds rulings raises the floor with them:
# 46 texts once the lane also ruled Eigen's `matrix.cols() ==
# matrix.rows()` assert text, which a debug or sanitizers archive carries.
# 170 identifiers and 40 texts once lane REL10 removed the four deprecated
# spellings for 1.0 (sharpe_tv, sortino_tv, Coof, MagnifierCoof): their names
# and their six deprecation and static_assert texts left the headers, the
# archive and the ADR's residual table together (source parity update pick of 38e8ad1e).
# 193 identifiers and 59 texts with the run-failure codes' three rows: 23
# identifiers (7 code names, 6 argument values, the 9 generated-code helpers
# and the `pine_source` kind) and 19 texts (18 dotted argument values and the
# `line.get_price` function literal), the public run-failure wire vocabulary
# the catalog docker/run_failure_codes.json publishes.
# 57 texts once four rulings left with the strings they named:
#   `line.get_price`: no kernel string carries it any more
#   `line.get_price requires xloc.bar_index`: the message has other words
#   `matrix.add_col on empty matrix: use add_row first`: the message is gone
#   `ta.pivot_point_levels`: only a source comment still names it
# 192 identifiers: `barstate_islast_` belongs to the script's host, not to the kernel.
ADR_RULED_IDENTIFIERS_MIN = 192
# 60: ADR-0001 lists three more ruled texts.
# 64: ADR-0001 lists `matrix.inv`, `matrix.eigenvalues`, `matrix.rank`, `matrix.sort` for their stops.
# Expectation corrected: 64 -> 68, because ADR-0001 also lists `matrix.eigenvectors`, `matrix.mult`, `matrix.diff` and `matrix.sum`.
# 67: `Pine native run counter exhausted` left with the kernel strings it named.
ADR_RULED_TEXTS_MIN = 67
# PR-only registration floors: the complete CTest populations of the three
# excluded profiles at public C surface update, counted with ctest -N on the integrated tree --
# 653/653/662 at 91d65ad6 (close-quantity and adapter update) plus six public C surface rows (frozen C header +1,
# KERNEL-EDGE +1, K-ULP4 +2, K-ULP5 +1, DOC-TRUTH-4 +1) in each; 683/683/692
# at source parity update, each with its twenty-four rows of RELEASE_MIN_TESTS
# (H-MEASURE +12, H-DOCGATES +3, K-OCA-KEEP +1, PAR-ORDERS-2 +4, PAR-MARGIN
# +1, PAR-MARGIN-2 +1, PERF-KEDGE +1, PAR-CASHFEE +1), counted the same way;
# 684/684/693 with source parity update round 2's tape row; 697/697/706 at fill recalculation update, each with
# fill recalculation update's thirteen rows of RELEASE_MIN_TESTS (run-failure diagnostics +1, zoned-session performance +1,
# TV-DEFAULTS +1, MAG-INTRABAR +3, PAR-ORDERS-3 +1, K-DRAWSNAP +3,
# K-TA-DYNLEN +3), counted the same way; 701/701/710 with lane XSYM-D's four
# rows of RELEASE_MIN_TESTS in each, counted the same way; 705/705/714 with
# lane K-SESSION-WINDOWS' four, counted the same way on the rebased tree;
# 729/729/738 at order and margin update, each with its twenty-four rows of RELEASE_MIN_TESTS,
# counted the same way; 732/732/741 at admission and margin corrections, each with its three rows of
# RELEASE_MIN_TESTS, counted the same way; 733/733/742 with admission and margin corrections round
# 3's row of RELEASE_MIN_TESTS, counted the same way; 740/740/749 at order and timing update,
# each with its seven rows of RELEASE_MIN_TESTS, counted the same way;
# 742/742/751 with W15-KERNEL-CAL's two rows, counted the same way;
# 766/766/775 at combined fill update, each with its twenty-four rows of RELEASE_MIN_TESTS,
# counted the same way; 767/767/776 with lane TAIL-I's row of
# RELEASE_MIN_TESTS, counted the same way;
# 771/771/780 with lane XAU-CAL's four rows of RELEASE_MIN_TESTS in each,
# counted the same way; 773/773/782 with lane FIX-E1E2's two rows of
# RELEASE_MIN_TESTS in each, counted the same way.
# An excluded run must still discover at least this many rows before -LE.
EXCLUDED_REGISTERED_MIN = {
    # One ordinary repeated-exit unit adds a source-enabled registration;
    # the kernel-only filter excludes it, so the kernel floor is unchanged.
    # The exit reservation unit adds one more the same way: +1 outside kernel.
    # Original +28 floor increment: verifier 8 + preflight 8 + command-after 8 + report 4.
    # Each is slices + cover - parent; native adds equivalence: 964 + 28 + 8 = 1000.
    # Three public Linux scratch-attribution cases in both fixture worlds.
    # 904/895/1000 + 3 = 907/898/1003; release/kernel 923/365 + 3 = 926/368.
    # expectation corrected: 857/848/953 -> 851/842/947 and Release 876 -> 870,
    # because five table tests and the cursor row leave source builds.
    'debug': 851, 'sanitizers': 842, 'native': 947,
    # D1, run 39221717231 of the PR TSV, historical REGISTERED counts
    # (selected + 29 then; see PINNED_SLOW_TEST_ROWS today): Debug 938 - 876 = 62 and
    # sanitizers 929 - 867 = 62 below their registry; Release and kernel-only
    # ran full there: 957 and 371. Release: 957 - 62 = 895. Kernel: the offset
    # gives 309, 17 below its registry at that vintage (326), so the original bound
    # used 337 (34 below 371); the four public splits then added 28 rows. The lab's
    # ctest -N confirms both; registration floors, not reduced run floors.
    # Basis of the offset: the existing keys count rows registered BEFORE -LE,
    # so a selected count (909, 900) is never compared with a key (876, 867).
    # See docs/ci.md, "PR tier versus MAIN/RELEASE", and COVERAGE-FLOORS.
    'release': 870, 'kernel': 322,
}
# test_native_live_websocket exits 77 wherever the linked libcurl has no
# WebSocket support (a system libcurl); main's kernel floor counted that skip
# as a run -- its number sat exactly one below the registered count for this
# row -- so the ONE named row may skip without failing the floor, overlay or
# not, and without being pinned. Every other unpinned skip stays a loss.
WEBSOCKET_SKIP_ROW = 'test_native_live_websocket'
# Lane SM-E1 (recorded outputs, docs/outputs.md) raises the three floors
# above, its comments kept here so that no line cited by line number moves.
# Counted with ctest -N on the lane's tree:
#   KERNEL_MIN_TESTS 305 run = those 299 plus six source-free rows:
#     +5 test_outputs_recorder, test_outputs_stream_equivalence,
#        test_outputs_truncation, test_outputs_run_reuse,
#        test_outputs_off_identity
#     +1 test_outputs_c_api_c99 (group pf_outputs as strict C99)
#     All six register in release too. 306 registered, 305 run: the
#     WebSocket row still skips on a system libcurl.
#   RELEASE_MIN_TESTS 799 = those 792 plus the six above and one source-bound
#     row the kernel profile does not build:
#     +1 test_run_json_outputs (docker/run_json.py --outputs as a process,
#        over a module that records outputs and a generated one that records
#        none)
#     No release row skips, so 799 registered is 799 run.
#   EXCLUDED_REGISTERED_MIN 780/779/789 = 773/773/782 plus the seven, counted
#     the same way; the sanitizers profile builds no module that loads into
#     the interpreter, so it registers six of them.
# The 1.5.0-rc.1 selected-window backtests add fifteen rows,
# counted with ctest -N, configure only, on 873b25da and on 9f53a56ab: each
# profile configured with the definitions this file gives it, the runner-built
# ones with the pinned curl 8.14.1 install (--curl-dir) and the corpus
# submodule at its gitlink b40aa8ec, which both commits share:
#   +1 test_compile_inventory_pipeline
#   +1 test_request_feed_inventory_admission
#   +1 test_run_execution_observer
#   +1 test_run_json_selected_window
#   +1 test_run_phase_transport
#   +1 test_selected_primary_plan
#   +1 test_selected_production_routes
#   +1 test_selected_quote_seal
#   +1 test_selected_report_view
#   +1 test_selected_retained_count
#   +1 test_selected_window_native_counts
#   +1 test_selected_window_plan_c
#   +1 test_selected_window_plan_python
#   +1 test_selected_window_report_integration
#   +1 test_selected_window_routes
# All fifteen register in release, debug, sanitizers and native; the kernel
# profile registers thirteen, every one but test_selected_quote_seal and
# test_selected_window_routes, which are source-bound. The runner's own CTest
# tree gains none, so its floor is unchanged. The other floors stood below the
# counts registered at 873b25da (kernel 312 run, release 880,
# debug/sanitizers/native 861/852/948), so each is set to its count at
# 9f53a56ab, not summed onto its old value:
#   RELEASE_MIN_TESTS 895 = the 880 rows registered at 873b25da plus the
#     fifteen; no release row skips, so 895 registered is 895 run.
#   KERNEL_MIN_TESTS 325 run = the 313 registered at 873b25da plus the
#     thirteen = 326 registered, less the WebSocket row that still skips on a
#     system libcurl.
#   EXCLUDED_REGISTERED_MIN 876/867/963 = the 861/852/948 registered at
#     873b25da plus the fifteen, counted before -LE (-LE slow selects
#     847/838/934).
# The verifier supplies no stage or per-test deadline (owner rule,
# 2026-10-12); the platform's job envelope is the only hang catcher.
LIVE_SANITIZERS_MIN_TESTS = 21  # 13 - 1 + 8 probe rows + 1 cover row; see docs/ci.md.
# Overlay-aware row floors. The private-fixture campaign splits the tree in
# two: the private-fixture PR removes the private fixture data, and P1-B
# registers each affected ctest row as a SKIP placeholder in
# tests/CMakeLists.txt (LABELS private_fixtures, SKIP_REGULAR_EXPRESSION
# '^SKIP private fixtures not present: ' -- empty output when the fixtures are
# gone). PINEFORGE_PRIVATE_FIXTURES, set and non-empty, means the private
# fixtures are present (Lab's L6 / S-73 overlay copies them into the tree).
#
#   set     the floor is the profile's FULL floor from
#           PRIVATE_FIXTURE_PROFILE_FLOORS and every one of those rows must
#           RUN: with the overlay present a skip means a row left the suite,
#           so ctest-floor (and ctest-private-fixtures) fails on it.
#   unset   the overlay is absent, so the pinned private-fixture rows the
#           profile's overlay-present registry registers SKIP in public CI as
#           placeholders. The floor is that same FULL floor minus the pinned
#           count PRIVATE_FIXTURE_PROFILE_FLOORS states for the profile: a
#           constant, never the skips this run observed and never the `ctest
#           -N` count it listed, so a run that loses a public row -- from the
#           registry or from the ran count -- falls under the floor however
#           its own registration moved.
# An explicit --min-tests value is used verbatim in BOTH modes and is never
# lowered (R2-F8): the keying is on the profile, not on the floor's value.
#
# EXCLUDED_REGISTERED_MIN is a REGISTERED floor, read only on an
# --exclude-label run, and stays out of the overlay rule entirely. `ctest -N`
# lists a placeholder's row in both modes, but the registered population is
# NOT the same with and without the overlay: the campaign's two-world runs
# measured release 902/901, kernel 331/424, debug 883/882 and sanitizers
# 874/875 (overlay present/absent).
#
# The count is pinned from tests/private_fixture_rows.txt (the row list P1-B
# commits alongside the placeholders): that file's own header records the
# count and the same PR 1 manifest (l44/pr1-manifest.tsv, sha256
# 9a2727d455c1b470d515665428e2c6e090a22ac07f87255d1ca9c20d5528bd62) this
# campaign pins -- a later reader takes the count from that header, and the
# pinned names from the file itself, never from a number quoted here (a count
# in this comment went stale once already). The count is NOT the population
# any one profile lowers by: how many pinned rows each profile registers is a
# measured quantity, stated only in PRIVATE_FIXTURE_PROFILE_FLOORS below. The two
# floor constants RELEASE_MIN_TESTS and KERNEL_MIN_TESTS (named here, not by line,
# so a move cannot stale this note) keep their values; the campaign's own
# gate is PRIVATE_FIXTURE_PROFILE_FLOORS below, the one place its numbers
# live. PRIVATE_FIXTURE_ROW_COUNT is the number of rows in tests/private_fixture_rows.txt:
# each row tests/CMakeLists.txt or runner/CMakeLists.txt registers as a pinned SKIP
# placeholder when the private fixtures are absent. A test that leaves the public tree
# whole leaves this count with its rows.
PRIVATE_FIXTURE_ROW_COUNT = 379  # includes the fifteen *_private rows that read their fixture at run time.
PRIVATE_FIXTURE_LABEL = 'private_fixtures'
PRIVATE_FIXTURE_ROWS_FILE = 'tests/private_fixture_rows.txt'
# The literal every private-fixtures placeholder prints before CTest marks it
# SKIP; tests/CMakeLists.txt pins it as each such row's SKIP_REGULAR_EXPRESSION.
PRIVATE_FIXTURE_SKIP_LITERAL = 'SKIP private fixtures not present: '
# THE table: the two private-fixture profiles' row floors, the one place the
# campaign's numbers live. Per profile `full` is that profile's
# overlay-present REGISTERED population -- the RUN floor while the overlay is
# present, where every one of those rows must run -- and `pinned` is how many
# rows of tests/private_fixture_rows.txt that overlay-present registry
# registers; absent the overlay those pinned rows register as SKIP
# placeholders, so the absent floor is `full - pinned`.
#
# Re-measured at 024fdf92c from that head's four lab runs, each run's own
# `ctest`. Release with private fixtures: 910 tests, 0 skipped,
# 4 failed (the harness rows plus test_doc_lint), 300 pinned. Release
# without private fixtures: 910 registered, 610 ran, those 300
# skipped. Kernel with private fixtures: 337 tests, 0 skipped,
# the same four failed, 28 pinned. Kernel without private fixtures:
# 337 registered, 309 ran, those 28 skipped. No row skipped in either overlay
# job, so those four failures are that head's own red rows, not floor losses.
# Both `full` numbers come from the OVERLAY-PRESENT registry only: never from
# the mode's own `ctest -N`, never from a run's observed skips. That is what
# makes an absent run's floor unable to sink with the registry it is meant to
# check. debug, sanitizers, native and the live profiles carry no row floor of
# this kind (their Profile.min_tests is None or LIVE_SANITIZERS_MIN_TESTS) and
# are not keyed by this table. The bound L5 states -- never below `full` minus
# PRIVATE_FIXTURE_ROW_COUNT -- holds by construction: `pinned` is a subset of
# that file's names.
# The two overlay full floors are plain module-level integer literals; the proof kit
# reads each from one line, and the table references the names. Re-measuring a row
# means editing these literals and the `pinned` counts in the table.
# Original +28 floor increment: verifier 8 + preflight 8 + command-after 8 + report 4; 910 + 28 = 938, 337 + 28 = 365.
# Scratch attribution: aggregate stays one row; nine individual cases become twelve (+3).
# expectation corrected: 955/366 -> 872/314, because 24 scripts and 59/28 repeated dispatches leave both fixture worlds.
# expectation corrected: Release 943/307 -> 945/309 for test_entry_runner_explicit and test_entry_runner_all_equity.
# expectation corrected: Release 945 -> 950 -> 952 -> 949 and Kernel 368 -> 365, because five history tick rows and two fallback rows are public, then the documentation revert check's three rows are removed.
# expectation corrected: Release 949 -> 954, because five same-bar history rows are public; Release 954 -> 955 and Kernel 365 -> 366, because one public map row registers in both profiles.
# expectation corrected: 910 -> 904, because six public table rows leave both fixture modes.
# expectation corrected: pinned 309/31 -> 307/29, because two rows that read no private fixture run in public.
# expectation corrected: pinned 307 -> 306 in Release, because the intrabar table runs in public, too.
RELEASE_MIN_TESTS = 904
KERNEL_MIN_TESTS = 326
PRIVATE_FIXTURE_PROFILE_FLOORS = {
    'release': (RELEASE_MIN_TESTS, 306),
    'kernel': (KERNEL_MIN_TESTS, 29),
}

# expectation corrected: 884/575 and 317/286 -> 904/595 and 323/292, because
# the resident map, trade and dormant cost splits each add two public rows to both profiles.
# Scaling (1), cache setup (3), retirement (6) and multi-day periods (4) add 14 public rows to Release only.
# The PR registration minima and runner-only floors remain lower bounds.


def profile_full_floor(name: str) -> 'int | None':
    """The profile's FULL overlay-present run floor, from the one table."""
    entry = PRIVATE_FIXTURE_PROFILE_FLOORS.get(name)
    return None if entry is None else entry[0]


def overlay_aware_floor(profile: 'Profile') -> 'int | None':
    """The profile's RUN floor with the private-fixture overlay taken into account.

    For the profiles in PRIVATE_FIXTURE_PROFILE_FLOORS the overlay-present
    floor is the table's `full` population -- held there too, so a lost public
    row fails with the overlay as well -- and the overlay-absent floor is
    `full` minus the table's `pinned` count, the rows that profile registers
    as SKIP placeholders without the overlay. Both are constants of the
    profile: the floor never moves with this run's registry, its skips or its
    own `ctest -N` count, so a run that loses a public row -- from the
    registry or from the ran count -- falls under it whatever its own
    registration did, and a row that starts skipping is a loss with no margin
    left to absorb it. Every other profile gets its declared Profile.min_tests
    unchanged, or None where it declares none; an explicit --min-tests value
    never reaches this function and is used verbatim (R2-F8).
    """
    entry = PRIVATE_FIXTURE_PROFILE_FLOORS.get(profile.name)
    if entry is None:
        return profile.min_tests
    full, pinned = entry
    if private_fixtures_overlay():
        return full
    return full - min(pinned, PRIVATE_FIXTURE_ROW_COUNT)


# The private leg (#1535): the release profile run WITH the overlay and no
# excluded label runs only what the overlay can make fail. Every other row and
# stage runs in the release run WITHOUT the overlay on the same head, which the
# merge gate requires beside a narrowed private release (the lab's
# release-absent step); its judge refuses the pair unless that run ran every
# row the private run left out.
# The private rows are the label's population: tests/private_fixture_rows.txt,
# which test_pinned_rows_are_exactly_the_labelled_ctest_rows holds equal to
# every LABELS private_fixtures registration. The label itself cannot select
# them here: with the overlay present a guarded row registers its real test,
# and only the overlay-absent placeholder carries the label. The registration
# check and enabled lab measurements also need execution but are not pins.
# The one source guard that reads the overlay: check_native_cpp_versions.py
# authenticates the historical host manifests the overlay carries and, without
# them, skips that half (exit 77). The other guards read public sources only.
OVERLAY_SOURCE_GUARD = 'source-guard-native-versions'
TWO_WORLD_REGISTRATION_ROW = 'test_two_world_registration'
LAB_ONLY_FIXTURE_ROWS = frozenset({'test_requested_bar_grid_private_tapes'})
OVERLAY_EXTRA_ROWS = LAB_ONLY_FIXTURE_ROWS | {TWO_WORLD_REGISTRATION_ROW}
# The overlay also registers rows of its own, through files under tests/lanes.d
# that the public tree doesn't have. The public list can't name them, and no
# run without the overlay has them, so the private leg asks CTest which rows
# came through such a file (overlay_registered_rows) and runs these as well.
# A row that the private files register and that the leg didn't run fails it.


def narrowed_private_release(profile: str, exclude_label: 'str | None') -> bool:
    """Is this the private leg: release with the overlay and no excluded label?"""
    return profile == 'release' and exclude_label is None and private_fixtures_overlay()


def expand_equivalence_test_names(names: set[str] | frozenset[str], source: Path) -> frozenset[str]:
    """Replace the equivalence driver's parent name with its probe rows."""
    import ast

    parent = 'native_live_equivalence_e2e'
    if parent not in names:
        return frozenset(names)
    script = source / 'tests' / (parent + '.py')
    declarations = [node for node in ast.parse(script.read_text()).body
                    if isinstance(node, ast.Assign) and any(
                        isinstance(target, ast.Name) and target.id == 'PROBES'
                        for target in node.targets)]
    if len(declarations) != 1 or not isinstance(declarations[0].value, ast.Dict):
        raise ValueError('the equivalence driver must declare one literal PROBES dictionary')
    probes = [ast.literal_eval(key) for key in declarations[0].value.keys]
    if (not probes or any(not isinstance(probe, str)
                         or not re.fullmatch(r'[a-z0-9]+(?:-[a-z0-9]+)*', probe)
                         for probe in probes) or len(probes) != len(set(probes))):
        raise ValueError('the equivalence driver must declare distinct probe slugs')
    return frozenset(names - {parent}) | frozenset(parent + '_' + probe for probe in probes)


def private_fixture_rows(source: Path, *, expand_equivalence: bool = True) -> 'frozenset[str]':
    """The ctest rows carrying LABELS private_fixtures, from the pinned list.

    tests/CMakeLists.txt gives the label to exactly the rows P1-B lists in
    tests/private_fixture_rows.txt. The equivalence parent pin denotes its
    probe rows; expand_equivalence=False reads the raw pins for the unchanged
    file-count integrity check. Comment lines start with ``//``.
    """
    names = set()
    for line in (source / PRIVATE_FIXTURE_ROWS_FILE).read_text().splitlines():
        name = line.strip()
        if name and not name.startswith('//'):
            names.add(name)
    return (expand_equivalence_test_names(names, source) if expand_equivalence
            else frozenset(names))


def overlay_registered_rows(inventory: bytes, source: Path,
                            tracked: 'frozenset[str]') -> 'frozenset[str]':
    """The CTest rows that a file of the overlay registers.

    CTest's JSON inventory gives for each row the CMake files that its
    registration came through. A row is the overlay's when one of them lies
    under tests/ of this tree and git doesn't track it. A row without an
    origin can't be told from a public one, so such an inventory is refused.
    """
    document = json.loads(inventory)
    graph = document['backtraceGraph']
    root = source.resolve()
    private = set()
    for index, name in enumerate(graph['files']):
        path = root / name
        path = path.parent.resolve() / path.name
        if path.is_relative_to(root / 'tests') and path.relative_to(root).as_posix() not in tracked:
            private.add(index)
    rows = set()
    for test in document['tests']:
        node = test['backtrace']
        while node is not None:
            if graph['nodes'][node]['file'] in private:
                rows.add(test['name'])
                break
            node = graph['nodes'][node].get('parent')
    return frozenset(rows)


# tests/test_scratch_arena_jailed_seals.cpp returns 77 in its non-Linux
# branch; tests/lanes.d/scratch-arena-jailed-seals.cmake registers it on every host.
# No other unpinned platform skip is authorized by this table.
PLATFORM_CONDITIONAL_SKIP_ROWS: dict[str, tuple[Callable[[str], bool], str]] = {
    'test_scratch_arena_jailed_seals': (
        lambda host_platform: host_platform != 'linux',
        'Linux memfd seals are required'),
}


def permitted_exclusion_skips(pinned: frozenset[str], host_platform: str) -> frozenset[str]:
    """Only absent-fixture pins and named skips whose platform predicate holds."""
    return pinned | frozenset(
        name for name, (may_skip, _) in PLATFORM_CONDITIONAL_SKIP_ROWS.items()
        if may_skip(host_platform))


# The existing explicit exclusion is for a companion full preflight.
# expectation corrected: 59 -> 56, because both covers and the fetch lock must still run.
CI_SCRIPT_LABEL = 'ci-script'
PINNED_CI_SCRIPT_TEST_ROWS = frozenset((
    *(f'test_ci_verify_slice_{index}' for index in range(1, 49)),
    *(f'test_ci_preflight_slice_{index}' for index in range(1, 9)),
))

# Static slow-label policy: 95 timing rows + 148 other names = 243.
# Never derive pins from the run's registry.
# Conditional registration may omit pins; every discovered slow name must
# belong to this set. A new slow row requires an explicit policy change.
# The 95 include both CI suites.
# expectation corrected: 63/168 -> 64/169, because the resident map prefix
# joins the direct names. The cover stays outside the slow set.
# expectation corrected: 43 -> 83 loop names, 94 -> 134 slow and 19 -> 59 ci-script,
# because 48 verifier slices replace eight. The direct labels do not change.
# Engine feature rows must never join the ci-script set.
# expectation corrected: 134 -> 164, because 22 loop and eight direct scripts run in Release.
# expectation corrected: 74/179 -> 71/176, because the three slow rows on the roster's
# opening index left together with that index.
# expectation corrected: 105/176 -> 104/175, because the row that compared two forms of
# the order core went with the second form.
# expectation corrected: 72/176 -> 71/175, because test_position_tail_summary_scale ran
# the same program as test_position_tail_scale_out_100k and went.
# expectation corrected: 71/175 -> 70/174, because the second file of closed rows went
# together with test_cache_sweep_position_tail.
# expectation corrected: 104/174 -> 103/173, because the schema check of the log of
# admitted orders went with that log.
# expectation corrected: 70/173 -> 74/177, because two runs of the living memory and two
# batches of many orders join the direct names.
# expectation corrected: 103/177 -> 95/169, because the eight rows of a reader without a
# caller went with it.
# expectation corrected: 97/192 -> 148/243, because 51 markets of the calendar check take
# more than half a minute in Debug.
PINNED_SLOW_TEST_ROWS = frozenset((
    # tests/CMakeLists.txt: the timing list, labelled by its slow loop.
    'test_adapter_live_state_equivalence',
    'test_adapter_live_state_scaling',
    'test_adapter_reissue_binding',
    'test_adapter_spec_shadowing_mutations',
    'test_aggregate_cpp_versions',
    'test_broker_state_hash_coverage_mutations',
    'test_chart_day_memo',
    *(f'test_ci_preflight_slice_{index}' for index in range(1, 9)),
    'test_ci_preflight_slices_cover',
    'test_ci_verify_fetch_lock',
    *(f'test_ci_verify_slice_{index}' for index in range(1, 49)),
    'test_ci_verify_slices_cover',
    'test_cmake_version_source',
    'test_compile_inventory_pipeline',
    'test_docs_doxygen_retry',
    'test_kernel_profile_rows_controls',
    'test_native_include_independence_tooling',
    *(f'test_selected_window_ownership_manifest_controls_shard_{index}of4'
      for index in range(1, 5)),
    # Platform-dependent and separately registered script rows.
    'test_report_channel_contract',
    'test_report_channel_mutation_control',
    'test_report_channel_deadlines',
    'test_parity_jailed_adapter',
    'test_sink_to_json',
    'test_sink_finalize',
    'test_corpus_subset_sink_cr150',
    'test_lanes_cmake_d_controls',
    'test_standing_orders_wall',
    'test_l10recon1_merge_fill_liveness',
    'test_local_time_fields',
    'test_magnifier_endpoints4',
    'test_native_bar_open_hook',
    'test_native_cpp_abi',
    'test_native_cpp_versions',
    'test_native_definition_index',
    'test_native_dormant_book_capacity',
    'test_native_event_retention',
    'test_native_group_absorption',
    'test_native_group_keep_handle',
    'test_native_handle_stable_replace',
    'test_native_host_reads',
    'test_native_lookup_memos',
    'test_native_match_band_precheck',
    'test_native_match_row_reuse',
    'test_native_precommit_hook',
    'test_native_quiet_point',
    'test_native_runtime_ambient',
    'test_native_script_bucket_completions',
    'test_native_settlement_carry',
    # Registered by name in tests/CMakeLists.txt.
    'test_run_json_selected_sink_memory_l9s',
    # Registered by name in tests/CMakeLists.txt (the report-memory bound row).
    'test_report_sink_scratch_curve_resident',
    # tests/lanes.d/source-exit-scratch-io.cmake:10.
    'test_cr257_source_exit_scratch_io_100k',
    # tests/lanes.d/position-tail-spill-and-scale-out.cmake:4,7.
    'test_position_tail_scale_out',
    'test_position_tail_scale_out_100k',
    # tests/lanes.d/arena-bound-formulas-and-runtime.cmake:5.
    'test_arena_bound_runtime',
    # Public report population slices and the related report rows.
    'test_open_report_rows_flat_slice_1',
    'test_open_report_rows_flat_slice_2',
    'test_open_report_rows_flat_slice_3',
    'test_open_report_rows_flat_slice_4',
    'test_open_report_rows_flat_slice_5',
    'test_open_report_rows_flat_slice_6',
    'test_open_report_rows_flat_slice_7',
    'test_open_report_rows_flat_slice_8',
    'test_open_report_rows_retention_flat',
    'test_report_trades_summary_flat',
    # tests/lanes.d/ledger-history-scale.cmake:4,7.
    'test_ledger_history_scale',
    'test_ledger_history_scale_400k',
    # tests/lanes.d/long-run-memory.cmake:4.
    'test_long_run_memory_native', 'test_long_run_memory_script',
    # tests/lanes.d/live-memory.cmake:6,9.
    'test_live_memory_run', 'test_live_memory_heap',
    # runner/CMakeLists.txt: the outputs' two memory cases, and batches of many orders.
    'test_batch_outputs_memory', 'test_batch_outputs_number',
    'test_batch_process_memory_orders_1000', 'test_batch_process_memory_uncounted_orders',
    'test_batch_process_memory_names_10000_1000_500',
    # expectation corrected: 169 -> 188, because the arena corpus row is gone
    # and runner/CMakeLists.txt labels these 20 live rows across build options.
    # expectation corrected: 189 -> 192, because three more rows count a restart's work.
    'test_native_live_checkpoint_measurement',
    'delivery_pending_tail_work', 'ledger_observability_status',
    'report_default_delta_work', 'restart_ratio_work',
    'restart_ledger_work', 'restart_report_work', 'restart_digest_work',
    'ledger_observability_status_concurrent_write', 'native_live_ledger_behavior_e2e',
    *(f'native_live_memory_{case}_{host}' for host in ('native', 'pine')
      for case in ('first_report', 'limit')),
    *(f'native_live_limit_{case}_{host}' for host in ('native', 'pine')
      for case in ('numbers_large', 'bars', 'ticks', 'budget')),
    'native_live_limit_order_events_pine',
    # expectation corrected: 188 -> 189, because runner/CMakeLists.txt labels the row
    # that counts what saving a live run costs.
    'test_native_live_saved_run_cost',
    # tests/lanes.d/tick-list-number.cmake:23.
    'test_tick_list_number_limit_runner', 'test_tick_list_number_limit_harness',
    'test_tick_list_number_closed_runner', 'test_tick_list_number_closed_harness',
    'test_tick_list_number_files_runner', 'test_tick_list_number_files_harness',
    # Native tail and equity curve cache sweeps.
    'test_native_tail_window_sizes',
    'test_cache_sweep_equity_curve',
    'test_cache_sweep_native_tails',
    # tests/lanes.d/cache-sweep-ledger-rows.cmake:4, trade-ledger-cache.cmake:9, ledger-cache-bound.cmake:4, ledger-cache-policy-wrapper.cmake:8.
    'test_cache_sweep_ledger_rows', 'test_trade_ledger_cache_sweep', 'test_run_json_ledger_cache_policy',
    'test_ledger_cache_bound',
    # tests/lanes.d/scratch-store-object-layer.cmake:3.
    'test_o1_store',
    # tests/lanes.d/udt-object-graphs.cmake:6.
    'test_a5u_growth_1m',
    # tests/lanes.d/adapter-spaced-ids-scaling.cmake:5,11 (Release-only timing ratio).
    'test_adapter_spaced_ids_scaling',
    # tests/lanes.d/strings-maps.cmake:6,11,28.
    'test_p2_a5_string_1m',
    'test_p2_a5_map_1m',
    'test_p2_a5_map_prepared_1m',
    # tests/lanes.d/map-capacity.cmake:12-15.
    'test_cr559_map_capacity_resident', 'test_cr559_map_capacity_prefix',
    'test_cr559_map_capacity_resident_slice_1',
    # tests/lanes.d/live-object-limit-policy.cmake and the matching
    # o1-live-limit-policy fence in tests/CMakeLists.txt.
    'test_o1_live_limit_raised',
    'test_o1_live_limit_default_unset',
    'test_o1_live_limit_default_zero',
    # expectation corrected: 92 -> 93 pins, because the finite raised-boundary
    # row joined the then-current group of 50 direct names.
    'test_o1_live_limit_raised_boundary',
    # tests/lanes.d/map-capacity.cmake:47 (its library target is in the
    # tests/CMakeLists.txt fence); measured 5615.44 s in the ended pair proof.
    'test_cr559_map_capacity_cli',
    # tests/lanes.d/array-growth-and-semantics.cmake:5.
    'test_array_growth_1m',
    # tests/lanes.d/report-trade-retirement.cmake and report-trade-reference.cmake:
    # the closed-trade retirement witnesses, the identity row against the frozen
    # reference, the reference corruption row and the sink-consumer row.
    'test_report_sink_trade_comparison',
    'test_report_sink_trade_history',
    'test_report_sink_trade_identity',
    'test_report_sink_trade_legacy',
    'test_report_sink_trade_reference',
    'test_report_sink_trade_residency',
    'test_report_sink_trade_retirement',
    'test_sink_history_consumers',
    # tests/lanes.d/calendar-answers-agree.cmake.
    *(f'test_calendar_answers_agree_{market}{way}'
      for market in ('ahead', 'behind', 'evening', 'moved', 'night', 'weekday_nights')
      for way in ('', '_on_file', '_days_beside', '_all_beside', '_live')),
    *(f'test_calendar_answers_agree_{market}' for market in (
        'night_told_by_file', 'weekday_nights_told_by_file',
        'one', 'one_on_file', 'one_days_beside', 'one_all_beside', 'one_told_by_file',
        'joined', 'joined_on_file', 'joined_told_by_file', 'entries', 'entries_live', 'round', 'round_live',
        'changed', 'friday', 'half', 'late_sunday', 'own_night', 'pause', 'unnamed_entries')),
))


# CTest's closing summary: '100% tests passed out of N' when nothing failed,
# '97% tests passed, 3 tests failed out of N' otherwise. N includes a skipped
# row (counted as passed) and a row CTest could not start (counted as
# failed), but not a disabled one; the lists printed after it tell them apart.
CTEST_ROW_COUNT = re.compile(
    r'% tests passed(?:, (?P<failed>\d+) tests? failed)? out of (?P<total>\d+)')
# A row listed after the summary: '\t182 - name (Skipped)' or '(Disabled)' under 'The
# following tests did not run:'; '\t  6 - name (Not Run)', '(Failed)', '(Timeout)', ...
# under 'The following tests FAILED:'. CTest appends a labelled row's labels ('  slow').
CTEST_LISTED_ROW = re.compile(r'^\s*\d+ - (.+?) \(([^()\n]+)\)(?:[ \t]+[^\s()][^()\n]*)?[ \t]*$', re.MULTILINE)
# A skipped row's own result line: ' 4/10 Test  #3: name .....***Skipped   0.01 sec'.
CTEST_SKIPPED_RESULT = re.compile(r'^\s*\d+/\d+ Test\s+#\d+: .*\*\*\*Skipped\b', re.MULTILINE)
CTEST_LIST_COUNT = re.compile(r'^Total Tests:\s*(\d+)\s*$', re.MULTILINE)
CTEST_LIST_NAME = re.compile(r'^\s*Test\s+#(?P<number>\d+):\s*(?P<name>.+?)\s*$', re.MULTILINE)
# LeakSanitizer is unavailable in Apple's ASan runtime.  Keep the Linux CI
# lane strict, while allowing the local macOS ASan/UBSan profile to execute
# its actual instrumented tests instead of failing during runtime startup.
_ASAN_LEAKS = '0' if sys.platform == 'darwin' else '1'
SANITIZER_RUN_ENV = {
    'ASAN_OPTIONS': f'detect_leaks={_ASAN_LEAKS}:halt_on_error=1:abort_on_error=1',
    'UBSAN_OPTIONS': 'print_stacktrace=1:halt_on_error=1',
}
SOURCE_GUARD_SCRIPTS = (
    ('source-guard-c-abi', ['scripts/check_c_abi_runtime.py']),
    ('source-guard-native-source', ['scripts/test_native_source_guard.py']),
    ('source-guard-broker-hash', ['scripts/check_broker_state_hash_coverage.py']),
    ('source-guard-pending-mirror', ['scripts/gen_pending_order_mirror.py', '--check']),
    ('source-guard-native-versions', ['scripts/check_native_cpp_versions.py']),
    ('source-guard-native-c-surface', ['scripts/check_native_c_api_surface.py']),
    ('source-guard-aggregate-versions', ['scripts/check_aggregate_cpp_versions.py']),
    ('source-guard-adapter-spec-shadowing', ['scripts/check_adapter_spec_shadowing.py']),
    ('source-guard-dangling-comment-names', ['scripts/check_dangling_comment_names.py']),
    # R5 run-failure codes: the catalog against its generated enum and registry,
    # the published catalog of the newest release tag and the uncoded throws;
    # then the catalog's per-release diff, recomputed byte for byte. Both read
    # the newest release tag, so every checkout that runs them fetches history.
    ('source-guard-run-failure-codes', ['scripts/check_run_failure_codes.py']),
    ('source-guard-run-failure-diff', ['scripts/gen_run_failure_catalog_diff.py', '--check']),
    ('source-guard-selected-window-ownership', ['-I', '-B', 'scripts/check_selected_window_ownership.py']),
)
NATIVE_INCLUDE_INDEPENDENCE_PROFILES = frozenset(('release', 'native', 'kernel'))
# The kernel-only archive must name no TradingView vocabulary outside ADR-0001's
# residual table (R5 gap lane P2). The archive exists in every profile and the
# CTest row test_kernel_residuals checks it there too; this stage is the
# kernel profile's own claim, run right after the build so a failing name is
# reported before the suite runs.
KERNEL_RESIDUALS_PROFILES = frozenset(('kernel',))
# The Pine-free hosts under examples/native/ are built, and their example_*
# ctest rows executed, in the two profiles they are written for: the default
# release build and the kernel-only one. Every example links PineForge::kernel.
EXAMPLES_PROFILES = frozenset(('release', 'kernel'))
# A compile's CMake target, read from its object directory as CMake names it
# for every generator: <dir>/CMakeFiles/<target>.dir/<source>.o.
OBJECT_DIR = re.compile(r'(?:^|[/\\])CMakeFiles[/\\]([^/\\]+)\.dir[/\\]')
# The two static archives every profile builds, by CMake target: libpineforge.a
# (the kernel, and the source layer wherever the profile compiles it) and
# libpineforge_kernel.a (the kernel alone). stale-binaries holds each against
# the files its own compiles read.
ARCHIVE_TARGETS = ('pineforge', 'pineforge_kernel')
INCLUDE_DIRECTIVE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*([<"])([^>"\n]+)[>"]', re.MULTILINE)


class ConfigError(Exception):
    """CLI / profile validation; exit status 2."""


SMOKE_STAGES = ('smoke-configure', 'smoke-build', 'smoke-version', 'smoke-version-check')
CTEST_SHARED_STAGES = frozenset(name for name, _ in SOURCE_GUARD_SCRIPTS) | frozenset({
    'native-include-independence', 'kernel-residuals',
    'install', *SMOKE_STAGES, 'native-help', 'require-websocket',
})
CTEST_SHARD_PROFILES = frozenset((
    'release', 'debug', 'sanitizers', 'kernel', 'native', 'live-sanitizers', 'live-tsan',
))
# Pinned to shards.mjs ABSENT_SKIP_STAGES, not a prefix or a moving guard list.
CTEST_ABSENT_SKIP_STAGES = frozenset((
    'source-guard-c-abi', 'source-guard-native-source', 'source-guard-broker-hash',
    'source-guard-pending-mirror', 'source-guard-native-versions', 'source-guard-native-c-surface',
    'source-guard-aggregate-versions', 'source-guard-adapter-spec-shadowing',
    'source-guard-dangling-comment-names', 'source-guard-run-failure-codes',
    'source-guard-run-failure-diff', 'source-guard-selected-window-ownership',
    'abi-base', 'abi-prior', 'abi-v13', 'abi-v14',
    'abi-v15-frozen', 'abi-v16-frozen', 'abi-v18-frozen',
))


@dataclass(frozen=True)
class CTestShard:
    index: int
    count: int

    def __post_init__(self) -> None:
        if (type(self.index) is not int or type(self.count) is not int
                or not 1 <= self.index <= self.count <= 8):
            raise ConfigError('--ctest-shard requires 1 <= I <= N <= 8')


@dataclass(frozen=True)
class CTestShardDiscovery:
    registry: tuple[str, ...]
    selection: tuple[str, ...]
    excluded: tuple[str, ...]
    selected: tuple[str, ...]
    index_file: Path | None


def parse_ctest_shard(value: str) -> CTestShard:
    if not re.fullmatch(r'[1-8]/[1-8]', value):
        raise ConfigError('--ctest-shard must be I/N with 1 <= I <= N <= 8')
    index, count = map(int, value.split('/'))
    return CTestShard(index, count)


def parse_shard_durations(value: str) -> dict[str, Decimal]:
    try:
        lines = Path(value).read_text(encoding='utf-8').splitlines()
    except (OSError, ValueError) as error:
        raise ConfigError(f'--shard-durations: {error}') from error
    if len(lines) < 2 or lines[0] != 'test\tseconds':
        raise ConfigError(f'--shard-durations {value}: expected test<TAB>seconds and data rows')
    durations = {}
    for number, line in enumerate(lines[1:], 2):
        name, _, seconds = line.partition('\t')
        if (not name.strip() or name in durations
                or not re.fullmatch(r'[0-9]+(?:\.[0-9]+)?', seconds)):
            raise ConfigError(f'--shard-durations {value}:{number}: '
                              'expected a unique test name and nonnegative seconds')
        durations[name] = Decimal(seconds)
    return durations


def ctest_registry_numbers(output: bytes) -> dict[str, int]:
    """Read every discovery row without collapsing duplicate names or numbers."""
    matches = list(CTEST_LIST_NAME.finditer(output.decode('utf-8')))
    names = tuple(match.group('name') for match in matches)
    numbers = [int(match.group('number')) for match in matches]
    if (not names or ctest_list_count(output) != len(names)
            or len(set(names)) != len(names) or len(set(numbers)) != len(numbers)):
        raise ValueError('CTest registry is empty, truncated or contains duplicate rows')
    return dict(zip(names, numbers))


def ctest_registry(output: bytes) -> tuple[str, ...]:
    return tuple(ctest_registry_numbers(output))


def ctest_registry_sha256(names: tuple[str, ...] | list[str]) -> str:
    """Hash UTF-8 names sorted lexically, each followed by one LF."""
    from hashlib import sha256
    if not names or len(set(names)) != len(names):
        raise ValueError('CTest registry is empty or contains duplicate rows')
    if any(not isinstance(name, str) or not name or '\n' in name or '\r' in name
           for name in names):
        raise ValueError('CTest registry names must be nonempty single lines')
    return sha256(''.join(name + '\n' for name in sorted(names)).encode('utf-8')).hexdigest()


def ctest_partitions(names: tuple[str, ...] | list[str],
                     count: int) -> tuple[tuple[str, ...], ...]:
    """Assign sorted names by SHA-256(UTF-8 name), big-endian integer modulo N.

    Adding a name never moves an existing name at fixed N. No timing table,
    Python hash seed, host state or discovery order participates.
    """
    from hashlib import sha256
    CTestShard(1, count)
    ctest_registry_sha256(names)
    partitions: list[list[str]] = [[] for _ in range(count)]
    for name in sorted(names):
        shard = int.from_bytes(sha256(name.encode('utf-8')).digest(), 'big') % count
        partitions[shard].append(name)
    if any(not part for part in partitions):
        raise ValueError('CTest shard would select zero rows; use fewer shards')
    return tuple(tuple(part) for part in partitions)


def timed_ctest_partitions(names: tuple[str, ...], count: int,
                           durations: dict[str, Decimal],
                           serial: set[str], jobs: int) -> tuple[tuple[str, ...], ...]:
    """Pack the selected registry by estimated wall time after each placement."""
    fallback = median(durations.values())
    weights = {name: durations.get(name, fallback) for name in names}
    partitions: list[list[str]] = [[] for _ in range(count)]
    # Each load holds the longest parallel row, total parallel work and serial tail.
    loads = [(Decimal(0), Decimal(0), Decimal(0))] * count
    longest_shard = None
    for name in sorted(names, key=lambda n: (-weights[n], n)):
        seconds = weights[name]
        candidates = []
        for i, (longest, parallel, tail) in enumerate(loads):
            if name in serial:
                if i == longest_shard:
                    continue
                tail += seconds
            else:
                longest = max(longest, seconds)
                parallel += seconds
            wall = max(longest, parallel / jobs) + tail
            candidates.append((wall, len(partitions[i]), i, (longest, parallel, tail)))
        _, _, index, load = min(candidates)
        loads[index] = load
        partitions[index].append(name)
        # The first parallel row in weight order wins any tie for longest.
        if count > 1 and longest_shard is None and name not in serial:
            longest_shard = index
    if any(not part for part in partitions):
        raise ValueError('CTest shard would select zero rows; use fewer shards')
    totals = [parallel + tail for _, parallel, tail in loads]
    for index, (part, seconds) in enumerate(zip(partitions, totals), 1):
        print(f'ci_verify: shard {index}/{count}: tests={len(part)} seconds={seconds:.2f}')
    low, high = min(totals), max(totals)
    ratio = (f'{high / low:.3f}' if low else
             f'NOT COMPARED (zero minimum; max={high} min={low})')
    print(f'ci_verify: shard max/min={ratio}', flush=True)
    return tuple(tuple(sorted(part)) for part in partitions)


def ctest_target_output_manifest(build_dir: Path) -> dict[Path, str]:
    """Read actual Makefiles/Ninja link producers, never infer targets from row names.

    TargetDirectories restricts Makefile recipes to this configure, excluding
    nested historical ABI providers and stale targets in reused build trees.
    """
    root = build_dir.resolve()
    directories = root / 'CMakeFiles/TargetDirectories.txt'
    active = {Path(line).resolve() for line in directories.read_text().splitlines() if line}
    manifest: dict[Path, str] = {}

    def register(raw: str, target: str, directory: Path) -> None:
        if not raw or '$' in raw:
            raise ValueError(f'unresolved generated output for {target}: {raw}')
        output = Path(raw)
        output = (output if output.is_absolute() else directory / output).resolve()
        previous = manifest.get(output)
        if previous is not None and previous != target:
            raise ValueError(f'generated output {output} belongs to both {previous} and {target}')
        manifest[output] = target

    ninja = root / 'build.ninja'
    if ninja.is_file():
        text = re.sub(r'\$\r?\n[ \t]*', '', ninja.read_text())
        for edge in re.finditer(
                r'(?m)^build (?P<outputs>(?:\$[^\n]|[^$:\n])+): [^\s:]*_LINKER__[^\s:]+[^\n]*\n'
                r'(?P<bindings>(?:[ \t]+[^\n]*\n|\n)*)', text):
            bindings = edge['bindings']
            directory = re.search(r'(?m)^  OBJECT_DIR = (.+)$', bindings)
            product = re.search(r'(?m)^  TARGET_FILE = (.+)$', bindings)
            if directory is None or product is None:
                raise ValueError('generated Ninja link edge lacks OBJECT_DIR/TARGET_FILE: '
                                 + edge.group(0).splitlines()[0])

            def literal(value: str) -> str:
                def escaped(match: re.Match) -> str:
                    if match[1] not in {'$', ' ', ':'}:
                        raise ValueError(f'unresolved generated Ninja link path: {value}')
                    return match[1]
                return re.sub(r'\$(.|$)', escaped, value)

            object_dir = root / literal(directory[1])
            match = OBJECT_DIR.search(object_dir.as_posix() + '/')
            if match is None or object_dir.resolve() not in active:
                raise ValueError(f'generated Ninja link edge has no active CMake target: {directory[1]}')
            # TARGET_FILE is a shell fragment; declared edge outputs instead
            # use Ninja path escapes, including $ spaces within a path.
            for output in re.findall(r'(?:\$[^\n]|[^ \t$])+|\$', edge['outputs']):
                if output != '|':  # Ninja's implicit-output separator.
                    register(literal(output), match[1], root)
    else:
        for directory in sorted(active):
            link = directory / 'link.txt'
            if not link.is_file():
                continue
            match = OBJECT_DIR.search(directory.as_posix() + '/')
            if match is None:
                raise ValueError(f'generated link recipe has no CMake target: {link}')
            argv = shlex.split(link.read_text())
            outputs = []
            for index, token in enumerate(argv):
                if token == '-o' and index + 1 < len(argv):
                    outputs.append(argv[index + 1])
                elif token.startswith('-o') and len(token) > 2:
                    outputs.append(token[2:])
            # CMake emits ar followed by ranlib on separate lines. The archive
            # operand belongs to this target; object inputs do not.
            for line in link.read_text().splitlines():
                command = shlex.split(line)
                if command and re.fullmatch(
                        r'(?:[\w.-]*-)?(?:ar|ranlib)(?:-[0-9.]+)?', Path(command[0]).name):
                    outputs.extend(value for value in command[1:]
                                   if value.endswith(('.a', '.lib')) and not value.startswith('-'))
            for output in set(outputs):
                register(output, match[1], directory.parent.parent)
    if not manifest:
        raise ValueError('configure has no supported generated link producers (Makefiles/Ninja required)')
    return manifest


def _cmake_bracket_span(text: str, start: int) -> tuple[int, int, int] | None:
    if start >= len(text) or text[start] != '[':
        return None
    cursor = start + 1
    while cursor < len(text) and text[cursor] == '=':
        cursor += 1
    if cursor >= len(text) or text[cursor] != '[':
        return None
    close = ']' + '=' * (cursor - start - 1) + ']'
    content_start = cursor + 1
    content_end = text.find(close, content_start)
    if content_end < 0:
        raise ValueError('unterminated CMake bracket argument')
    if text.startswith('\r\n', content_start):
        content_start += 2
    elif text.startswith('\n', content_start):
        content_start += 1
    return content_start, content_end, content_end + len(close)


def _cmake_comment_end(text: str, start: int) -> int:
    bracket = _cmake_bracket_span(text, start + 1)
    if bracket is not None:
        return bracket[2]
    newline = text.find('\n', start)
    return len(text) if newline < 0 else newline + 1


def _cmake_escape(text: str, start: int, *, quoted: bool = False) -> tuple[str, int]:
    if start + 1 >= len(text):
        raise ValueError('trailing backslash in CMake argument')
    escaped = text[start + 1]
    if escaped == '\r' and start + 2 < len(text) and text[start + 2] == '\n':
        return '', start + 3
    if escaped == '\n':
        return '', start + 2
    if escaped in 'nrt':
        return {'n': '\n', 'r': '\r', 't': '\t'}[escaped], start + 2
    if escaped.isalnum():
        raise ValueError(f'invalid CMake escape \\{escaped}')
    return ('\\;' if quoted and escaped == ';' else escaped), start + 2


def _cmake_arguments(text: str) -> list[str]:
    """Tokenize already-expanded generated CMake arguments without shell evaluation."""
    values = []
    cursor = 0
    while cursor < len(text):
        if text[cursor].isspace():
            cursor += 1
            continue
        if text[cursor] == '#':
            cursor = _cmake_comment_end(text, cursor)
            continue
        if text[cursor] == '"':
            cursor += 1
            value = []
            while cursor < len(text) and text[cursor] != '"':
                if text[cursor] == '\\':
                    escaped, cursor = _cmake_escape(text, cursor, quoted=True)
                    value.append(escaped)
                else:
                    value.append(text[cursor])
                    cursor += 1
            if cursor >= len(text):
                raise ValueError('unterminated quoted CMake argument')
            cursor += 1
            values.append(''.join(value))
            continue
        bracket = _cmake_bracket_span(text, cursor)
        if bracket is not None:
            start, end, cursor = bracket
            values.append(text[start:end])
            continue
        value = []
        while cursor < len(text) and not text[cursor].isspace():
            if text[cursor] == '\\':
                escaped, cursor = _cmake_escape(text, cursor)
                value.append(escaped)
            elif text[cursor] == ';':
                if value:
                    values.append(''.join(value))
                    value = []
                cursor += 1
            else:
                value.append(text[cursor])
                cursor += 1
        if value:
            values.append(''.join(value))
    return values


def _cmake_command_end(text: str, opening: int) -> int:
    depth, cursor, quoted = 1, opening + 1, False
    while cursor < len(text):
        if quoted:
            if text[cursor] == '\\':
                _, cursor = _cmake_escape(text, cursor)
            elif text[cursor] == '"':
                quoted = False
                cursor += 1
            else:
                cursor += 1
            continue
        if text[cursor] == '"':
            quoted = True
            cursor += 1
            continue
        bracket = _cmake_bracket_span(text, cursor)
        if bracket is not None:
            cursor = bracket[2]
            continue
        if text[cursor] == '\\':
            _, cursor = _cmake_escape(text, cursor)
        elif text[cursor] == '#' and (cursor == opening + 1 or text[cursor - 1].isspace()):
            cursor = _cmake_comment_end(text, cursor)
        elif text[cursor] == '(':
            depth += 1
            cursor += 1
        elif text[cursor] == ')':
            depth -= 1
            if depth == 0:
                return cursor
            cursor += 1
        else:
            cursor += 1
    raise ValueError('unterminated CMake command')


def _generated_cmake_commands(text: str) -> list[tuple[str, list[str]]]:
    commands, cursor = [], 0
    while cursor < len(text):
        if text[cursor] == '#':
            cursor = _cmake_comment_end(text, cursor)
            continue
        match = re.match(r'[A-Za-z_][A-Za-z_0-9]*\s*\(', text[cursor:])
        if match:
            opening = cursor + match.end() - 1
            end = _cmake_command_end(text, opening)
            name = text[cursor:opening].strip().lower()
            if name in {'add_test', 'subdirs', 'file', 'include'}:
                commands.append((name, _cmake_arguments(text[opening + 1:end])))
            cursor = end + 1
        else:
            cursor += 1
    return commands


def ctest_configure_commands(build_dir: Path) -> dict[str, tuple[str, ...]]:
    """Recover omitted unbuilt commands only from the active generated CTest tree."""
    files = [build_dir.resolve() / 'CTestTestfile.cmake']
    visited, commands = set(), {}
    while files:
        path = files.pop().resolve()
        if path in visited:
            raise ValueError(f'repeated generated CTest command source {path}')
        visited.add(path)
        for kind, args in _generated_cmake_commands(path.read_text()):
            if kind == 'subdirs':
                if not args or any(not value for value in args):
                    raise ValueError(f'malformed subdirs in {path}')
                files.extend(path.parent / value / 'CTestTestfile.cmake' for value in reversed(args))
            elif kind == 'add_test':
                if len(args) < 2 or not args[0] or not args[1] or args[0] in commands:
                    raise ValueError(f'malformed or duplicate generated CTest row in {path}')
                commands[args[0]] = tuple(args[1:])
    return commands


def _ctest_json_strings(value) -> list[str]:
    if isinstance(value, str):
        return [value]
    if isinstance(value, list) and all(isinstance(item, str) for item in value):
        return list(value)
    raise ValueError('CTest command/property must be a string or string list')


def ctest_install_outputs(build_dir: Path, outputs: dict[Path, str]) -> dict[str, str]:
    """Follow generated install scripts and require a producer for each binary input."""
    root = build_dir.resolve()
    files = [root / 'cmake_install.cmake']
    visited, installed = set(), {}
    while files:
        path = files.pop().resolve()
        if path in visited:
            raise ValueError(f'repeated generated install source {path}')
        if root not in path.parents:
            raise ValueError(f'install source is outside the configured build: {path}')
        visited.add(path)
        for kind, args in _generated_cmake_commands(path.read_text()):
            if kind == 'include' and args and args[0].endswith('/cmake_install.cmake'):
                files.append(Path(args[0]))
            elif kind == 'file' and args and args[0] == 'INSTALL' and 'TYPE' in args:
                file_type = args[args.index('TYPE') + 1]
                if file_type not in {'EXECUTABLE', 'STATIC_LIBRARY', 'SHARED_LIBRARY',
                                     'MODULE', 'MODULE_LIBRARY'}:
                    continue
                if 'FILES' not in args:
                    raise ValueError(f'install binary inputs are missing in {path}')
                for raw in args[args.index('FILES') + 1:]:
                    product = Path(raw).resolve()
                    if '$' in raw or product not in outputs:
                        raise ValueError(f'install input has no generated producer: {raw} ({path})')
                    installed[os.path.relpath(product, root)] = outputs[product]
    return dict(sorted(installed.items()))


def ctest_build_inventory(output: bytes, build_dir: Path, registry: tuple[str, ...],
                          selected: tuple[str, ...], *, include_install: bool = False,
                          archive_targets: tuple[str, ...] = ARCHIVE_TARGETS,
                          required_outputs: tuple[Path, ...] = ()) -> dict:
    """Bind every configured row/input to real producers before narrowing a build.

    Directory/work/output/receipt paths remain explicit data. An executable,
    required file, or library input without a producer is refused. CTest still
    owns fixture execution; a fixture outside the exact shard selection is
    refused rather than silently changing the existing shard-union protocol.
    """
    root = build_dir.resolve()
    document = json.loads(output)
    tests = document.get('tests') if isinstance(document, dict) else None
    if not isinstance(tests, list) or not tests:
        raise ValueError('CTest JSON inventory has no tests')
    ctest_registry_sha256(registry)
    if not selected or len(set(selected)) != len(selected) or not set(selected) <= set(registry):
        raise ValueError('invalid selected CTest names')
    outputs = ctest_target_output_manifest(root)
    patterns = [
        (re.compile(r'(?<![\w./-])' + re.escape(path.as_posix())
                    + r'(?=$|[\s"\';|,)}\]])'), path, target)
        for path, target in sorted(outputs.items(), key=lambda item: (-len(str(item[0])), item[0]))
    ]
    root_pattern = re.compile(
        r'(?<![\w./-])' + re.escape(root.as_posix())
        + r'(?=/|$|[\s"\';|,)}\]])(?:/[^\s"\';|,]+)?')
    commands = None
    target_map, data_paths, row_inputs, required_files, fixtures = {}, {}, {}, {}, {}
    for test in tests:
        if not isinstance(test, dict) or not isinstance(test.get('name'), str):
            raise ValueError('malformed CTest JSON row')
        name = test['name']
        if not name or name in target_map or '\n' in name or '\r' in name:
            raise ValueError('empty or duplicate CTest JSON row: ' + name)
        command = test.get('command')
        if command is None:
            if commands is None:
                commands = ctest_configure_commands(root)
            command = commands.get(name)
        if (not isinstance(command, (list, tuple)) or not command or not command[0]
                or any(not isinstance(value, str) for value in command)):
            raise ValueError(f'CTest row {name} has no command in JSON or generated CTest source')
        props = {}
        for prop in test.get('properties', []):
            if not isinstance(prop, dict) or not isinstance(prop.get('name'), str):
                raise ValueError(f'CTest row {name} has a malformed property')
            if prop['name'] in props:
                raise ValueError(f'CTest row {name}: duplicate property {prop["name"]}')
            props[prop['name']] = prop.get('value')
        row_inputs[name] = {'command': list(command), 'properties': props}
        targets, data = set(), set()
        values = list(command)
        for value in props.values():
            if isinstance(value, (str, list)):
                values.extend(_ctest_json_strings(value))
        working = Path(props.get('WORKING_DIRECTORY', str(root)))
        if not working.is_absolute():
            working = root / working
        executable = Path(command[0])
        if not executable.is_absolute():
            local_executable = (working / executable).resolve()
            if local_executable in outputs or '/' in command[0]:
                executable = local_executable
            elif shutil.which(command[0]) is None:
                raise ValueError(f'CTest row {name}: command has no producer or executable: {command[0]}')
        if executable.is_absolute() and root in executable.resolve().parents:
            if executable.resolve() not in outputs:
                raise ValueError(f'CTest row {name}: command executable has no producer: {executable}')
            targets.add(outputs[executable.resolve()])
        elif executable.is_absolute() and not executable.is_file():
            raise ValueError(f'CTest row {name}: external command executable is missing: {executable}')
        for value in values:
            # CMake expands target-file expressions to absolute paths. Also
            # honor explicitly relative arguments/properties at CTest's actual
            # working directory, including NAME=path environment/-D entries.
            component = value.split('=', 1)[-1] if '=' in value else value
            component_path = Path(component)
            if component and not component.startswith('-') and not component_path.is_absolute():
                candidate = (working / component_path).resolve()
                if candidate in outputs:
                    targets.add(outputs[candidate])
                elif root in candidate.parents and re.search(
                        r'\.(?:a|so(?:\.[0-9]+)*|dylib|dll|lib|exe)$', component):
                    raise ValueError(f'CTest row {name}: relative binary input has no producer: {candidate}')
            remaining = value.replace('\\', '/')
            for pattern, path, target in patterns:
                if pattern.search(remaining):
                    targets.add(target)
                    remaining = pattern.sub('', remaining)
            for match in root_pattern.finditer(remaining):
                path = Path(match[0].rstrip('),]}')).resolve()
                # Library inputs are products even when embedded in a -D or
                # environment argument. Never call an unknown DSO mere data.
                if re.search(r'\.(?:a|so(?:\.[0-9]+)*|dylib|dll|lib|exe)$', path.name):
                    raise ValueError(f'CTest row {name}: binary input has no producer: {path}')
                data.add(os.path.relpath(path, root))
        required = []
        for raw in _ctest_json_strings(props.get('REQUIRED_FILES', [])):
            for value in raw.split(';'):
                path = Path(value)
                path = (path if path.is_absolute() else working / path).resolve()
                if path in outputs:
                    targets.add(outputs[path])
                elif not path.is_file():
                    raise ValueError(f'CTest row {name}: required input has no producer: {path}')
                required.append(str(path))
        required_files[name] = sorted(required)
        for prop, category in (('FIXTURES_SETUP', 'setup'), ('FIXTURES_CLEANUP', 'cleanup'),
                               ('FIXTURES_REQUIRED', 'required')):
            for value in _ctest_json_strings(props.get(prop, [])):
                for fixture in value.split(';'):
                    record = fixtures.setdefault(fixture, {'setup': [], 'cleanup': [], 'required': []})
                    record[category].append(name)
        target_map[name], data_paths[name] = sorted(targets), sorted(data)
    if set(target_map) != set(registry):
        raise ValueError('CTest target mapping differs from the full configured registry')
    for fixture, record in fixtures.items():
        for category in record:
            record[category].sort()
        if set(selected) & set(record['required']):
            missing = (set(record['setup']) | set(record['cleanup'])) - set(selected)
            if missing:
                raise ValueError(f'fixture {fixture} is outside the exact CTest selection: {sorted(missing)}')
    installed = ctest_install_outputs(root, outputs) if include_install else {}
    if include_install and not installed:
        raise ValueError('generated install inventory has no binary producers')
    targets = set(archive_targets) | set(installed.values())
    for path in required_outputs:
        if path.resolve() not in outputs:
            raise ValueError(f'required gate output has no producer: {path}')
        targets.add(outputs[path.resolve()])
    for name in selected:
        targets.update(target_map[name])
    missing = targets - set(outputs.values())
    if missing:
        raise ValueError('build prerequisites have no generated producer: ' + ', '.join(sorted(missing)))
    return {
        'registeredNames': sorted(registry),
        'registrySha256': ctest_registry_sha256(registry),
        'selectedNames': sorted(selected),
        'rowInputs': dict(sorted(row_inputs.items())),
        'targetMap': dict(sorted(target_map.items())),
        'dataPaths': dict(sorted(data_paths.items())),
        'requiredFiles': dict(sorted(required_files.items())),
        'fixtures': dict(sorted(fixtures.items())),
        'installOutputs': installed,
        'installTargets': sorted(set(installed.values())),
        'buildTargets': sorted(targets),
        'targetOutputs': {os.path.relpath(path, root): target for path, target in sorted(outputs.items())
                          if target in targets},
        'configuredTargetOutputs': {os.path.relpath(path, root): target
                                    for path, target in sorted(outputs.items())},
    }


def check_ctest_build_outputs(inventory: dict, build_dir: Path) -> None:
    missing = [path for path in inventory['targetOutputs'] if not (build_dir / path).is_file()]
    if missing:
        raise ValueError('missing build output: ' + ', '.join(missing))
    for name in inventory['selectedNames']:
        missing = [path for path in inventory['requiredFiles'][name] if not Path(path).is_file()]
        if missing:
            raise ValueError(f'CTest row {name}: missing required build input: {missing}')


CTEST_NAMED_RESULT = re.compile(
    r'^\s*\d+/\d+ Test\s+#\d+:\s*(?P<name>.+?)\s+\.{2,}\s*'
    r'(?P<result>.+?)\s+\d+(?:\.\d+)? sec\s*$', re.MULTILINE)


def ctest_shard_evidence(output: bytes, selected: tuple[str, ...]) -> dict[str, list[str]]:
    """Prove actual result names, never infer that an unreported row ran."""
    text = output.decode('utf-8')
    rows = ctest_rows(output)
    if rows is None:
        raise ValueError('CTest printed no closing summary')
    summary = ctest_summary(text)
    matches = list(CTEST_NAMED_RESULT.finditer(text[:summary.start()]))
    observed = [match.group('name') for match in matches]
    if len(observed) != len(set(observed)):
        raise ValueError('CTest printed a duplicated result row')
    if set(observed) != set(selected) or not selected:
        raise ValueError('CTest result names differ from the selected shard (lost or extra row)')
    evidence = {'ran': [], 'skipped': [], 'notRun': [], 'disabled': []}
    for match in matches:
        result = match.group('result')
        category = ('disabled' if '(Disabled)' in result else
                    'skipped' if result.startswith('***Skipped') else
                    'notRun' if result.startswith('***Not Run') else 'ran')
        evidence[category].append(match.group('name'))
    expected = {'skipped': rows.skipped, 'notRun': rows.not_run, 'disabled': rows.disabled}
    for category, names in expected.items():
        if (len(names) != len(set(names))
                or sorted(names) != sorted(evidence[category])):
            raise ValueError('CTest result/list disagreement for ' + category)
    if rows.total != len(selected) - len(rows.disabled) or rows.ran != len(evidence['ran']):
        raise ValueError('CTest summary does not account for every selected shard row')
    return {category: sorted(names) for category, names in evidence.items()}


def ctest_shared_stages(profile: str, require_websocket: bool) -> frozenset[str]:
    """Stages that run once per profile, on shard 1 when sharded."""
    names = {name for name, _ in SOURCE_GUARD_SCRIPTS}
    if profile == 'release':
        names.update(('install', *SMOKE_STAGES))
    if profile in NATIVE_INCLUDE_INDEPENDENCE_PROFILES:
        names.add('native-include-independence')
    if profile in KERNEL_RESIDUALS_PROFILES:
        names.add('kernel-residuals')
    if PROFILE[profile].live_runner:
        names.add('native-help')
    if require_websocket:
        names.add('require-websocket')
    return frozenset(names)


def ctest_every_stages(profile: str) -> frozenset[str]:
    """Required local proofs for the profile's shard stage table."""
    names = {
        'tool-versions', 'corpus-submodule-init', 'corpus-submodule-status', 'corpus-submodule-pin',
        'configure', 'profile-options', 'build', 'stale-binaries', 'native-binary',
        'ctest-list-all', 'ctest-list-shard', 'ctest', 'ctest-floor', 'ctest-shard-accounting',
    }
    if profile == 'kernel' or profile in LIVE_ONLY_PROFILES:
        names.add('abi-providers-skipped')
    else:
        names.update(('abi-base', 'abi-prior', 'abi-v13', 'abi-v14',
                      'abi-v15-frozen', 'abi-v16-frozen', 'abi-v18-frozen'))
    if profile in EXAMPLES_PROFILES or PROFILE[profile].live_runner:
        names.add('examples-assert-live')
    if PROFILE[profile].sanitizers:
        names.add('sanitizer-public-flag')
    if profile in LIVE_ONLY_PROFILES:
        names.update(('live-test-inventory', 'live-test-inventory-required'))
    if profile == 'live-sanitizers':
        names.add('live-sanitizer-coverage')
    if profile == 'live-tsan':
        names.add('runner-thread-sanitizer-coverage')
    return frozenset(names)


def validate_ctest_shard_union(
        summaries: list[dict], *,
        read_stage_log: Callable[[dict, dict], str | None] | None = None) -> None:
    """Check ctest-shard-union/v1 leaf and union evidence, never invent proofs.

    The caller supplies original logs for authorized absent-fixture skips.
    Tree/receipt identity, overlay pins and CTest key lines remain lab checks.
    """
    if not summaries:
        raise ValueError('no CTest shard summaries')
    first = summaries[0]
    count = first['ctestShard']['count']
    CTestShard(1, count)
    if len(summaries) != count:
        raise ValueError('missing or duplicated CTest shard summary')
    profile = first['profile']
    if profile not in CTEST_SHARD_PROFILES:
        raise ValueError('profile is outside the lab CTest shard contract')

    def names_valid(names) -> bool:
        return isinstance(names, list) and all(
            isinstance(name, str) and name and '\r' not in name and '\n' not in name
            for name in names)

    registry = first['ctestRegisteredNames']
    if not names_valid(registry):
        raise ValueError('invalid CTest registry names')
    digest = ctest_registry_sha256(registry)
    exclude_label = PROFILE[profile].exclude_label
    if profile == 'release' and first.get('excludeLabel') == CI_SCRIPT_LABEL:
        exclude_label = CI_SCRIPT_LABEL
    excluded = first.get('ctestExcludedNames')
    if (not names_valid(excluded) or excluded != sorted(set(excluded))
            or not set(excluded) <= set(registry)
            or (exclude_label == CI_SCRIPT_LABEL and set(excluded) != PINNED_CI_SCRIPT_TEST_ROWS)
            or (exclude_label is None and excluded)):
        raise ValueError('invalid CTest excluded names')
    expected_selection = sorted(set(registry) - set(excluded))
    overlay = first['ctestPrivateFixturesOverlay']
    if type(overlay) is not bool:
        raise ValueError('fixture mode must be a boolean')
    floor = first['minTests']
    entry = PRIVATE_FIXTURE_PROFILE_FLOORS.get(profile)
    minimum = None if entry is None else entry[0] - (0 if overlay else entry[1])
    if profile in LIVE_ONLY_PROFILES:
        if type(first['requireWebsocket']) is not bool:
            raise ValueError('runner WebSocket requirement must be a boolean')
        # Runner-only profiles automatically require WebSocket with transport.cpp.
        # Validate remote evidence without following its source path.
        minimum = LIVE_SANITIZERS_MIN_TESTS - int(
            not first['requireWebsocket'] and WEBSOCKET_SKIP_ROW not in registry)
    if ((floor is not None and (type(floor) is not int or floor < 0 or len(registry) < floor))
            or (minimum is not None and (type(floor) is not int or floor < minimum))):
        raise ValueError('lowered the registration floor')

    every = ctest_every_stages(profile)
    if overlay:
        every |= {'private-fixture-paths', 'ctest-private-fixtures'}
    shared = ctest_shared_stages(profile, first['requireWebsocket'])

    def passed(stage: dict) -> bool:
        return (stage.get('status') == 'passed' and type(stage.get('exitCode')) is int
                and stage['exitCode'] == 0)

    def absent_skip(summary: dict, stage: dict) -> bool:
        if (overlay or stage['name'] not in CTEST_ABSENT_SKIP_STAGES
                or stage.get('status') != 'skipped' or type(stage.get('exitCode')) is not int
                or stage['exitCode'] != 77 or stage.get('log') != f"ci-logs/{stage['name']}.log"
                or read_stage_log is None):
            return False
        text = read_stage_log(summary, stage)
        return isinstance(text, str) and re.search(
            r'^SKIP private fixtures not present: [^\r\n]+$', text, re.MULTILINE) is not None

    stage_tables = {}
    for summary in summaries:
        stages = summary.get('stages')
        if (not isinstance(stages, list)
                or any(not isinstance(stage, dict) or not isinstance(stage.get('name'), str)
                       for stage in stages)
                or len({stage['name'] for stage in stages}) != len(stages)):
            raise ValueError('malformed or duplicated stage')
        stage_tables[id(summary)] = {stage['name']: stage for stage in stages}
    indices, union = set(), set()
    counted = 0
    owner = next((summary for summary in summaries
                  if summary['ctestShard']['index'] == 1), None)
    if owner is None:
        raise ValueError('missing shard 1 stage proofs')
    owner_stages = stage_tables[id(owner)]
    for name in sorted(shared):
        proof = owner_stages.get(name)
        if proof is None or not (passed(proof) or absent_skip(owner, proof)):
            raise ValueError('no successful shard 1 proof for ' + name)
    for summary in summaries:
        shard = summary['ctestShard']
        CTestShard(shard['index'], shard['count'])
        if shard['count'] != count or shard['index'] in indices:
            raise ValueError('mismatched or duplicated CTest shard index/count')
        indices.add(shard['index'])
        if (summary['status'] != 'passed' or type(summary['exitCode']) is not int
                or summary['exitCode'] != 0 or summary.get('failures') != []
                or summary['profile'] != profile
                or type(summary['minTests']) is not type(floor) or summary['minTests'] != floor
                or summary['excludeLabel'] != exclude_label
                or summary.get('ctestExcludedNames') != excluded
                or summary['requireWebsocket'] != first['requireWebsocket']
                or (profile in LIVE_ONLY_PROFILES
                    and type(summary['requireWebsocket']) is not bool)
                or type(summary['ctestPrivateFixturesOverlay']) is not bool
                or summary['ctestPrivateFixturesOverlay'] != overlay
                or summary['ctestRegistrySha256'] != digest
                or not names_valid(summary['ctestRegisteredNames'])
                or sorted(summary['ctestRegisteredNames']) != sorted(registry)
                or type(summary['ctestRegistered']) is not int
                or summary['ctestRegistered'] != len(registry)):
            raise ValueError('failed shard or mismatched CTest registry hash/configuration')
        selection = summary['ctestUnshardedSelectedNames']
        if (not names_valid(selection) or selection != expected_selection
                or type(summary['ctestUnshardedSelected']) is not int
                or summary['ctestUnshardedSelected'] != len(expected_selection)):
            raise ValueError('changed unsharded selection')
        lists = [summary[key] for key in
                 ('ctestRan', 'ctestSkipped', 'ctestNotRun', 'ctestDisabled')]
        if not all(names_valid(names) for names in lists):
            raise ValueError('missing full row NAME lists')
        names = [name for category in lists for name in category]
        if not names or len(names) != len(set(names)) or union.intersection(names):
            raise ValueError('empty shard or duplicated CTest row')
        if (not set(names) <= set(expected_selection)
                or any(type(summary[key]) is not int
                       for key in ('ctestSelected', 'ctestRows', 'ctestTotal'))
                or summary['ctestSelected'] != len(names)
                or summary['ctestRows'] != len(summary['ctestRan'])
                or summary['ctestTotal'] != len(names) - len(summary['ctestDisabled'])):
            raise ValueError('CTest shard count/name disagreement')
        if summary['ctestNotRun'] or summary['ctestDisabled']:
            raise ValueError('CTest shard contains not-run or disabled rows')
        if overlay and not exclude_label and summary['ctestSkipped']:
            raise ValueError('NOT COMPARED: full private shard expected executed rows; skipped: '
                             + ', '.join(summary['ctestSkipped']))
        union.update(names)
        counted += summary['ctestRows']
        if (profile not in LIVE_ONLY_PROFILES and not overlay
                and WEBSOCKET_SKIP_ROW in summary['ctestSkipped']):
            counted += 1
        reported = stage_tables[id(summary)]
        required = every | shared
        selected_build = (profile == 'sanitizers' and count > 1) or profile in LIVE_ONLY_PROFILES
        if selected_build:
            required |= {'ctest-build-list', 'ctest-build-inventory', 'ctest-build-mapping',
                         'ctest-build-list-after', 'ctest-build-inventory-after',
                         'ctest-build-coverage', 'ctest-build-accounting'}
        if profile in LIVE_ONLY_PROFILES and summary['ctestSkipped']:
            required |= {'live-test-skips'}
        for name in sorted(required):
            if name not in reported:
                raise ValueError('did not prove required stage ' + name)
        if selected_build:
            plan = summary.get('ctestBuildInventory')
            build = reported['build']
            argv = build.get('argv', [])
            if (not isinstance(plan, dict)
                    or plan != summary.get('ctestBuildInventoryAfter')
                    or plan.get('registeredNames') != sorted(registry)
                    or plan.get('selectedNames') != sorted(names)
                    or not isinstance(plan.get('targetMap'), dict)
                    or set(plan['targetMap']) != set(registry)
                    or not all(names_valid(targets) for targets in plan['targetMap'].values())
                    or not names_valid(plan.get('installTargets'))
                    or not names_valid(plan.get('buildTargets'))
                    or not plan['buildTargets']
                    or plan['buildTargets'] != sorted(set(plan['buildTargets']))
                    or not names_valid(argv)
                    or argv.count('--target') != 1
                    or argv[argv.index('--target') + 1:] != plan['buildTargets']):
                raise ValueError('selected build targets/inputs differ from shard execution')
            required_targets = set(ARCHIVE_TARGETS) | set(plan['installTargets'])
            for name in names:
                required_targets.update(plan['targetMap'][name])
            # Gate outputs may add targets beyond the selected-row closure.
            if not required_targets <= set(plan['buildTargets']):
                raise ValueError('selected build targets/inputs differ from shard execution')
        if shard['index'] != 1:
            for name in sorted(shared):
                if reported[name]['status'] != 'deferred':
                    raise ValueError('shared stage must defer to its shard 1 proof: ' + name)
        for stage in summary['stages']:
            if stage['status'] == 'deferred':
                if (stage['name'] not in shared or shard['index'] == 1
                        or type(stage.get('ownerShard')) is not int or stage['ownerShard'] != 1
                        or stage['exitCode'] is not None or stage['name'] in every):
                    raise ValueError('deferred stage has no successful shard 1 proof')
            elif not (passed(stage) or absent_skip(summary, stage)):
                raise ValueError('stage did not pass: ' + stage['name'])
    if union != set(expected_selection):
        raise ValueError('CTest shard union lost or added a row')
    if floor is not None and counted < floor:
        raise ValueError('CTest union ran fewer rows than the unchanged global floor')


@dataclass(frozen=True)
class Profile:
    name: str
    build_type: str
    sanitizers: bool
    live_runner: bool
    tutorial: bool
    source_layer: bool
    # Minimum CTest rows the profile must run; None leaves the count ungated.
    min_tests: int | None = None
    thread_sanitizers: bool = False

    @property
    def exclude_label(self) -> str | None:
        # Runner-only profiles run every row runner/ registers in a sanitizer build.
        # Every other Debug build compiles the quadratic Debug-only checks.
        return ('slow' if self.build_type == 'Debug' and self.name not in LIVE_ONLY_PROFILES
                else None)


PROFILE = {
    'release': Profile('release', 'Release', False, False, True, True,
                       profile_full_floor('release')),
    'debug': Profile('debug', 'Debug', False, False, True, True),
    'sanitizers': Profile('sanitizers', 'Debug', True, False, True, True),
    'native': Profile('native', 'Release', False, True, False, True),
    'live-sanitizers': Profile('live-sanitizers', 'Debug', True, True, False, True,
                               LIVE_SANITIZERS_MIN_TESTS),
    'live-tsan': Profile('live-tsan', 'Debug', False, True, False, True,
                         LIVE_SANITIZERS_MIN_TESTS, True),
    'kernel': Profile('kernel', 'Release', False, True, False, False,
                      profile_full_floor('kernel')),
}


def profile_min_tests(profile: Profile, source: Path) -> int | None:
    if profile.name in LIVE_ONLY_PROFILES and not (source / 'runner' / 'transport.cpp').is_file():
        return LIVE_SANITIZERS_MIN_TESTS - 1
    # The profile's declared floor is its full count; the private-fixture
    # overlay decides whether the placeholder rows are expected to run.
    return overlay_aware_floor(profile)


def runner_e2e_test_names(source: Path) -> set[str]:
    # Require every driver, including corpus equivalence: native-live.yml
    # supplies git-lfs and ensure_corpus_submodule fetches the corpus/feed,
    # for whoever has the right to read that private repository.
    # Missing prerequisites may skip in direct CTest, but fail CI (docs/ci.md).
    return set(expand_equivalence_test_names(
        {path.stem for path in (source / 'tests').glob('native_live*_e2e.py')}, source))


# runner/CMakeLists.txt registers this one row on Linux with an x86 processor
# alone: its observer is linked by symbol names that belong to such a machine.
X86_LINUX_RUNNER_ROW = 'native_live_ledger_behavior_e2e'
# This one is registered everywhere, but leaves itself out elsewhere: it holds
# an export against the bytes that a build for x86 Linux wrote.
X86_LINUX_RUNNER_SKIP = 'test_native_live_report_default_equity_export'


def on_x86_linux() -> bool:
    """Where the runner registers X86_LINUX_RUNNER_ROW, and X86_LINUX_RUNNER_SKIP runs."""
    return os.uname().sysname == 'Linux' and os.uname().machine in ('x86_64', 'amd64', 'AMD64')


def runner_corpus_inputs(cfg: VerifyConfig) -> set[str]:
    """Read the required runner rows' wrapper prerequisites before configure."""
    import ast
    from cmake_test_includes import registration_statements

    # The runner registers its prerequisite wrappers under conjunctions of
    # build options. Their literal sources are needed before CTest exists.
    definitions = cmake_cache_definitions(cfg)
    if not cmake_on(definitions['PINEFORGE_BUILD_LIVE_RUNNER']):
        return set()
    wrappers = set()
    enabled = [True]
    for _, command in registration_statements(cfg.source / 'runner' / 'CMakeLists.txt'):
        kind = command.name.lower()
        if kind == 'if':
            options = re.split(r'\s+AND\s+', command.body.strip())
            enabled.append(enabled[-1] and all(cmake_on(definitions.get(key)) for key in options))
        elif kind == 'endif':
            enabled.pop()
        elif kind == 'add_test' and enabled[-1]:
            wrappers.update(cfg.source / arg.removeprefix('${PROJECT_SOURCE_DIR}/')
                            for arg in _cmake_arguments(command.body) if arg.endswith('_ctest.py'))

    files = set()
    for wrapper in wrappers:
        for node in ast.parse(wrapper.read_text()).body:
            if not isinstance(node, ast.FunctionDef) or node.name != 'missing_prerequisites':
                continue
            for assignment in node.body:
                if (isinstance(assignment, ast.Assign)
                        and any(isinstance(target, ast.Name) and target.id == 'sources'
                                for target in assignment.targets)):
                    files.update(path.removeprefix('corpus/') for path in ast.literal_eval(assignment.value)
                                 if path.startswith('corpus/data/'))
    return files


@dataclass
class Completed:
    returncode: int
    stdout: bytes = b''
    stderr: bytes = b''


Runner = Callable[..., Completed]


@dataclass
class VerifyConfig:
    profile: Profile
    source: Path
    build_dir: Path
    jobs: int
    generator: str | None
    curl_dir: Path | None
    ccache_path: str | None
    require_websocket: bool
    runner: Runner
    stream_output: bool = True
    shared_ccache: bool = False
    exclude_label: str | None = None
    explicit_exclusion: bool = False
    # The effective CTest row floor: --min-tests, else the profile's own.
    min_tests: int | None = None
    # True when --min-tests was given: the floor's own note keys on the table
    # having lowered the profile floor, never on a value that merely matches.
    min_tests_explicit: bool = False
    ctest_shard: CTestShard | None = None
    shard_durations: dict[str, Decimal] | None = None

    @cached_property
    def narrowed(self) -> bool:
        return narrowed_private_release(self.profile.name, self.exclude_label)

    @cached_property
    def selected_build(self) -> bool:
        """Configure and build must agree on whether we pass a target list."""
        return (self.profile.name in LIVE_ONLY_PROFILES
                or self.narrowed
                or (self.profile.name == 'sanitizers'
                    and self.ctest_shard is not None
                    and self.ctest_shard.count > 1))

    @cached_property
    def configure_generator(self) -> str | None:
        """Use the same generator for an existing cache and the configure command."""
        if self.generator is not None or not self.selected_build:
            return self.generator
        # Ninja schedules the whole target list in one dependency graph.
        if shutil.which('ninja'):
            return 'Ninja'
        print("ci_verify: selected build uses CMake's default generator "
              "because ninja was not found on PATH", flush=True)
        return None


class Parser(argparse.ArgumentParser):
    def error(self, message: str) -> None:
        raise ConfigError(message)


def cmake_on(value: str | None) -> bool:
    return (value or '').strip().upper() in {'1', 'ON', 'TRUE', 'YES', 'Y'}


SHARED_CCACHE_ENV = 'PINEFORGE_VERIFY_SHARED_CCACHE'


def ccache_environment(cfg: VerifyConfig) -> dict[str, str]:
    if not cfg.ccache_path:
        return {}
    environment = {'CCACHE_COMPILERCHECK': 'content'}
    if cfg.shared_ccache:
        namespace = cfg.profile.name
        if private_fixtures_overlay():
            namespace += '-private'
        environment.update({
            'CCACHE_NAMESPACE': namespace,
            'CCACHE_REMOTE_ONLY': 'false',
        })
    return environment


def expected_version(source: Path) -> str:
    return ''.join((source / 'VERSION').read_text().split())


def default_build_dir(source: Path, profile: str) -> Path:
    return source / f'build-ci-{profile}'


def call_runner(runner: Runner, argv: list[str], *, extra_env: dict[str, str] | None = None,
                combine_stderr: bool = True,
                stream_output: bool = False) -> Completed:
    return runner(argv, extra_env=extra_env,
                  combine_stderr=combine_stderr, stream_output=stream_output)


def ctest_summary(text: str) -> re.Match | None:
    """CTest's closing summary: the last one, after every test's own output."""
    match = None
    for match in CTEST_ROW_COUNT.finditer(text):
        pass
    return match


def ctest_row_count(output: bytes) -> int | None:
    """The row count CTest prints in its closing summary line, or None."""
    match = ctest_summary(output.decode('utf-8', 'replace'))
    return int(match.group('total')) if match else None


def ctest_list_count(output: bytes) -> int | None:
    """Read CTest's own `ctest -N` discovery count, failing closed on ambiguity."""
    counts = CTEST_LIST_COUNT.findall(output.decode('utf-8', 'replace'))
    return int(counts[0]) if len(counts) == 1 else None


def ctest_list_names(output: bytes) -> 'frozenset[str] | None':
    """The row names a `ctest -N` listing carries, or None when it carries none.

    CTest prints one ``Test #N: name`` line per registered row above its
    ``Total Tests:`` line. The caller uses this registry to ask which pinned
    rows a run registered; a listing with no readable names fails closed
    rather than answering about an empty registry.
    """
    names = frozenset(match.group('name')
                      for match in CTEST_LIST_NAME.finditer(
                          output.decode('utf-8', 'replace')))
    return names or None


@dataclass(frozen=True)
class CTestRows:
    """The rows of one CTest run: its own count, and those that did not run."""
    total: int
    # SKIP_RETURN_CODE / SKIP_REGULAR_EXPRESSION rows; inside total, as passed.
    skipped: tuple[str, ...] = ()
    # Rows CTest could not start (a missing executable); inside total, as failed.
    not_run: tuple[str, ...] = ()
    # DISABLED rows; CTest leaves them out of total.
    disabled: tuple[str, ...] = ()
    # CTest's failed count, the rows it could not start included.
    failed: int = 0

    @property
    def ran(self) -> int:
        """Rows whose test ran to a verdict, pass or fail: what a floor counts."""
        return self.total - len(self.skipped) - len(self.not_run)

    def not_counted(self) -> str:
        """The rows left out of `ran`, as a clause for the floor's message."""
        parts = [f'{len(names)} {label} ({", ".join(names)})'
                 for label, names in (('skipped', self.skipped), ('not run', self.not_run),
                                      ('disabled', self.disabled)) if names]
        return '; not counted: ' + ', '.join(parts) if parts else ''


def ctest_rows(output: bytes) -> CTestRows | None:
    """Which CTest rows ran, or None when CTest printed no closing summary.

    The summary alone cannot tell a row that ran from one CTest skipped (it
    counts that as passed); the lists printed after it can. Raises ValueError
    when those lists disagree with the output -- a FAILED list whose length is
    not the summary's failed count, or skipped result lines the did-not-run
    list does not match -- so a floor fails closed on output it cannot read.
    """
    text = output.decode('utf-8', 'replace')
    summary = ctest_summary(text)
    if summary is None:
        return None
    total = int(summary.group('total'))
    failed_count = int(summary.group('failed') or 0)
    listed = CTEST_LISTED_ROW.findall(text[summary.end():])
    skipped = tuple(name for name, why in listed if why == 'Skipped')
    disabled = tuple(name for name, why in listed if why == 'Disabled')
    failed = [(name, why) for name, why in listed if why not in ('Skipped', 'Disabled')]
    not_run = tuple(name for name, why in failed if why == 'Not Run')
    if len(failed) != failed_count:
        raise ValueError(f'the summary counts {failed_count} failed rows, the FAILED list '
                         f'names {len(failed)}')
    skipped_lines = len(CTEST_SKIPPED_RESULT.findall(text[:summary.start()]))
    if skipped_lines != len(skipped):
        raise ValueError(f'{skipped_lines} result lines say Skipped, the did-not-run list '
                         f'names {len(skipped)} skipped rows')
    if len(skipped) + len(not_run) > total:
        raise ValueError(f'{len(skipped) + len(not_run)} rows did not run out of {total}')
    return CTestRows(total, skipped, not_run, disabled, failed_count)


def ctest_report(output: bytes) -> str:
    """Ran, failed and skipped tests, for the closing line of the report."""
    try:
        rows = ctest_rows(output)
    except ValueError:
        rows = None
    if rows is None:
        return 'tests: not counted'
    return f'tests: ran {rows.ran}, failed {rows.failed}, skipped {len(rows.skipped)}'


UNITTEST_SKIPS = re.compile(r'OK \([^)]*\bskipped=(\d+)[^)]*\)')
PYTEST_SKIPS = re.compile(r'(?:=+ )?(?:\d+ [\w ]+, )*(\d+) skipped(?:, \d+ [\w ]+)* in [\d.]+s.*')


def private_skip_output(log: Path, wanted: set[str]) -> dict[str, set[str]]:
    """Read fixture skips and unexplained Python skips from each row's own output."""
    reasons: dict[str, set[str]] = {}
    row = None
    in_output = False
    explained = 0
    try:
        with log.open(encoding='utf-8', errors='replace') as handle:
            for raw in handle:
                line = raw.rstrip('\r\n')
                if in_output:
                    if line == '<end of output>':
                        in_output = False
                        row = None
                    elif row in wanted:
                        # Prefer the actual reasons (unittest -v, pytest -rs).
                        # A summary alone cannot establish an optional skip.
                        reason = line
                        if '... skipped ' in line:
                            reason = line.partition('... skipped ')[2].strip("'\"")
                            explained += bool(reason)
                        elif line.startswith('SKIPPED '):
                            detail = re.fullmatch(r'SKIPPED \[(\d+)\] .+?:\d+: (.+)', line)
                            if detail:
                                explained += int(detail[1])
                                reason = detail[2]
                        elif 'skipped' in line:
                            summary = UNITTEST_SKIPS.fullmatch(line) or PYTEST_SKIPS.fullmatch(line)
                            if summary:
                                if int(summary[1]) > explained:
                                    reasons.setdefault(row, set()).add('')
                                explained = 0
                        if reason.startswith(PRIVATE_FIXTURE_SKIP_LITERAL):
                            reasons.setdefault(row, set()).add(
                                reason[len(PRIVATE_FIXTURE_SKIP_LITERAL):].strip())
                elif line == 'Output:':
                    in_output = True
                    explained = 0
                else:
                    match = re.fullmatch(r'\s*\d+/\d+ Test: (.+)', line)
                    if match:
                        row = match[1]
    except OSError:
        # A CTest non-result still fails even if no reason was available.
        pass
    return reasons


def ctest_supports_junit(runner: Runner) -> bool:
    try:
        result = call_runner(runner, ['ctest', '--help'], stream_output=False)
    except OSError:
        return False
    return '--output-junit' in (result.stdout + result.stderr).decode('utf-8', 'replace')


def source_guard_commands(source: Path) -> list[tuple[str, list[str]]]:
    python = sys.executable
    return [(name, [python, *(str(source / arg) if arg.startswith('scripts/') else arg
                             for arg in args)]) for name, args in SOURCE_GUARD_SCRIPTS]


def native_include_independence_command(cfg: VerifyConfig, prefix: Path) -> list[str]:
    argv = [sys.executable, str(cfg.source / 'scripts/check_native_include_independence.py'),
            '--build-dir', str(cfg.build_dir), '--prefix', str(prefix)]
    if not cfg.profile.source_layer:
        argv += ['--kernel-archive', str(cfg.build_dir / 'lib' / 'libpineforge_kernel.a')]
    return argv


def kernel_residuals_command(cfg: VerifyConfig) -> list[str]:
    return [sys.executable, str(cfg.source / 'scripts/check_kernel_residuals.py'),
            '--archive', str(cfg.build_dir / 'lib' / 'libpineforge_kernel.a'),
            '--adr', str(cfg.source / 'docs/adr/0001-kernel-adapter-boundary.md'),
            '--min-ruled-identifiers', str(ADR_RULED_IDENTIFIERS_MIN),
            '--min-ruled-texts', str(ADR_RULED_TEXTS_MIN)]


# Hosted sanitizer runners have 145G on / and /mnt is the same filesystem.
# The terminal main run reached 5MB free while compiling the unchanged full
# shard population with ordinary Debug DWARF. Keep every sanitizer flag,
# source/test population, and shard selection unchanged while using compact
# line tables for sanitizer Debug objects; this reduces object/debug footprint
# without changing generated machine code or runtime instrumentation.
SANITIZER_DEBUG_INFO_FLAGS = '-g1'
def cmake_cache_definitions(cfg: VerifyConfig) -> dict[str, str]:
    profile = cfg.profile
    values = {
        'CMAKE_BUILD_TYPE': profile.build_type,
        'CMAKE_EXPORT_COMPILE_COMMANDS': 'ON',
        # Preserve the invoking virtualenv path: resolving its symlink can
        # silently select the base interpreter for CMake-registered tests.
        'Python3_EXECUTABLE': sys.executable,
        'PINEFORGE_BUILD_TESTS': 'ON',
        'PINEFORGE_BUILD_TUTORIAL': 'ON' if profile.tutorial else 'OFF',
        'PINEFORGE_BUILD_LIVE_RUNNER': 'ON' if profile.live_runner else 'OFF',
        'PINEFORGE_BUILD_SOURCE_LAYER': 'ON' if profile.source_layer else 'OFF',
        'PINEFORGE_ENABLE_SANITIZERS': 'ON' if profile.sanitizers else 'OFF',
        'PINEFORGE_BUILD_CORPUS_STRATEGIES': 'OFF',
        'PINEFORGE_BUILD_BENCH_STRATEGIES': 'OFF',
        'PINEFORGE_BUILD_SPEED_BENCH': 'OFF',
        'PINEFORGE_BUILD_EXAMPLES': 'ON' if profile.name in EXAMPLES_PROFILES else 'OFF',
        'PINEFORGE_ENABLE_COVERAGE': 'OFF',
        'PINEFORGE_STRICT_WARNINGS': 'OFF',
        'PINEFORGE_REQUIRE_ABI_RECEIPTS': 'ON',
        'PINEFORGE_VERSION_SOURCE': 'FILE',
    }
    if profile.live_runner:
        values['PINEFORGE_LIVE_TSAN'] = 'ON' if profile.thread_sanitizers else 'OFF'
    if profile.name in {'sanitizers', 'live-sanitizers'}:
        values['CMAKE_C_FLAGS_DEBUG'] = SANITIZER_DEBUG_INFO_FLAGS
        values['CMAKE_CXX_FLAGS_DEBUG'] = SANITIZER_DEBUG_INFO_FLAGS
    if cfg.curl_dir is not None:
        values['CURL_DIR'] = str(cfg.curl_dir)
    if cfg.ccache_path:
        values['CMAKE_C_COMPILER_LAUNCHER'] = cfg.ccache_path
        values['CMAKE_CXX_COMPILER_LAUNCHER'] = cfg.ccache_path
    return values


def cmake_configure_argv(cfg: VerifyConfig) -> list[str]:
    argv = ['cmake', '-S', str(cfg.source), '-B', str(cfg.build_dir)]
    generator = cfg.configure_generator
    if generator:
        argv += ['-G', generator]
    argv += [f'-D{key}={value}' for key, value in cmake_cache_definitions(cfg).items()]
    return argv


def parse_args(argv: list[str] | None, *, source: Path = ROOT) -> argparse.Namespace:
    parser = Parser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument(
        'profile', choices=PROFILES,
        help='release/debug keep tutorial ON and native OFF; '
             'sanitizers enable PUBLIC ASan/UBSan; native enables the live runner; '
             'live-sanitizers/live-tsan instrument every runner target and run all runner tests; '
             'kernel is native with the Pine source layer built OFF')
    parser.add_argument('--build-dir', type=Path, default=None,
                        help='default: <source>/build-ci-PROFILE')
    parser.add_argument('--jobs', type=int, default=DEFAULT_JOBS)
    parser.add_argument('--generator', default=None)
    parser.add_argument('--curl-dir', type=Path, default=None,
                        help='CURL CMake package dir (native WS-enabled curl install)')
    parser.add_argument('--ccache', action='store_true',
                        help='require installed ccache and bind CMAKE_*_COMPILER_LAUNCHER')
    parser.add_argument(
        '--shared-ccache', action='store_true',
        default=cmake_on(os.environ.get(SHARED_CCACHE_ENV)),
        help='use the inherited ccache remote store with a profile namespace')
    parser.add_argument('--require-websocket', action='store_true',
                        help='native/live-sanitizers/live-tsan: execute test_native_live_websocket and '
                             'refuse skip (77); automatic in runner sanitizer profiles while transport.cpp exists')
    parser.add_argument('--exclude-label', default=None,
                        help='exclude one CTest label; verify the run count against '
                             'CTest discovery with and without -LE; default: slow '
                             'for Debug build types except runner-only profiles '
                             '(currently debug and sanitizers); otherwise no exclusion; '
                             'slow names must belong to PINNED_SLOW_TEST_ROWS; '
                             'release shards also permit the pinned ci-script label')
    parser.add_argument('--ctest-shard', type=parse_ctest_shard, default=None, metavar='I/N',
                        help='run deterministic CTest shard I of N (1 <= I <= N <= 8); '
                             'all shards are required for a full verification')
    parser.add_argument('--shard-durations', type=parse_shard_durations, metavar='FILE',
                        help='balance CTest shards using a test/seconds TSV and print the plan; '
                             'defaults to one shard if --ctest-shard is omitted')
    parser.add_argument('--min-tests', type=int, default=None,
                        help='minimum executed CTest rows for full runs and Debug-build-type '
                             'profiles (ctest-floor); with a label exclusion also raises '
                             'the registration floor; other excluded profiles use only '
                             'the registration bound; skipped or not-run rows do not count '
                             'toward a Debug execution floor; '
                             'the defaults are the profiles\' own floors, held in '
                             'PRIVATE_FIXTURE_PROFILE_FLOORS for kernel and release '
                             '(the overlay-present full population, minus the pinned '
                             'private-fixture rows while the overlay is absent), in '
                             f'Profile.min_tests elsewhere, and at {LIVE_SANITIZERS_MIN_TESTS} '
                             f'(or {LIVE_SANITIZERS_MIN_TESTS - 1} without transport.cpp) for '
                             'the runner sanitizer profiles; explicit execution floors '
                             'are used verbatim')
    args = parser.parse_args(argv)
    if args.shard_durations is not None and args.ctest_shard is None:
        args.ctest_shard = CTestShard(1, 1)
    if args.build_dir is None:
        args.build_dir = default_build_dir(source, args.profile)
    return args


def validate_config(args: argparse.Namespace, *, source: Path = ROOT,
                    which: Callable[[str], str | None] = shutil.which) -> VerifyConfig:
    if not JOBS_MIN <= args.jobs <= JOBS_MAX:
        raise ConfigError(f'--jobs must be {JOBS_MIN}..{JOBS_MAX}')
    if args.require_websocket and args.profile not in {'native', 'live-sanitizers', 'live-tsan'}:
        raise ConfigError('--require-websocket is only valid with the native or '
                          'live-sanitizers or live-tsan profile')
    if args.profile in LIVE_ONLY_PROFILES and args.exclude_label is not None:
        raise ConfigError(f'{args.profile} must run every runner row; --exclude-label is invalid')
    if args.exclude_label is not None:
        label = args.exclude_label.strip()
        if not label or any(not (char.isalnum() or char in '_.-') for char in label):
            raise ConfigError('--exclude-label must be a simple CTest label')
        args.exclude_label = label
    exclude_label = (args.exclude_label if args.exclude_label is not None else
                     PROFILE[args.profile].exclude_label)
    if args.curl_dir is not None and not args.curl_dir.is_dir():
        raise ConfigError(f'--curl-dir is not a directory: {args.curl_dir}')
    if args.min_tests is not None and args.min_tests < 1:
        raise ConfigError('--min-tests must be at least 1')
    if args.ctest_shard is not None and args.ctest_shard.count > 1:
        if args.profile not in CTEST_SHARD_PROFILES:
            raise ConfigError('--ctest-shard with N > 1 requires release, debug, sanitizers, kernel, '
                              'native, live-sanitizers or live-tsan')
        if (exclude_label is not None and exclude_label != PROFILE[args.profile].exclude_label
                and not (args.profile == 'release' and exclude_label == CI_SCRIPT_LABEL)):
            raise ConfigError('--ctest-shard with N > 1 only permits the declared '
                              'Debug-build-type exclusion of label slow or the pinned '
                              'release ci-script exclusion')
        minimum = profile_min_tests(PROFILE[args.profile], source)
        if minimum is not None and args.min_tests is not None and args.min_tests < minimum:
            raise ConfigError('--ctest-shard must not lower the undivided profile floor '
                              f'of {minimum}')
    ccache_path = None
    if args.ccache or args.shared_ccache:
        found = which('ccache')
        if not found:
            option = '--shared-ccache' if args.shared_ccache else 'optional --ccache'
            raise ConfigError(f'{option} requires an installed ccache tool')
        ccache_path = str(Path(found).resolve())
    for tool in ('cmake', 'ctest', 'git'):
        if not which(tool):
            raise ConfigError(f'required tool not found: {tool}')
    build_dir = args.build_dir.expanduser()
    build_dir = build_dir.resolve() if build_dir.is_absolute() else (Path.cwd() / build_dir).resolve()
    source = source.resolve()
    if build_dir == source:
        raise ConfigError('--build-dir cannot be the source root')
    return VerifyConfig(
        profile=PROFILE[args.profile],
        source=source,
        build_dir=build_dir,
        jobs=args.jobs,
        generator=args.generator,
        curl_dir=args.curl_dir.resolve() if args.curl_dir is not None else None,
        ccache_path=ccache_path,
        shared_ccache=bool(args.shared_ccache),
        require_websocket=bool(args.require_websocket or
                               (args.profile in LIVE_ONLY_PROFILES and
                                (source / 'runner' / 'transport.cpp').is_file())),
        runner=default_runner,
        exclude_label=exclude_label,
        explicit_exclusion=args.exclude_label is not None,
        # The narrowed leg runs the release profile's pinned rows, the two-world row
        # and the rows that the overlay registers itself: its floor is the table's
        # `pinned` count (full minus absent), never the full one, held against the
        # pinned rows only (enforce_test_floor).
        min_tests=(args.min_tests if args.min_tests is not None else
                   PRIVATE_FIXTURE_PROFILE_FLOORS['release'][1]
                   if narrowed_private_release(args.profile, exclude_label) else
                   profile_min_tests(PROFILE[args.profile], source)),
        min_tests_explicit=args.min_tests is not None,
        ctest_shard=args.ctest_shard,
        shard_durations=args.shard_durations,
    )


def ctest_command(cfg: VerifyConfig, test_dir: Path, *, jobs: int, junit: bool,
                  index_file: Path | None = None) -> list[str]:
    argv = ['ctest', '--test-dir', str(test_dir), '--output-on-failure',
            '--no-tests=error', '--parallel', str(jobs)]
    # Explicit zero requests no default per-test deadline; a row's own
    # TIMEOUT property remains untouched.
    argv += ['--timeout', '0']
    if index_file is not None:
        # The numbers already account for -LE and refer to the full registry.
        argv += ['-I', str(index_file)]
    elif cfg.exclude_label:
        argv += ['-LE', cfg.exclude_label]
    if junit:
        argv += ['--output-junit', str(cfg.build_dir / 'ctest-junit.xml')]
    return argv


def default_runner(argv: list[str], *, extra_env: dict[str, str] | None = None,
                   combine_stderr: bool = True,
                   stream_output: bool = True) -> Completed:
    env = os.environ.copy()
    if extra_env:
        env.update(extra_env)
    stderr = subprocess.STDOUT if combine_stderr else subprocess.PIPE
    try:
        result = subprocess.run(
            argv, stdout=subprocess.PIPE, stderr=stderr, env=env)
    except OSError as error:
        return Completed(127, b'', str(error).encode())
    if stream_output and result.stdout:
        sys.stdout.buffer.write(result.stdout)
        sys.stdout.buffer.flush()
    return Completed(result.returncode, result.stdout or b'',
                     b'' if combine_stderr else (result.stderr or b''))


def compile_command_text(entry: dict) -> str:
    if 'command' in entry:
        return entry['command']
    return ' '.join(entry.get('arguments') or [])


def sanitizer_flag_on_library(build_dir: Path) -> bool:
    path = build_dir / 'compile_commands.json'
    if not path.is_file():
        raise RuntimeError('compile_commands.json missing; sanitizer PUBLIC flag cannot be verified')
    entries = json.loads(path.read_text())
    library = []
    for entry in entries:
        file = (entry.get('file') or '').replace('\\', '/')
        if not file.endswith('/src/matrix.cpp') and Path(file).name != 'matrix.cpp':
            continue
        if '/src/' in file or Path(file).parent.name == 'src':
            library.append(compile_command_text(entry))
    if not library:
        raise RuntimeError('compile_commands.json has no src/matrix.cpp entry')
    return all(SANITIZER_FLAG in command for command in library)


def ndebug_defined(argv: list[str]) -> bool:
    """Whether NDEBUG is defined once the compiler has read argv in order."""
    defined = False
    tokens = iter(argv)
    for token in tokens:
        if token in ('-D', '-U'):
            token += next(tokens, '')
        if token == '-DNDEBUG' or token.startswith('-DNDEBUG='):
            defined = True
        elif token == '-UNDEBUG':
            defined = False
    return defined


def compile_argv(entry: dict) -> list[str]:
    """One compile_commands.json entry's compiler argv."""
    return entry.get('arguments') or shlex.split(entry.get('command') or '')


def compile_unit(entry: dict) -> Path:
    """The translation unit one compile_commands.json entry compiles, resolved."""
    unit = Path(entry.get('file') or '')
    if not unit.is_absolute():
        unit = Path(entry.get('directory') or '.') / unit
    return unit.resolve()


def compile_target(entry: dict, argv: list[str]) -> str | None:
    """The CMake target one compile_commands.json entry builds an object for."""
    output = entry.get('output') or next(
        (value for flag, value in zip(argv, argv[1:]) if flag == '-o'), '')
    match = OBJECT_DIR.search(output)
    return match.group(1) if match else None


def runner_translation_units(source: Path) -> list[Path]:
    return sorted(unit for unit in (source / 'runner').rglob('*')
                  if unit.suffix.lower() in {'.c', '.cc', '.cpp', '.cxx'} and unit.is_file())


def runner_sanitizer_coverage(build_dir: Path, source: Path,
                              sanitizer_flag: str = SANITIZER_FLAG) -> list[str]:
    path = build_dir / 'compile_commands.json'
    if not path.is_file():
        raise RuntimeError('compile_commands.json missing; runner instrumentation cannot be verified')
    runner_build = (build_dir / 'runner').resolve()
    compiled = set()
    coverage = []
    for entry in json.loads(path.read_text()):
        argv = compile_argv(entry)
        output = entry.get('output') or next(
            (value for flag, value in zip(argv, argv[1:]) if flag == '-o'), '')
        object_path = Path(output)
        if not object_path.is_absolute():
            object_path = Path(entry.get('directory') or build_dir) / object_path
        if runner_build not in object_path.resolve().parents:
            continue
        unit = compile_unit(entry)
        target = compile_target(entry, argv)
        location = (str(unit.relative_to(source.resolve())) if unit.is_relative_to(source.resolve())
                    else f'{unit} (outside source tree)')
        label = f'{target}: {location}'
        disabled = any(flag.startswith('-fno-sanitize=') or
                       flag == '-fomit-frame-pointer' for flag in argv)
        if sanitizer_flag not in argv or '-fno-omit-frame-pointer' not in argv or disabled:
            instrumentation = 'ASan/UBSan' if sanitizer_flag == SANITIZER_FLAG else 'ThreadSanitizer'
            raise RuntimeError(f'runner compile lacks {instrumentation}/frame pointers: {label}')
        compiled.add(unit)
        coverage.append(label)
    required = {unit.resolve() for unit in runner_translation_units(source)}
    missing = required - compiled
    if not coverage or missing:
        raise RuntimeError('runner compile commands missing: ' +
                           ', '.join(os.path.relpath(unit, source.resolve())
                                     for unit in sorted(missing)))
    return sorted(coverage)


def example_targets_with_ndebug(build_dir: Path, source: Path) -> tuple[list[str], list[str]]:
    """The targets compile_commands.json builds from an examples/native source,
    and those built with NDEBUG.

    Every example checks its own results with assert(), and two of them are
    compiled twice: as their example_* executable (examples/native/) and as
    the MODULE the live runner dlopens (runner/CMakeLists.txt), which
    test_native_example_batch and test_native_example_selected drive. A
    compile that leaves NDEBUG defined turns every assert() in it into a no-op.
    """
    path = build_dir / 'compile_commands.json'
    if not path.is_file():
        raise RuntimeError("compile_commands.json missing; the examples' assert() state "
                           'cannot be verified')
    examples = (source / 'examples' / 'native').resolve()
    targets, with_ndebug = set(), set()
    for entry in json.loads(path.read_text()):
        unit = compile_unit(entry)
        if examples not in unit.parents:
            continue
        argv = compile_argv(entry)
        target = compile_target(entry, argv) or str(unit)
        targets.add(target)
        if ndebug_defined(argv):
            with_ndebug.add(target)
    if not targets:
        raise RuntimeError('compile_commands.json has no compile of an examples/native source')
    return sorted(targets), sorted(with_ndebug)


def include_search_path(argv: list[str], directory: Path) -> tuple[list[Path], list[Path]]:
    """Where one compile looks for a header: the extra directories of a
    "quoted" include (-iquote; the including file's own directory comes
    first), then those of every include (-I, then -isystem), in the compiler's
    order."""
    quote, ordinary, system = [], [], []
    tokens = iter(argv)
    for token in tokens:
        for flag, found in (('-iquote', quote), ('-isystem', system), ('-I', ordinary)):
            if token == flag:
                value = next(tokens, '')
            elif token.startswith(flag):
                value = token[len(flag):]
            else:
                continue
            found.append(directory / value)
            break
    return quote, ordinary + system


def archive_inputs(source: Path, build_dir: Path, target: str) -> list[Path]:
    """Every file of the source or the build tree that the compiles of target's objects read.

    That is each translation unit compile_commands.json compiles into target,
    and every header they reach through #include that resolves inside either
    tree -- the pineforge/version.h CMake generates into the build tree
    included, wherever that tree lives: a "quoted" include is looked up beside
    the including file first, then in the compile's -iquote, -I and -isystem
    directories; an <angled> one in the last two. A header outside both trees
    (the standard library, a system Eigen) is neither an input nor followed.
    The scan reads #include lines as text: one under a false #if still counts,
    one spelled through a macro is not followed, and a header reached from
    several units is read with the first one's search path (an archive's units
    share theirs).
    """
    path = build_dir / 'compile_commands.json'
    if not path.is_file():
        raise RuntimeError(f'compile_commands.json missing; the inputs of {target} cannot be listed')
    trees = (source.resolve(), build_dir.resolve())

    def in_trees(candidate: Path) -> bool:
        return any(tree in candidate.parents for tree in trees)

    units = []
    for entry in json.loads(path.read_text()):
        argv = compile_argv(entry)
        if compile_target(entry, argv) == target:
            directory = Path(entry.get('directory') or build_dir)
            units.append((compile_unit(entry), include_search_path(argv, directory)))
    if not units:
        raise RuntimeError(f'compile_commands.json has no compile command of target {target}')
    read, includes = set(), {}
    for unit, (quote_dirs, dirs) in units:
        pending = [unit]
        while pending:
            current = pending.pop()
            if current in read:
                continue
            read.add(current)
            if current not in includes:
                includes[current] = INCLUDE_DIRECTIVE.findall(current.read_text(errors='replace'))
            for kind, name in includes[current]:
                search = [current.parent, *quote_dirs, *dirs] if kind == '"' else dirs
                found = next((candidate for candidate in (directory / name for directory in search)
                              if candidate.is_file()), None)
                if found is not None and in_trees(found.resolve()):
                    pending.append(found.resolve())
    return sorted(path for path in read if in_trees(path))


def stale_archive_sources(source: Path, archive: Path) -> list[str]:
    """The files the archive <build>/lib/lib<target>.a is compiled from that are newer than it.

    An archive's inputs are what its own compiles read (archive_inputs), not
    every file under src/, include/ and CMakeLists.txt: the kernel profile's
    archives never compile src/source/ or src/compat/pine/, and no archive
    compiles a header only an example or a test includes, so an edit to one of
    those rebuilds no archive and is no sign of a stale build. A change to
    CMakeLists.txt that matters reaches the archive as a changed compile.
    """
    if not archive.is_file():
        raise RuntimeError(f'full build did not produce {archive}')
    named = re.fullmatch(r'lib(.+)\.a', archive.name)
    if named is None:
        raise RuntimeError(f'{archive} is not a static archive named lib<target>.a')
    newest = archive.stat().st_mtime
    source = source.resolve()
    return [str(path.relative_to(source)) if source in path.parents else str(path)
            for path in archive_inputs(source, archive.parent.parent, named.group(1))
            if path.stat().st_mtime > newest]


def smoke_prefix(cache: dict[str, str], install_prefix: Path) -> str:
    parts = [str(install_prefix)]
    extra = cache.get('CMAKE_PREFIX_PATH')
    if extra:
        for item in extra.split(';'):
            if item and item not in parts:
                parts.append(item)
    eigen = cache.get('Eigen3_DIR')
    if eigen and eigen not in parts:
        parts.append(eigen)
    return ';'.join(parts)


def pinned_object_present(source: Path, runner: Runner, commit: str = BASE_COMMIT) -> bool:
    result = call_runner(
        runner, ['git', '-C', str(source), 'cat-file', '-e', commit + '^{commit}'],
        stream_output=False)
    return result.returncode == 0


def tool_version_commands(cfg: VerifyConfig) -> list[list[str]]:
    commands = [
        ['cmake', '--version'],
        ['ctest', '--version'],
        ['git', '--version'],
        [sys.executable, '--version'],
    ]
    compiler = shutil.which('c++') or shutil.which('clang++') or shutil.which('g++')
    if compiler:
        commands.append([compiler, '--version'])
    if cfg.ccache_path:
        commands.append([cfg.ccache_path, '--version'])
    return commands


def utc_stamp() -> str:
    return time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())


def stage_rc(stage: dict) -> str:
    return '-' if stage['exitCode'] is None else str(stage['exitCode'])


class Driver:
    def __init__(self, cfg: VerifyConfig):
        self.cfg = cfg
        self.narrowed = cfg.narrowed
        self.own_overlay_rows: 'frozenset[str] | None' = None
        self.lab_only_tests = False
        self.corpus_inputs: set[str] = set()
        self.logs = cfg.build_dir / 'ci-logs'
        self.install_prefix = cfg.build_dir / 'ci-install'
        self.smoke_dir = cfg.build_dir / 'ci-smoke'
        self.summary_path = cfg.build_dir / 'ci-summary.json'
        self.failures: list[dict] = []
        self.stages: list[dict] = []
        self.test_report = 'tests: not run'
        self.expected_version = expected_version(cfg.source)
        self.actual_version: str | None = None
        self.abi_action = 'not-started'
        self.abi_prior_action = 'not-started'
        self.abi_v13_action = 'not-started'
        self.abi_v14_action = 'not-started'
        self.abi_v15_frozen_action = 'not-started'
        self.abi_v16_frozen_action = 'not-started'
        self.abi_v18_frozen_action = 'not-started'
        self.disk_samples: list[dict] = []
        self.disk_stop = threading.Event()
        self.disk_thread: threading.Thread | None = None
        self.disk_last_output: float | None = None
        self.summary: dict = {
            'schemaVersion': SCHEMA,
            'status': 'incomplete',
            'profile': cfg.profile.name,
            'source': str(cfg.source),
            'buildDir': str(cfg.build_dir),
            'installPrefix': str(self.install_prefix),
            'smokeDir': str(self.smoke_dir),
            'jobs': cfg.jobs,
            'generator': cfg.generator,
            'ccache': cfg.ccache_path,
            'requireWebsocket': cfg.require_websocket,
            'curlDir': str(cfg.curl_dir) if cfg.curl_dir else None,
            'minTests': cfg.min_tests,
            'excludeLabel': cfg.exclude_label,
            'ctestRegistered': None,
            'ctestSelected': None,
            # Rows that ran, the floor's count; CTest's own count; the rows
            # it did not run, listed beside ctestRows and never counted.
            'ctestRows': None,
            'ctestTotal': None,
            'ctestSkipped': None,
            'ctestNotRun': None,
            'ctestDisabled': None,
            'versionSource': 'FILE',
            'cmakeDefinitions': cmake_cache_definitions(cfg),
            'expectedVersion': self.expected_version,
            'actualVersion': None,
            'exitCode': None,
            'abi': {'action': self.abi_action},
            'abiPrior': {'action': self.abi_prior_action},
            'abiV13': {'action': self.abi_v13_action},
            'abiV14': {'action': self.abi_v14_action},
            'abiV15Frozen': {'action': self.abi_v15_frozen_action},
            'abiV16Frozen': {'action': self.abi_v16_frozen_action},
            'abiV18Frozen': {'action': self.abi_v18_frozen_action},
            'stages': self.stages,
            'failures': self.failures,
        }
        if cfg.ctest_shard is not None:
            self.summary.update({
                'ctestShard': {'index': cfg.ctest_shard.index, 'count': cfg.ctest_shard.count},
                'ctestRegisteredNames': None,
                'ctestRegistrySha256': None,
                'ctestExcludedNames': [],
                'ctestUnshardedSelected': None,
                'ctestUnshardedSelectedNames': None,
                'ctestPrivateFixturesOverlay': private_fixtures_overlay(),
                'ctestRan': None,
            })

    @contextmanager
    def timed_stage(self, name: str, argv: list[str], *,
                    extra_env: dict[str, str] | None = None) -> Iterator[tuple[dict, Path]]:
        log = self.logs / f'{name}.log'
        log.parent.mkdir(parents=True, exist_ok=True)
        started = time.monotonic()
        stage = {
            'name': name, 'argv': argv, 'exitCode': None,
            'status': 'running', 'log': str(log.relative_to(self.cfg.build_dir)),
            'extraEnvKeys': sorted(extra_env) if extra_env else [],
            'started': utc_stamp(), 'ended': None, 'seconds': 0.0,
        }
        if self.cfg.stream_output:
            print(f"ci_verify: {name}: start {stage['started']}", flush=True)
        try:
            yield stage, log
        finally:
            stage['seconds'] = round(time.monotonic() - started, 3)
            stage['ended'] = utc_stamp()
            if self.cfg.stream_output:
                print(f"ci_verify: {name}: end {stage['ended']} "
                      f"rc={stage_rc(stage)} seconds={stage['seconds']:.3f}", flush=True)

    def shared_stage(self, name: str) -> bool:
        """Only shard 1 proves this stage; a deferral is never a passed check."""
        if name not in CTEST_SHARED_STAGES:
            raise ValueError('stage is not in the documented shard 1 table: ' + name)
        shard = self.cfg.ctest_shard
        if shard is None or shard.index == 1:
            return True
        with self.timed_stage(name, []) as (stage, log):
            log.write_text('Deferred to shard 1; this shard did not execute the check.\n')
            stage.update(status='deferred', ownerShard=1,
                         reason='shared stage; requires shard 1 result')
        self.stages.append(stage)
        self.write_summary()
        return False

    def print_disk_telemetry(self, observation: dict) -> str | None:
        if not self.cfg.stream_output:
            return None
        try:
            print('ci_verify: disk telemetry: ' + json.dumps(observation, sort_keys=True),
                  flush=True)
        except Exception as error:
            # Only observer output is optional; verification errors still propagate.
            return f'{type(error).__name__}: {error}'
        return None

    def sample_disk(self, label: str) -> None:
        started = time.monotonic()
        sample = {'label': label, 'unixSeconds': time.time(), 'monotonicSeconds': started,
                  'path': str(self.cfg.build_dir)}
        try:
            usage = shutil.disk_usage(self.cfg.build_dir)
            sample.update(totalBytes=usage.total, usedBytes=usage.used, freeBytes=usage.free)
        except Exception as error:
            sample['error'] = str(error)
        if label != 'finish' and (self.disk_last_output is None
                                  or started - self.disk_last_output >= 10):
            self.disk_last_output = started
            output_error = self.print_disk_telemetry({
                **sample, 'event': 'sample',
                'totalBytes': sample.get('totalBytes', 'unavailable'),
                'usedBytes': sample.get('usedBytes', 'unavailable'),
                'freeBytes': sample.get('freeBytes', 'unavailable'),
            })
            if output_error is not None:
                sample['stdoutError'] = output_error
        try:
            with open(self.logs / 'disk-telemetry.log', 'a', encoding='utf-8') as stream:
                stream.write(json.dumps(sample, sort_keys=True) + '\n')
        except Exception as error:
            sample['logError'] = str(error)
        sample['observerSeconds'] = time.monotonic() - started
        self.disk_samples.append(sample)

    def start_disk_telemetry(self) -> None:
        if self.cfg.profile.name not in {'sanitizers', 'live-sanitizers'}:
            return
        self.summary['diskTelemetry'] = {
            'observationsComplete': False, 'intervalSeconds': 5,
            'stdoutIntervalSeconds': 10,
            'scope': 'build filesystem used/free bytes; sampled extrema, not continuous peaks',
            'log': 'ci-logs/disk-telemetry.log'}
        self.sample_disk('start')

        def observe() -> None:
            while not self.disk_stop.wait(5):
                self.sample_disk('interval')

        try:
            self.disk_thread = threading.Thread(target=observe, name='ci-disk-observer', daemon=True)
            self.disk_thread.start()
        except Exception as error:
            self.summary['diskTelemetry']['observerError'] = f'{type(error).__name__}: {error}'
            self.disk_thread = None

    def finish_disk_telemetry(self) -> None:
        telemetry = self.summary.get('diskTelemetry')
        if telemetry is None or 'sampleCount' in telemetry:
            return
        if self.disk_thread is not None:
            self.disk_stop.set()
            try:
                self.disk_thread.join()
            except Exception as error:
                telemetry['observerError'] = f'{type(error).__name__}: {error}'
            self.disk_thread = None
        self.sample_disk('finish')
        valid = [sample for sample in self.disk_samples if 'freeBytes' in sample]
        gaps = [right['monotonicSeconds'] - left['monotonicSeconds']
                for left, right in zip(self.disk_samples, self.disk_samples[1:])]
        telemetry.update({
            'observationsComplete': 'observerError' not in telemetry and all(
                'error' not in sample and 'logError' not in sample and 'stdoutError' not in sample
                for sample in self.disk_samples),
            'sampleCount': len(self.disk_samples),
            'validSampleCount': len(valid),
            'unavailableSampleCount': len(self.disk_samples) - len(valid),
            'start': self.disk_samples[0], 'finish': self.disk_samples[-1],
            'sampledMinimum': min(valid, key=lambda sample: sample['freeBytes']) if valid else None,
            'sampledMaximumUsed': max(valid, key=lambda sample: sample['usedBytes']) if valid else None,
            'largestIntervalSeconds': max(gaps) if gaps else None,
            'observerSeconds': sum(sample['observerSeconds'] for sample in self.disk_samples),
        })
        output_error = self.print_disk_telemetry({
            'event': 'summary', 'path': str(self.cfg.build_dir),
            'scope': telemetry['scope'],
            'sampleCount': len(self.disk_samples), 'validSampleCount': len(valid),
            'unavailableSampleCount': len(self.disk_samples) - len(valid),
            'sampledMaximumUsedBytes': max(sample['usedBytes'] for sample in valid)
                                      if valid else 'unavailable',
            'sampledMinimumFreeBytes': min(sample['freeBytes'] for sample in valid)
                                      if valid else 'unavailable',
            'largestIntervalSeconds': max(gaps) if gaps else 'unavailable',
            'observationsComplete': telemetry['observationsComplete'],
            'observerError': telemetry.get('observerError'),
        })
        if output_error is not None:
            telemetry.update(observationsComplete=False, stdoutError=output_error)

    def discover_ctest_shard(self, test_dir: Path, all_rows: Completed,
                             selected_rows: Completed) -> CTestShardDiscovery | None:
        try:
            if all_rows.returncode or selected_rows.returncode:
                raise ValueError('CTest discovery command failed')
            registry = ctest_registry(all_rows.stdout + all_rows.stderr)
            selection = ctest_registry(selected_rows.stdout + selected_rows.stderr)
            label_selected = set(selection)
            if not label_selected <= set(registry):
                raise ValueError('label-selected CTest names are outside the registry')
            shard = self.cfg.ctest_shard
            if (shard.count > 1 and self.cfg.exclude_label is not None
                    and self.cfg.exclude_label != self.cfg.profile.exclude_label
                    and not (self.cfg.profile.name == 'release'
                             and self.cfg.exclude_label == CI_SCRIPT_LABEL)):
                raise ValueError('ctest-shard-union/v1 only permits the declared '
                                 'Debug-build-type exclusion or the pinned '
                                 'release ci-script exclusion')
            excluded = ()
            if self.cfg.exclude_label:
                labelled = self.invoke(
                    'ctest-list-excluded',
                    ['ctest', '--test-dir', str(test_dir), '-N', '-L', self.cfg.exclude_label],
                    stream_output=False)
                if labelled.returncode:
                    raise ValueError('CTest excluded-label discovery command failed')
                excluded = ctest_registry(labelled.stdout + labelled.stderr)
            if self.narrowed:
                # The private leg: its pinned rows and those that the overlay
                # registers, every other row left to the release run without it.
                private = self.private_selection(registry, 'ctest-shard-discovery')
                if private is None:
                    return None
                selection = private
                excluded = tuple(name for name in registry if name not in set(private))
            self.summary['ctestExcludedNames'] = sorted(excluded)
            if (not set(excluded) <= set(registry)
                    or set(selection) != set(registry) - set(excluded)):
                raise ValueError('CTest selection must equal the registry minus labelled exclusions')
            if (self.cfg.exclude_label == CI_SCRIPT_LABEL
                    and set(excluded) != PINNED_CI_SCRIPT_TEST_ROWS):
                raise ValueError('CTest ci-script exclusions must equal the pinned CI-script rows')
            if shard.count > 1 and self.cfg.exclude_label == 'slow':
                unpinned = sorted(set(excluded) - PINNED_SLOW_TEST_ROWS)
                if unpinned:
                    raise ValueError('CTest excluded unpinned slow rows: ' + ', '.join(unpinned))
            if self.cfg.shard_durations is None:
                partitions = ctest_partitions(selection, shard.count)
            else:
                labelled = self.invoke(
                    'ctest-list-serial',
                    ['ctest', '--test-dir', str(test_dir), '-N', '-L', '^serial-slice$'],
                    stream_output=False)
                if labelled.returncode:
                    raise ValueError('CTest serial-slice discovery command failed')
                output = labelled.stdout + labelled.stderr
                serial = () if ctest_list_count(output) == 0 else ctest_registry(output)
                # All shards must use the same --jobs, including discovery before
                # the build. A local CTest concurrency limit cannot change ownership.
                partitions = timed_ctest_partitions(
                    selection, shard.count, self.cfg.shard_durations,
                    set(serial).intersection(selection), jobs=self.cfg.jobs)
            selected = partitions[shard.index - 1]
            self.summary.update({
                'ctestRegistered': len(registry),
                'ctestRegisteredNames': sorted(registry),
                'ctestRegistrySha256': ctest_registry_sha256(registry),
                'ctestUnshardedSelected': len(selection),
                'ctestUnshardedSelectedNames': sorted(selection),
                'ctestSelected': len(selected),
            })
            listing = ['ctest', '--test-dir', str(test_dir), '-N']
            if self.cfg.exclude_label:
                listing += ['-LE', self.cfg.exclude_label]
            discovered = self.invoke('ctest-list-shard', listing, stream_output=False)
            listed = (ctest_registry_numbers(discovered.stdout + discovered.stderr)
                      if not discovered.returncode else {})
            # Remove only known peers so an unexpected row still fails discovery.
            wanted = set(selected)
            others = label_selected - wanted
            if listed.keys() - others != wanted:
                raise ValueError('CTest shard filter lost or added a row')
            index_file = None
            if shard.count != 1 or self.narrowed:
                # CTest -I reads Start,End,Stride followed by individual test
                # numbers. A singleton range includes exactly the first row.
                first, *rest = sorted(listed[name] for name in selected)
                index_file = self.cfg.build_dir / 'ctest-shard-indices.txt'
                index_file.write_text(','.join(map(str, (first, first, 1, *rest))) + '\n',
                                      encoding='ascii')
        except (OSError, ValueError) as error:
            self.fail_stage('ctest-shard-discovery', str(error))
            return None
        return CTestShardDiscovery(registry, selection, tuple(excluded), selected, index_file)

    def run_sharded_ctest(self, test_dir: Path, jobs: int, all_rows: Completed,
                          selected_rows: Completed,
                          discovery: CTestShardDiscovery | None = None) -> Completed | None:
        if discovery is None:
            discovery = self.discover_ctest_shard(test_dir, all_rows, selected_rows)
        if discovery is None:
            return None
        registry, selection = discovery.registry, discovery.selection
        excluded, selected = discovery.excluded, discovery.selected
        shard = self.cfg.ctest_shard
        command = ctest_command(self.cfg, test_dir, jobs=jobs,
                                junit=ctest_supports_junit(self.cfg.runner),
                                index_file=discovery.index_file)
        ran = self.invoke('ctest', command, extra_env=self.sanitizer_env())
        self.test_report = ctest_report(ran.stdout + ran.stderr)
        try:
            evidence = ctest_shard_evidence(ran.stdout + ran.stderr, selected)
        except ValueError as error:
            self.fail_stage('ctest-shard-accounting', str(error))
            return ran
        self.summary['ctestRan'] = evidence['ran']
        if shard.count == 1:
            self.enforce_test_floor(ran, registered=len(registry), selected=len(selection),
                                    registered_names=frozenset(registry),
                                    excluded_names=frozenset(excluded))
            if self.cfg.min_tests is None:
                self.pass_stage('ctest-floor', 'no execution floor configured; '
                                'the complete 1/1 name set was accounted')
        else:
            self.enforce_sharded_test_floor(ran, registry, selection, selected)
        self.pass_stage(
            'ctest-shard-accounting',
            f'shard {shard.index}/{shard.count}: {len(selected)} result names exactly '
            f'match discovery; registry {len(registry)} sha256 '
            + self.summary['ctestRegistrySha256'])
        return ran

    def live_test_inventory(self, test_dir: Path) -> Completed | None:
        inventory = self.invoke(
            'live-test-inventory', ['ctest', '--test-dir', str(test_dir), '--show-only=json-v1'],
            stream_output=False)
        try:
            names = {test['name'] for test in json.loads(inventory.stdout)['tests']}
            required = {'native_live_help', 'test_live_json',
                        'test_native_live_startup', 'test_native_live_store',
                        'test_native_live_routing',
                        'test_native_example_batch', 'test_native_example_selected',
                        'test_native_live_equivalence_split'}
            if (self.cfg.source / 'runner' / 'transport.cpp').is_file():
                required.add('test_native_live_websocket')
            required.update(runner_e2e_test_names(self.cfg.source))
            elsewhere = {X86_LINUX_RUNNER_ROW} - names if not on_x86_linux() else set()
            required -= elsewhere
            if inventory.returncode != 0 or required - names:
                raise ValueError('missing runner CTest rows: ' + ', '.join(sorted(required - names)))
        except (KeyError, TypeError, ValueError) as error:
            self.fail_stage('live-test-inventory-required', str(error))
            return None
        self.pass_stage('live-test-inventory-required',
                        'all required runner rows registered: ' + ', '.join(sorted(names))
                        + ''.join(f'; {name} is not asked for here, it is registered on x86 Linux alone'
                                  for name in elsewhere))
        return inventory

    def build_inventory(self, test_dir: Path, registry: tuple[str, ...],
                        selected: tuple[str, ...], *, after: bool = False) -> dict | None:
        suffix = '-after' if after else ''
        inventory = self.invoke(
            'ctest-build-inventory' + suffix,
            ['ctest', '--test-dir', str(test_dir), '--show-only=json-v1'], stream_output=False)
        try:
            if inventory.returncode:
                raise ValueError('CTest build inventory command failed')
            owner = self.cfg.ctest_shard is None or self.cfg.ctest_shard.index == 1
            gates = ((self.cfg.build_dir / 'bin/test_native_live_websocket',)
                     if owner and self.cfg.require_websocket else ())
            return ctest_build_inventory(
                inventory.stdout, self.cfg.build_dir, registry, selected,
                include_install=owner, required_outputs=gates)
        except (OSError, KeyError, TypeError, ValueError) as error:
            self.fail_stage('ctest-build-coverage' if after else 'ctest-build-mapping', str(error))
            return None

    def enforce_sharded_test_floor(self, ran: Completed, registry: tuple[str, ...],
                                   selection: tuple[str, ...],
                                   selected: tuple[str, ...]) -> None:
        """Global floors bind the registry; every local selected row is accounted."""
        rows = ctest_rows(ran.stdout + ran.stderr)  # already checked by name
        self.summary.update({
            'ctestTotal': rows.total, 'ctestRows': rows.ran,
            'ctestSkipped': list(rows.skipped), 'ctestNotRun': list(rows.not_run),
            'ctestDisabled': list(rows.disabled),
        })
        overlay = private_fixtures_overlay()
        if overlay:
            self.reject_private_fixture_skips(
                rows, output=ran.stdout + ran.stderr, registered_names=frozenset(registry),
                selected_names=frozenset(selected),
                excluded_names=frozenset(self.summary['ctestExcludedNames']))
        stage = 'ctest-floor'
        pinned = frozenset()
        absent = self.cfg.profile.name in PRIVATE_FIXTURE_PROFILE_FLOORS and not overlay
        if not overlay and (self.cfg.exclude_label or self.cfg.min_tests is not None):
            pinned = self.pinned_private_fixture_rows(stage)
            if pinned is None:
                return
        if set(selection) != set(registry) - set(self.summary['ctestExcludedNames']):
            self.fail_stage(stage, 'CTest selection must equal the registry minus labelled exclusions')
        if self.cfg.exclude_label:
            minimum = max(EXCLUDED_REGISTERED_MIN.get(self.cfg.profile.name, 0),
                          self.cfg.min_tests or 0)
            if len(registry) < minimum:
                self.fail_stage(stage, f'CTest registered {len(registry)} rows, below the '
                                f'PR registration floor of {minimum}')
            if not 0 < len(selection) < len(registry):
                self.fail_stage(stage, f'CTest registered {len(registry)} rows and selected '
                                f'{len(selection)}; expected a nonempty '
                                f'{self.cfg.exclude_label} exclusion')
        if self.cfg.min_tests is not None:
            capacity = len(registry) - len(set(registry) & pinned)
            if capacity < self.cfg.min_tests:
                self.fail_stage(stage, f'CTest registry can run {capacity} rows, below '
                                f'the floor of {self.cfg.min_tests} for the '
                                f'{self.cfg.profile.name} profile')
        if absent:
            did_not_skip = (set(selected) & pinned) - set(rows.skipped)
            if did_not_skip:
                self.fail_stage(stage, 'pinned rows that ran: ' + ', '.join(sorted(did_not_skip))
                                + '; every selected pinned private-fixture row must skip '
                                'without the overlay')
        allowed = (set(permitted_exclusion_skips(pinned, sys.platform))
                   if self.cfg.exclude_label else set())
        if not overlay:
            allowed.update(pinned)
            if self.cfg.min_tests is not None and not self.cfg.exclude_label:
                allowed.add(WEBSOCKET_SKIP_ROW)
        check_skips = overlay or bool(self.cfg.exclude_label) or self.cfg.min_tests is not None
        unpermitted = set(rows.skipped) - allowed if check_skips else set()
        if (rows.not_run or rows.disabled or unpermitted
                or rows.ran + len(rows.skipped) != len(selected)):
            self.fail_stage(stage, f'CTest shard selected {len(selected)}, ran {rows.ran} '
                            f'with {len(rows.skipped)} skips; ran + permitted skips must '
                            f'equal the shard selection{rows.not_counted()}'
                            + ('; unpermitted skips: ' + ', '.join(sorted(unpermitted))
                               if unpermitted else ''))
        if not any(failure['stage'] == stage for failure in self.failures):
            self.pass_stage(stage, f'global registry {len(registry)}, unsharded selection '
                            f'{len(selection)}, shard selection {len(selected)} = '
                            f'{rows.ran} ran + {len(rows.skipped)} permitted skips; '
                            f'global floor {self.cfg.min_tests}')

    def write_summary(self) -> None:
        self.summary['abi'] = {'action': self.abi_action}
        self.summary['abiPrior'] = {'action': self.abi_prior_action}
        self.summary['abiV13'] = {'action': self.abi_v13_action}
        self.summary['abiV14'] = {'action': self.abi_v14_action}
        self.summary['abiV15Frozen'] = {'action': self.abi_v15_frozen_action}
        self.summary['abiV16Frozen'] = {'action': self.abi_v16_frozen_action}
        self.summary['abiV18Frozen'] = {'action': self.abi_v18_frozen_action}
        self.summary['actualVersion'] = self.actual_version
        self.summary['stages'] = self.stages
        self.summary['failures'] = self.failures
        self.summary_path.parent.mkdir(parents=True, exist_ok=True)
        self.summary_path.write_text(json.dumps(self.summary, indent=2, sort_keys=True) + '\n')

    def invoke(self, name: str, argv: list[str], *, extra_env: dict[str, str] | None = None,
               combine_stderr: bool = True,
               stream_output: bool | None = None, accept_skip: bool = False) -> Completed:
        if self.cfg.profile.thread_sanitizers and name in {'ctest', 'native-help', 'require-websocket'}:
            argv = ['setarch', os.uname().machine, '-R', *argv]
        if self.cfg.ccache_path:
            extra_env = {**(extra_env or {}), **ccache_environment(self.cfg)}
        with self.timed_stage(name, list(map(str, argv)), extra_env=extra_env) as (stage, log):
            header = '+ ' + shlex.join(map(str, argv)) + '\n'
            self.stages.append(stage)
            log.write_text(header)
            self.write_summary()
            stream = self.cfg.stream_output if stream_output is None else stream_output
            if stream:
                print(f'ci_verify: {name}: {shlex.join(map(str, argv))}', flush=True)
            try:
                result = call_runner(
                    self.cfg.runner, list(map(str, argv)), extra_env=extra_env,
                    combine_stderr=combine_stderr, stream_output=stream)
            except Exception as error:
                result = Completed(1, b'', str(error).encode())
            body = result.stdout + (b'' if not result.stderr else b'\n' + result.stderr)
            log.write_bytes(header.encode() + body)
            # A source guard that reads a private fixture input may exit 77 with
            # the pinned literal naming the missing path (the absent-overlay
            # contract).  The literal is required: a bare 77 without it stays a
            # failure, so the skip can never become a silent pass.
            skipped = (accept_skip and result.returncode == 77
                       and PRIVATE_FIXTURE_SKIP_LITERAL.encode() in body)
            if skipped and self.cfg.ctest_shard is not None and self.cfg.ctest_shard.count > 1:
                skipped = (name in CTEST_ABSENT_SKIP_STAGES and re.search(
                    r'^SKIP private fixtures not present: [^\r\n]+$',
                    body.decode('utf-8', 'replace'), re.MULTILINE) is not None)
            stage.update({
                'exitCode': result.returncode,
                'status': 'skipped' if skipped else ('passed' if result.returncode == 0
                                                     else 'failed'),
            })
        stage['durationSeconds'] = stage['seconds']
        if skipped:
            reason = next((line for line in body.decode('utf-8', 'replace').splitlines()
                           if PRIVATE_FIXTURE_SKIP_LITERAL in line), '')
            print(f'ci_verify: {name}: skipped (exit 77): {reason}', flush=True)
        if result.returncode != 0 and not skipped:
            failure = {
                'stage': name,
                'exitCode': result.returncode,
                'log': stage['log'],
            }
            if name == 'private-fixture-paths':
                # Preserve the checker's revision and missing input in the summary.
                failure['error'] = stage['error'] = body.decode('utf-8', 'replace').strip()
            self.failures.append(failure)
        self.write_summary()
        return result

    def fail_stage(self, name: str, message: str, *, argv: list[str] | None = None) -> None:
        with self.timed_stage(name, argv or []) as (stage, log):
            log.write_text(message + '\n')
            stage.update(exitCode=1, status='failed', error=message)
        self.stages.append(stage)
        self.failures.append({
            'stage': name, 'exitCode': 1, 'error': message,
            'log': stage['log'],
        })
        self.write_summary()

    def pass_stage(self, name: str, message: str, *, argv: list[str] | None = None) -> None:
        with self.timed_stage(name, argv or []) as (stage, log):
            log.write_text(message + '\n')
            stage.update(exitCode=0, status='passed')
        self.stages.append(stage)
        self.write_summary()

    def sanitizer_env(self) -> dict[str, str] | None:
        if self.cfg.profile.thread_sanitizers:
            return {'TSAN_OPTIONS': 'halt_on_error=1:second_deadlock_stack=1'}
        return dict(SANITIZER_RUN_ENV) if self.cfg.profile.sanitizers else None

    def collect_tool_versions(self) -> bool:
        with self.timed_stage('tool-versions', ['tool-versions']) as (stage, log):
            chunks = []
            failed = False
            for argv in tool_version_commands(self.cfg):
                result = call_runner(
                    self.cfg.runner, argv, stream_output=False)
                chunks.append('+ ' + shlex.join(argv))
                chunks.append((result.stdout + result.stderr).decode('utf-8', 'replace'))
                if result.returncode != 0 and Path(argv[0]).name in {'cmake', 'ctest', 'git'}:
                    failed = True
            log.write_text('\n'.join(chunks) + '\n')
            stage.update(exitCode=1 if failed else 0, status='failed' if failed else 'passed')
        self.stages.append(stage)
        if failed:
            self.failures.append({'stage': 'tool-versions', 'exitCode': 1})
        self.write_summary()
        return not failed

    def ensure_corpus_submodule(self) -> bool:
        """Materialize the exact corpus gitlink before sweep-adjacent CI.

        The corpus is a private repository: this needs a right to read it, or a
        checkout at that commit that is there already and stays as it is."""
        update = [
            'git', '-C', str(self.cfg.source), 'submodule', 'update', '--init', '--checkout',
            '--depth', '1', '--', 'corpus',
        ]
        if self.invoke('corpus-submodule-init', update).returncode != 0:
            return False
        status = self.invoke(
            'corpus-submodule-status',
            ['git', '-C', str(self.cfg.source), 'submodule', 'status', '--', 'corpus'])
        if status.returncode != 0:
            return False
        value = status.stdout.decode('utf-8', 'replace').strip()
        if not value or value[0] in '-+':
            self.fail_stage(
                'corpus-submodule-pin',
                'corpus submodule is absent or not at the recorded gitlink: ' + repr(value),
                argv=['git', 'submodule', 'status', '--', 'corpus'])
            return False
        self.pass_stage('corpus-submodule-pin', value,
                        argv=['git', 'submodule', 'status', '--', 'corpus'])
        return self.pull_corpus_inputs(runner_corpus_inputs(self.cfg))

    def pull_corpus_inputs(self, files: set[str]) -> bool:
        """A runner and a configured test may require the same LFS object."""
        missing = files - self.corpus_inputs
        if not missing:
            return True
        stage = 'corpus-registered-feed' if self.corpus_inputs else 'corpus-live-feed'
        feed = self.invoke(stage, [
            'git', '-C', str(self.cfg.source / 'corpus'), 'lfs', 'pull',
            '--include=' + ','.join(sorted(missing)), '--exclude='])
        if feed.returncode:
            return False
        self.corpus_inputs.update(missing)
        return True

    def ensure_corpus_inputs(self, test_dir: Path, build_inventory: dict | None) -> bool:
        """Pull the union of the registered rows' corpus-relative LFS inputs."""
        if build_inventory is not None:
            properties = (row['properties'] for row in build_inventory['rowInputs'].values())
        else:
            inventory = self.invoke(
                'corpus-test-inventory', ['ctest', '--test-dir', str(test_dir), '--show-only=json-v1'],
                combine_stderr=False, stream_output=False)
            if inventory.returncode:
                return False
            properties = ({prop['name']: prop['value'] for prop in row.get('properties', ())}
                          for row in json.loads(inventory.stdout)['tests'])
        prefix = 'corpus-lfs:'
        files = {label[len(prefix):] for props in properties
                 for label in _ctest_json_strings(props.get('LABELS', [])) if label.startswith(prefix)}
        return self.pull_corpus_inputs(files)

    def verify_configured_profile(self, cache: dict[str, str]) -> str | None:
        profile = self.cfg.profile
        if cache.get('CMAKE_BUILD_TYPE') != profile.build_type:
            return (f'CMAKE_BUILD_TYPE expected {profile.build_type!r} '
                    f'got {cache.get("CMAKE_BUILD_TYPE")!r}')
        if cache.get('PINEFORGE_VERSION_SOURCE') != 'FILE':
            return (f'PINEFORGE_VERSION_SOURCE expected FILE '
                    f'got {cache.get("PINEFORGE_VERSION_SOURCE")!r}')
        if cache.get('Python3_EXECUTABLE') != sys.executable:
            return (f'Python3_EXECUTABLE expected {sys.executable!r} '
                    f'got {cache.get("Python3_EXECUTABLE")!r}')
        for key, wanted in (
            ('PINEFORGE_BUILD_TESTS', True),
            ('PINEFORGE_BUILD_TUTORIAL', profile.tutorial),
            ('PINEFORGE_BUILD_LIVE_RUNNER', profile.live_runner),
            ('PINEFORGE_BUILD_SOURCE_LAYER', profile.source_layer),
            ('PINEFORGE_ENABLE_SANITIZERS', profile.sanitizers),
            ('PINEFORGE_LIVE_TSAN', profile.thread_sanitizers),
            ('PINEFORGE_BUILD_EXAMPLES', profile.name in EXAMPLES_PROFILES),
            ('PINEFORGE_REQUIRE_ABI_RECEIPTS', True),
        ):
            if cmake_on(cache.get(key)) != wanted:
                return f'{key} expected {"ON" if wanted else "OFF"} got {cache.get(key)!r}'
        if self.cfg.ccache_path:
            for launcher in ('CMAKE_C_COMPILER_LAUNCHER', 'CMAKE_CXX_COMPILER_LAUNCHER'):
                if cache.get(launcher) != self.cfg.ccache_path:
                    return f'{launcher} expected {self.cfg.ccache_path!r} got {cache.get(launcher)!r}'
        return None

    def ensure_abi_base(self) -> None:
        self.abi_action = self.ensure_prepared_provider(
            self.cfg.build_dir / 'settlement-abi-base', BASE_COMMIT, BASE_TREE,
            extra_argv=[], stage='abi-base', fetch_stage='abi-fetch')

    def ensure_abi_prior(self) -> None:
        provider = PROVIDERS['0e']
        manifest = self.cfg.source / provider['manifest'].relative_to(ROOT)
        self.abi_prior_action = self.ensure_prepared_provider(
            self.cfg.build_dir / provider['default_output'], provider['commit'], provider['tree'],
            extra_argv=['--commit', provider['commit'], '--tree', provider['tree'],
                        '--header-manifest', str(manifest)],
            stage='abi-prior', fetch_stage='abi-prior-fetch')

    def ensure_abi_v13(self) -> None:
        provider = PROVIDERS['v13']
        manifest = self.cfg.source / provider['manifest'].relative_to(ROOT)
        self.abi_v13_action = self.ensure_prepared_provider(
            self.cfg.build_dir / provider['default_output'], provider['commit'], provider['tree'],
            extra_argv=['--commit', provider['commit'], '--tree', provider['tree'],
                        '--header-manifest', str(manifest)],
            stage='abi-v13', fetch_stage='abi-v13-fetch')

    def ensure_abi_v14(self) -> None:
        provider = PROVIDERS['v14']
        manifest = self.cfg.source / provider['manifest'].relative_to(ROOT)
        self.abi_v14_action = self.ensure_prepared_provider(
            self.cfg.build_dir / provider['default_output'], provider['commit'], provider['tree'],
            extra_argv=['--commit', provider['commit'], '--tree', provider['tree'],
                        '--header-manifest', str(manifest)],
            stage='abi-v14', fetch_stage='abi-v14-fetch')

    def ensure_abi_v15_frozen(self) -> None:
        provider = PROVIDERS['v15-frozen']
        manifest = self.cfg.source / provider['manifest'].relative_to(ROOT)
        self.abi_v15_frozen_action = self.ensure_prepared_provider(
            self.cfg.build_dir / provider['default_output'], provider['commit'], provider['tree'],
            extra_argv=['--commit', provider['commit'], '--tree', provider['tree'],
                        '--header-manifest', str(manifest)],
            stage='abi-v15-frozen', fetch_stage='abi-v15-frozen-fetch')

    def ensure_abi_v16_frozen(self) -> None:
        provider = PROVIDERS['v16-frozen']
        manifest = self.cfg.source / provider['manifest'].relative_to(ROOT)
        self.abi_v16_frozen_action = self.ensure_prepared_provider(
            self.cfg.build_dir / provider['default_output'], provider['commit'], provider['tree'],
            extra_argv=['--commit', provider['commit'], '--tree', provider['tree'],
                        '--header-manifest', str(manifest)],
            stage='abi-v16-frozen', fetch_stage='abi-v16-frozen-fetch')

    def ensure_abi_v18_frozen(self) -> None:
        provider = PROVIDERS['v18-frozen']
        manifest = self.cfg.source / provider['manifest'].relative_to(ROOT)
        self.abi_v18_frozen_action = self.ensure_prepared_provider(
            self.cfg.build_dir / provider['default_output'], provider['commit'], provider['tree'],
            extra_argv=['--commit', provider['commit'], '--tree', provider['tree'],
                        '--header-manifest', str(manifest)],
            stage='abi-v18-frozen', fetch_stage='abi-v18-frozen-fetch')

    def ensure_prepared_provider(self, output: Path, commit: str, tree: str, *,
                                 extra_argv: list[str], stage: str, fetch_stage: str) -> str:
        prepare = [
            sys.executable, str(self.cfg.source / 'scripts/prepare_settlement_cpp_abi_base.py'),
            '--source-repo', str(self.cfg.source),
            '--current-build', str(self.cfg.build_dir),
            '--output', str(output),
            '--jobs', str(self.cfg.jobs),
            *extra_argv,
        ]
        if output.exists():
            try:
                receipt = reusable_prepared_base(output, self.cfg.build_dir, commit=commit, tree=tree)
            except Exception as error:
                self.fail_stage(stage, str(error), argv=['reuse-matching-receipt', str(output)])
                return 'refused'
            self.pass_stage(
                stage,
                json.dumps({'action': 'reused', 'receipt': str(output / 'receipt.json'),
                            'archiveSha256': receipt.get('archiveSha256')}, indent=2, sort_keys=True),
                argv=['reuse-matching-receipt', str(output / 'receipt.json')])
            return 'reused'
        if not pinned_object_present(self.cfg.source, self.cfg.runner, commit):
            import fcntl

            git_dir = Path(subprocess.check_output(
                ['git', '-C', str(self.cfg.source), 'rev-parse',
                 '--path-format=absolute', '--git-common-dir'], text=True).strip())
            # All pins share Git's shallow file, including linked worktrees.
            # Keep this inode: unlinking it can split waiters across two locks.
            with (git_dir / 'pineforge-provider-fetch.lock').open('a') as lock:
                fcntl.flock(lock, fcntl.LOCK_EX)
                if not pinned_object_present(self.cfg.source, self.cfg.runner, commit):
                    fetch = ['git', '-C', str(self.cfg.source), 'fetch', '--no-tags', '--depth=1',
                             'origin', commit]
                    fetched = self.invoke(fetch_stage, fetch)
                    if fetched.returncode != 0:
                        return 'failed'
        # The preparer answers a missing private-fixture manifest with the
        # pinned SKIP literal and exit 77 -- the absent-overlay contract. That
        # is a skip only in absent mode: private mode requires the provider
        # to run, regardless of why its manifest is unavailable. A bare
        # 77 without the literal is a failure in both modes: invoke's
        # accept_skip requires the literal.
        prepared = self.invoke(stage, prepare,
                               accept_skip=not private_fixtures_overlay())
        if prepared.returncode == 0:
            return 'prepared'
        return 'skipped' if self.stages[-1]['status'] == 'skipped' else 'failed'

    def run_smoke(self, cache: dict[str, str]) -> None:
        prefix = smoke_prefix(cache, self.install_prefix)
        configure = [
            'cmake', '-S', str(self.cfg.source / 'cmake/smoke_consumer'),
            '-B', str(self.smoke_dir),
            f'-DCMAKE_BUILD_TYPE={self.cfg.profile.build_type}',
            f'-DCMAKE_PREFIX_PATH={prefix}',
        ]
        if cache.get('Eigen3_DIR'):
            configure.append(f'-DEigen3_DIR={cache["Eigen3_DIR"]}')
        if self.invoke('smoke-configure', configure).returncode != 0:
            return
        smoke_build = [
            'cmake', '--build', str(self.smoke_dir), '--parallel', str(self.cfg.jobs)]
        if self.invoke('smoke-build', smoke_build).returncode != 0:
            return
        binary = self.smoke_dir / 'smoke_version'
        ran = self.invoke(
            'smoke-version', [str(binary)], extra_env=self.sanitizer_env(),
            combine_stderr=False)
        actual = ran.stdout.decode('utf-8', 'replace').strip()
        self.actual_version = actual
        self.summary['actualVersion'] = actual
        if ran.returncode != 0:
            self.failures[-1]['error'] = (
                f'version smoke exited {ran.returncode}; expected {self.expected_version!r} '
                f'got {actual!r}')
            self.write_summary()
            return
        if actual != self.expected_version:
            self.fail_stage(
                'smoke-version-check',
                f'version smoke expected {self.expected_version!r} got {actual!r}',
                argv=[str(binary)])
            return
        self.pass_stage(
            'smoke-version-check',
            f'printed VERSION {actual} matches {self.cfg.source / "VERSION"}',
            argv=[str(binary)])

    def enforce_native_include_independence(self) -> bool:
        # Public headers only: the release run without the overlay proves it.
        if self.cfg.profile.name not in NATIVE_INCLUDE_INDEPENDENCE_PROFILES or self.narrowed:
            return True
        if not self.shared_stage('native-include-independence'):
            return True
        with tempfile.TemporaryDirectory(prefix='pineforge-native-include-') as temporary:
            result = self.invoke(
                'native-include-independence',
                native_include_independence_command(self.cfg, Path(temporary)))
        return result.returncode == 0

    def enforce_kernel_residuals(self) -> bool:
        if self.cfg.profile.name not in KERNEL_RESIDUALS_PROFILES:
            return True
        if not self.shared_stage('kernel-residuals'):
            return True
        result = self.invoke('kernel-residuals', kernel_residuals_command(self.cfg))
        return result.returncode == 0

    def run(self) -> int:
        self.run_started = time.monotonic()
        self.logs.mkdir(parents=True, exist_ok=True)
        self.start_disk_telemetry()
        self.write_summary()
        if private_fixtures_overlay():
            result = self.invoke('private-fixture-paths', [
                sys.executable, str(self.cfg.source / 'scripts/check_private_fixture_reads.py'),
                '--overlay', '--root', str(self.cfg.source)])
            if result.returncode:
                return self.finish('failed', 1)
        # The first CMake invocation is the version probe below.
        cache_path = self.cfg.build_dir / 'CMakeCache.txt'
        if cache_path.is_file() and self.cfg.configure_generator:
            cached_generator = read_cache(cache_path).get('CMAKE_GENERATOR')
            if cached_generator is not None and cached_generator != self.cfg.configure_generator:
                message = 'this build directory was made with another generator; delete it or pass --generator'
                print(f'ci_verify: {message}', file=sys.stderr)
                self.fail_stage('configure', message)
                return self.finish('failed', 1)
        if not self.collect_tool_versions():
            return self.finish('failed', 1)
        # The private leg builds no corpus strategy and reads no corpus file;
        # the release run without the overlay checks the pin on the same head.
        if not self.narrowed and not self.ensure_corpus_submodule():
            return self.finish('failed', 1)
        guard_failed = False
        # A guard's exit 77 with the pinned literal is the absent-overlay
        # contract, accepted only while the overlay is absent: with
        # PINEFORGE_PRIVATE_FIXTURES set every guard must produce a verdict.
        # The private leg runs only the guard that reads the overlay; the
        # others read public sources and run in preflight and in the release
        # run without the overlay.
        for name, argv in source_guard_commands(self.cfg.source):
            if self.narrowed and name != OVERLAY_SOURCE_GUARD:
                continue
            if not self.shared_stage(name):
                continue
            result = self.invoke(name, argv,
                                 accept_skip=not private_fixtures_overlay())
            if result.returncode != 0 and self.stages[-1]['status'] != 'skipped':
                guard_failed = True
        if guard_failed:
            return self.finish('failed', 1)
        if self.invoke('configure', cmake_configure_argv(self.cfg)).returncode != 0:
            return self.finish('failed', 1)
        if not cache_path.is_file():
            self.fail_stage('configure-cache', f'missing {cache_path}')
            return self.finish('failed', 1)
        cache = read_cache(cache_path)
        self.lab_only_tests = cmake_on(cache.get('PINEFORGE_LAB_ONLY_TESTS'))
        profile_error = self.verify_configured_profile(cache)
        if profile_error:
            self.fail_stage('profile-options', profile_error)
            return self.finish('failed', 1)
        self.pass_stage('profile-options', json.dumps({
            'tutorial': cmake_on(cache.get('PINEFORGE_BUILD_TUTORIAL')),
            'liveRunner': cmake_on(cache.get('PINEFORGE_BUILD_LIVE_RUNNER')),
            'sourceLayer': cmake_on(cache.get('PINEFORGE_BUILD_SOURCE_LAYER')),
            'sanitizers': cmake_on(cache.get('PINEFORGE_ENABLE_SANITIZERS')),
            'examples': cmake_on(cache.get('PINEFORGE_BUILD_EXAMPLES')),
            'versionSource': cache.get('PINEFORGE_VERSION_SOURCE'),
            'python': cache.get('Python3_EXECUTABLE'),
            'buildType': cache.get('CMAKE_BUILD_TYPE'),
        }, indent=2, sort_keys=True))
        if self.cfg.profile.sanitizers:
            try:
                if not sanitizer_flag_on_library(self.cfg.build_dir):
                    self.fail_stage(
                        'sanitizer-public-flag',
                        f'src/matrix.cpp compile command missing PUBLIC {SANITIZER_FLAG}')
                    return self.finish('failed', 1)
            except Exception as error:
                self.fail_stage('sanitizer-public-flag', str(error))
                return self.finish('failed', 1)
            self.pass_stage('sanitizer-public-flag', f'library compile uses {SANITIZER_FLAG}')
            if self.cfg.profile.live_runner:
                try:
                    coverage = runner_sanitizer_coverage(self.cfg.build_dir, self.cfg.source)
                except Exception as error:
                    self.fail_stage('live-sanitizer-coverage', str(error))
                    return self.finish('failed', 1)
                self.pass_stage('live-sanitizer-coverage',
                                f'all {len(coverage)} runner compiles use ASan/UBSan and '
                                'frame pointers:\n' + '\n'.join(coverage))
        if self.cfg.profile.thread_sanitizers:
            try:
                coverage = runner_sanitizer_coverage(self.cfg.build_dir, self.cfg.source, '-fsanitize=thread')
            except Exception as error:
                self.fail_stage('runner-thread-sanitizer-coverage', str(error))
                return self.finish('failed', 1)
            self.pass_stage('runner-thread-sanitizer-coverage',
                            f'{len(coverage)} runner compile units use ThreadSanitizer and frame pointers:\n' + '\n'.join(coverage))
        # The examples (release, kernel) and the live runner's two modules
        # built from example sources (kernel, native). Public sources: the
        # private leg leaves them to the release run without the overlay.
        if ((self.cfg.profile.name in EXAMPLES_PROFILES or self.cfg.profile.live_runner)
                and not self.narrowed):
            try:
                targets, with_ndebug = example_targets_with_ndebug(
                    self.cfg.build_dir, self.cfg.source)
            except Exception as error:
                self.fail_stage('examples-assert-live', str(error))
                return self.finish('failed', 1)
            if with_ndebug:
                self.fail_stage(
                    'examples-assert-live',
                    'NDEBUG stays defined in the compile of ' + ', '.join(with_ndebug)
                    + ', so an assert() there is a no-op; examples/native/CMakeLists.txt '
                    '(the example_* targets) and runner/CMakeLists.txt (the modules built '
                    'from example sources) give each -UNDEBUG after the build-type flags')
                return self.finish('failed', 1)
            self.pass_stage('examples-assert-live',
                            f'assert() is live in all {len(targets)} targets built from '
                            'examples/native sources: ' + ', '.join(targets))
        test_dir = self.cfg.build_dir
        if self.cfg.profile.name in LIVE_ONLY_PROFILES:
            test_dir /= 'runner'
            if self.live_test_inventory(test_dir) is None:
                return self.finish('failed', 1)
        shard_discovery = None
        build_inventory = None
        if self.cfg.selected_build:
            before = self.invoke('ctest-build-list',
                                 ['ctest', '--test-dir', str(test_dir), '-N'], stream_output=False)
            try:
                if before.returncode:
                    raise ValueError('CTest discovery before build failed')
                registry = ctest_registry(before.stdout + before.stderr)
                build_selected = registry
            except (OSError, ValueError) as error:
                self.fail_stage('ctest-build-mapping', str(error))
                return self.finish('failed', 1)
            if self.narrowed:
                build_selected = self.private_selection(registry, 'ctest-build-mapping')
                if build_selected is None:
                    return self.finish('failed', 1)
            if self.cfg.ctest_shard is not None:
                # The existing discovery/partition code runs before compilation.
                # Its test numbers and ownership are reused for execution.
                all_rows = self.invoke('ctest-list-all',
                                       ['ctest', '--test-dir', str(test_dir), '-N'],
                                       stream_output=False)
                selected_rows = all_rows
                if self.cfg.exclude_label:
                    selected_rows = self.invoke(
                        'ctest-list-selected',
                        ['ctest', '--test-dir', str(test_dir), '-N', '-LE', self.cfg.exclude_label],
                        stream_output=False)
                shard_discovery = self.discover_ctest_shard(test_dir, all_rows, selected_rows)
                if shard_discovery is None:
                    return self.finish('failed', 1)
                if shard_discovery.registry != registry:
                    self.fail_stage('ctest-build-mapping', 'CTest registry changed before build')
                    return self.finish('failed', 1)
                build_selected = shard_discovery.selected
            build_inventory = self.build_inventory(test_dir, registry, build_selected)
            if build_inventory is None:
                return self.finish('failed', 1)
            self.summary['ctestBuildInventory'] = build_inventory
            self.pass_stage(
                'ctest-build-mapping',
                f'{len(registry)} configured rows; {len(build_selected)} selected rows; '
                f'{len(build_inventory["buildTargets"])} explicit build targets; '
                'row inputs, fixtures, install inputs and output owners recorded')
        if not self.narrowed and not self.ensure_corpus_inputs(test_dir, build_inventory):
            return self.finish('failed', 1)
        build_argv = ['cmake', '--build', str(self.cfg.build_dir), '--parallel', str(self.cfg.jobs)]
        if build_inventory is not None:
            build_argv += ['--target', *build_inventory['buildTargets']]
        if self.invoke('build', build_argv).returncode != 0:
            return self.finish('failed', 1)
        archives = [self.cfg.build_dir / 'lib' / f'lib{target}.a' for target in ARCHIVE_TARGETS]
        for archive in archives:
            try:
                stale = stale_archive_sources(self.cfg.source, archive)
            except Exception as error:
                self.fail_stage('stale-binaries', str(error))
                return self.finish('failed', 1)
            if stale:
                self.fail_stage(
                    'stale-binaries',
                    f'{archive.name} predates source it is compiled from; full rebuild '
                    'required: ' + ', '.join(stale[:40]))
                return self.finish('failed', 1)
        self.pass_stage('stale-binaries',
                        ' and '.join(archive.name for archive in archives)
                        + ' are newer than every file of the source and build trees their '
                        'compiles read')
        if not self.enforce_native_include_independence():
            return self.finish('failed', 1)
        if not self.enforce_kernel_residuals():
            return self.finish('failed', 1)
        live = self.cfg.build_dir / 'bin' / 'pineforge-live'
        if self.cfg.profile.live_runner:
            if not live.is_file():
                self.fail_stage('native-binary', f'native profile missing {live}')
                return self.finish('failed', 1)
            self.pass_stage('native-binary', str(live))
        elif live.is_file():
            self.fail_stage(
                'native-binary',
                'non-native profile produced pineforge-live; live runner must stay OFF')
            return self.finish('failed', 1)
        else:
            self.pass_stage('native-binary', 'live runner absent as required for this profile')

        if self.cfg.profile.name in LIVE_ONLY_PROFILES:
            self.pass_stage('abi-providers-skipped',
                            'runner-only CTest inventory has no receipt-backed ABI rows')
        elif self.cfg.profile.source_layer:
            self.ensure_abi_base()
            self.ensure_abi_prior()
            self.ensure_abi_v13()
            self.ensure_abi_v14()
            self.ensure_abi_v15_frozen()
            self.ensure_abi_v16_frozen()
            self.ensure_abi_v18_frozen()
        else:
            # Every receipt-backed row pairs through a source::PineStrategyHost
            # TU, so the kernel-only build registers none of them.
            self.pass_stage('abi-providers-skipped',
                            'kernel-only build registers no receipt-backed ABI row')

        # AppleClang's ASan runtime serializes shadow-memory initialization
        # behind a process-global spin lock. Starting several instrumented
        # binaries at once can wedge them before main(). Keep an AppleClang
        # Darwin sanitizer lane serial; a caller that explicitly selects a
        # GNU g++ runtime can retain normal parallelism, as can Linux CI.
        cxx_name = Path(os.environ.get('CXX', '')).name
        apple_asan = (self.cfg.profile.sanitizers and sys.platform == 'darwin'
                      and not cxx_name.startswith('g++'))
        ctest_jobs = 1 if apple_asan else self.cfg.jobs
        if build_inventory is not None:
            after = self.invoke(
                'ctest-build-list-after', ['ctest', '--test-dir', str(test_dir), '-N'],
                stream_output=False)
            try:
                if after.returncode:
                    raise ValueError('CTest discovery after build failed')
                after_registry = ctest_registry(after.stdout + after.stderr)
                if sorted(after_registry) != build_inventory['registeredNames']:
                    raise ValueError('configured CTest population changed after build')
            except ValueError as error:
                self.fail_stage('ctest-build-coverage', str(error))
                return self.finish('failed', 1)
            after_inventory = self.build_inventory(
                test_dir, after_registry, tuple(build_inventory['selectedNames']), after=True)
            if after_inventory is None:
                return self.finish('failed', 1)
            self.summary['ctestBuildInventoryAfter'] = after_inventory
            try:
                if after_inventory != build_inventory:
                    changed = sorted(key for key in build_inventory
                                     if build_inventory[key] != after_inventory.get(key))
                    raise ValueError('CTest build inputs changed after build: ' + ', '.join(changed))
                check_ctest_build_outputs(build_inventory, self.cfg.build_dir)
            except ValueError as error:
                self.fail_stage('ctest-build-coverage', str(error))
                return self.finish('failed', 1)
            self.pass_stage('ctest-build-coverage',
                            'registry, commands, properties and producers unchanged; '
                            'every requested build output and required file exists')
        listing = ['ctest', '--test-dir', str(test_dir), '-N']
        if shard_discovery is None:
            all_rows = self.invoke('ctest-list-all', listing, stream_output=False)
        registered = (ctest_list_count(all_rows.stdout + all_rows.stderr)
                      if all_rows.returncode == 0 else None)
        selected = registered
        if shard_discovery is None:
            selected_rows = all_rows
        if self.cfg.exclude_label and shard_discovery is None:
            selected_rows = self.invoke('ctest-list-selected',
                                        listing + ['-LE', self.cfg.exclude_label],
                                        stream_output=False)
            selected = (ctest_list_count(selected_rows.stdout + selected_rows.stderr)
                        if selected_rows.returncode == 0 else None)
        if shard_discovery is None:
            self.summary['ctestRegistered'] = registered
            self.summary['ctestSelected'] = selected
        if registered is None or selected is None:
            self.fail_stage('ctest-discovery', 'could not read registered/selected CTest counts')
        self.write_summary()
        if self.cfg.ctest_shard is not None:
            ran = self.run_sharded_ctest(test_dir, ctest_jobs, all_rows, selected_rows,
                                         discovery=shard_discovery)
            if ran is None:
                return self.finish('failed', 1)
        else:
            excluded_names = None
            if self.cfg.exclude_label == 'slow' or (
                    private_fixtures_overlay() and self.cfg.explicit_exclusion):
                label = self.cfg.exclude_label
                labelled = self.invoke('ctest-list-excluded', listing + ['-L', label],
                                       stream_output=False)
                try:
                    if labelled.returncode:
                        raise ValueError(f'CTest {label}-label discovery command failed')
                    excluded_names = frozenset(ctest_registry(labelled.stdout + labelled.stderr))
                    if private_fixtures_overlay() and self.cfg.explicit_exclusion:
                        registry = set(ctest_registry(all_rows.stdout + all_rows.stderr))
                        selection = set(ctest_registry(selected_rows.stdout + selected_rows.stderr))
                        if not excluded_names <= registry or selection != registry - excluded_names:
                            raise ValueError(f'NOT COMPARED: {label} selected {len(selection)}, '
                                             f'expected the {len(registry - excluded_names)} names '
                                             'in the registry minus the labelled rows')
                except ValueError as error:
                    self.fail_stage('ctest-exclusion', str(error))
                    return self.finish('failed', 1)
            ctest = ctest_command(self.cfg, test_dir, jobs=ctest_jobs,
                                  junit=ctest_supports_junit(self.cfg.runner))
            if self.narrowed:
                # The private leg runs its selection only; the summary names
                # what it left out, so the gate can pair it with the release
                # run without the overlay that ran those rows.
                private = tuple(build_inventory['selectedNames'])
                names = ctest_registry(all_rows.stdout + all_rows.stderr)
                excluded_names = frozenset(names) - frozenset(private)
                selected = len(private)
                self.summary.update({
                    'ctestRegisteredNames': sorted(names),
                    'ctestExcludedNames': sorted(excluded_names),
                    'ctestUnshardedSelected': len(private),
                    'ctestUnshardedSelectedNames': sorted(private),
                    'ctestSelected': len(private),
                })
                ctest += ['-R', '^(' + '|'.join(re.escape(name) for name in private) + ')$']
            ran = self.invoke('ctest', ctest, extra_env=self.sanitizer_env())
            self.test_report = ctest_report(ran.stdout + ran.stderr)
            registered_names = (ctest_list_names(all_rows.stdout + all_rows.stderr)
                                if all_rows.returncode == 0 else None)
            if (private_fixtures_overlay() and registered is not None
                    and len(registered_names or ()) != registered):
                self.fail_stage('ctest-discovery', 'NOT COMPARED: private-fixtures at '
                                f'{fixture_revision()}: incomplete CTest registry names')
            self.enforce_test_floor(ran, registered=registered, selected=selected,
                                    registered_names=registered_names, excluded_names=excluded_names)
        if build_inventory is not None:
            try:
                evidence = ctest_shard_evidence(
                    ran.stdout + ran.stderr, tuple(build_inventory['selectedNames']))
                self.summary['ctestBuildResults'] = {
                    'selectedNames': build_inventory['selectedNames'], **evidence}
                if evidence['notRun'] or evidence['disabled']:
                    raise ValueError('selected build contains not-run or disabled rows')
                self.pass_stage('ctest-build-accounting',
                                'actual result names equal the selected build population; '
                                f'{len(evidence["ran"])} executed, {len(evidence["skipped"])} skipped')
            except ValueError as error:
                self.fail_stage('ctest-build-accounting', str(error))
        if self.cfg.profile.name in LIVE_ONLY_PROFILES:
            try:
                rows = ctest_rows(ran.stdout + ran.stderr)
                if rows is None or rows.not_run or rows.disabled:
                    raise RuntimeError(f'{self.cfg.profile.name} cannot accept skipped, disabled or unreadable rows')
                required_skips = sorted(set(rows.skipped) & runner_e2e_test_names(self.cfg.source))
                if required_skips:
                    raise RuntimeError('required runner e2e rows skipped: ' + ', '.join(required_skips))
                skipped = [name for name in rows.skipped if on_x86_linux() or name != X86_LINUX_RUNNER_SKIP]
                if skipped and not private_fixtures_overlay():
                    # The required native-live job's shape (X2): without the
                    # overlay runner/ registers its pinned private-fixture
                    # placeholders and they SKIP, which is not a lost row --
                    # the same rule the PR-exclusion branch states. Every
                    # skipped row must be a pinned private-fixture row; an
                    # unpinned skip, a not-run row and a disabled row are all
                    # refused, and the pin file fails closed when unreadable or
                    # truncated (pinned_private_fixture_rows).
                    pinned = self.pinned_private_fixture_rows('live-test-skips')
                    if pinned is not None:
                        unpinned = [name for name in skipped if name not in pinned]
                        if unpinned:
                            raise RuntimeError(
                                f'{self.cfg.profile.name} cannot accept skipped rows that '
                                f'are not pinned private-fixture placeholders (the overlay '
                                f'is absent): ' + ', '.join(unpinned))
                        self.pass_stage(
                            'live-test-skips',
                            f'{len(skipped)} pinned private-fixture rows skipping in '
                            f'the fixtures-absent world; no unpinned skip, no not-run and '
                            f'no disabled row'
                            + (f'; {X86_LINUX_RUNNER_SKIP} leaves itself out here, it runs on x86 Linux alone'
                               if len(skipped) < len(rows.skipped) else ''))
                elif skipped:
                    # Overlay present: every runner row must RUN; a skipped row
                    # is a lost row, pinned or not.
                    raise RuntimeError(f'{self.cfg.profile.name} cannot accept skipped, disabled or unreadable rows')
            except Exception as error:
                self.fail_stage('live-test-skips', str(error))

        shared = ctest_shared_stages(self.cfg.profile.name, self.cfg.require_websocket)
        # The public release run proves the package for the narrowed private run too.
        if 'install' in shared and not self.narrowed:
            if self.shared_stage('install'):
                installed = self.invoke(
                    'install', ['cmake', '--install', str(self.cfg.build_dir),
                                '--prefix', str(self.install_prefix)])
                if installed.returncode == 0:
                    self.run_smoke(cache)
            else:
                for name in SMOKE_STAGES:
                    self.shared_stage(name)
        if 'native-help' in shared and self.shared_stage('native-help'):
            self.invoke('native-help', [str(live), '--help'], extra_env=self.sanitizer_env())
        if self.cfg.require_websocket and self.shared_stage('require-websocket'):
            ws = self.cfg.build_dir / 'bin' / 'test_native_live_websocket'
            if not ws.is_file():
                self.fail_stage(
                    'require-websocket',
                    f'--require-websocket cannot accept skip: missing {ws}')
            else:
                ran = self.invoke(
                    'require-websocket', [str(ws)], extra_env=self.sanitizer_env())
                if ran.returncode == 77:
                    self.fail_stage(
                        'require-websocket-skip',
                        '--require-websocket cannot accept skip (exit 77)',
                        argv=[str(ws)])
        status = 'passed' if not self.failures else 'failed'
        return self.finish(status, 0 if status == 'passed' else 1)

    def enforce_test_floor(self, ran: Completed, *, registered: int | None = None,
                           selected: int | None = None,
                           registered_names: 'frozenset[str] | None' = None,
                           excluded_names: 'frozenset[str] | None' = None) -> None:
        """Refuse a CTest run in which fewer rows ran than the profile's floor.

        The count is the rows whose test ran to a verdict, pass or fail. A row
        CTest skipped (SKIP_RETURN_CODE, SKIP_REGULAR_EXPRESSION) or could not
        start proves nothing, so it is listed beside the count and never
        counted, although CTest's own closing summary includes it. A run whose
        output the floor cannot read (no summary: no tests found, a crash
        before it; row lists that disagree with it) fails closed rather than
        passing an empty or truncated suite through the floor.
        """
        output = ran.stdout + ran.stderr
        self.summary['ctestTotal'] = ctest_row_count(output)
        try:
            rows, unreadable = ctest_rows(output), None
        except ValueError as error:
            rows, unreadable = None, str(error)
        self.summary['ctestRows'] = rows.ran if rows else None
        self.summary['ctestSkipped'] = list(rows.skipped) if rows else None
        self.summary['ctestNotRun'] = list(rows.not_run) if rows else None
        self.summary['ctestDisabled'] = list(rows.disabled) if rows else None
        # With the overlay present every private-fixtures row must run; this
        # check is profile-independent (a floorless profile refuses the skip
        # too) and runs before the exclude-label branch returns.
        executed = set()
        if private_fixtures_overlay():
            executed = self.reject_private_fixture_skips(
                rows, output=output, registered_names=registered_names, excluded_names=excluded_names)
        if self.cfg.exclude_label:
            minimum = max(EXCLUDED_REGISTERED_MIN.get(self.cfg.profile.name, 0),
                          self.cfg.min_tests or 0)
            unpinned_slow = (sorted(excluded_names - PINNED_SLOW_TEST_ROWS)
                             if self.cfg.exclude_label == 'slow' and excluded_names is not None
                             else [])
            if self.cfg.exclude_label == 'slow' and excluded_names is None:
                self.fail_stage('ctest-exclusion',
                                'CTest slow-label names were unreadable; cannot prove the pin bound')
            elif unpinned_slow:
                self.fail_stage('ctest-exclusion',
                                'CTest excluded unpinned slow rows: ' + ', '.join(unpinned_slow))
            elif unreadable or rows is None or registered is None or selected is None:
                self.fail_stage('ctest-exclusion',
                                'CTest discovery or run count was unreadable; cannot prove '
                                'registered - labelled = ran + permitted skips'
                                + (f' ({unreadable})' if unreadable else ''))
            elif registered < minimum:
                self.fail_stage('ctest-exclusion',
                                f'CTest registered {registered} rows, below the PR '
                                f'registration floor of {minimum}')
            elif not 0 < selected < registered:
                self.fail_stage('ctest-exclusion',
                                f'CTest registered {registered} rows and selected {selected}; '
                                f'expected a nonempty {self.cfg.exclude_label} exclusion')
            else:
                # Pins permit skips only without the overlay. The one named
                # platform exception applies in either fixture world. Neither
                # allowance can fill in a missing, not-run or disabled result.
                pinned = frozenset()
                if not private_fixtures_overlay():
                    pinned = self.pinned_private_fixture_rows('ctest-exclusion')
                    if pinned is None:
                        return
                allowed = permitted_exclusion_skips(pinned, sys.platform)
                skipped_pinned = [name for name in rows.skipped if name in pinned]
                skipped_platform = [name for name in rows.skipped if name in allowed - pinned]
                unpinned = [name for name in rows.skipped if name not in allowed]
                platform_note = ('; platform skips: ' + ', '.join(
                    f'{name} ({PLATFORM_CONDITIONAL_SKIP_ROWS[name][1]})'
                    for name in skipped_platform)) if skipped_platform else ''
                if (rows.not_run or rows.disabled or unpinned
                        or rows.ran + len(skipped_pinned) + len(skipped_platform) != selected):
                    self.fail_stage(
                        'ctest-exclusion',
                        f'CTest registered {registered}, labelled '
                        f'{registered - selected}, selected {selected}, but ran '
                        f'{rows.ran} beside {len(skipped_pinned)} pinned private-fixture '
                        f'rows skipping and {len(skipped_platform)} permitted platform skips '
                        f'(ran + pinned skips + permitted platform skips must equal selected; '
                        f'pins permit skips only without the overlay){rows.not_counted()}'
                        + (f'; skipped but not pinned or permitted on this platform: '
                           f'{", ".join(unpinned)}' if unpinned else '')
                        + platform_note)
                else:
                    self.pass_stage('ctest-exclusion',
                                    f'ctest registered {registered}, labelled '
                                    f'{registered - selected}, ran {rows.ran} '
                                    f'with {len(skipped_pinned)} pinned private-fixture '
                                    f'rows skipping and {len(skipped_platform)} permitted '
                                    f'platform skips (ran + permitted skips = '
                                    f'registered - labelled){platform_note}')
            # Debug-type profiles retain null default execution floors. An
            # explicit --min-tests also binds actual execution, as it does
            # for the shard union, and supplies the required 1/1 stage proof.
            if self.cfg.profile.exclude_label is not None and self.cfg.min_tests is not None:
                floor = self.cfg.min_tests
                if rows is None:
                    self.fail_stage('ctest-floor',
                                    f'CTest row count is unreadable; cannot prove floor {floor}')
                elif rows.ran < floor:
                    self.fail_stage('ctest-floor',
                                    f'ctest ran {rows.ran} rows, below the floor of {floor} '
                                    f'for the {self.cfg.profile.name} profile{rows.not_counted()}')
                else:
                    self.pass_stage('ctest-floor', f'ctest ran {rows.ran} rows (floor {floor})'
                                    f'{rows.not_counted()}')
            return
        floor = self.cfg.min_tests
        if floor is None:
            self.write_summary()
            return
        # The floor the run is held to: --min-tests, or the profile's
        # overlay-aware floor -- the FULL population with the overlay present,
        # the FULL population minus the pinned private-fixture placeholders it
        # registers without the overlay. Both are constants of the profile
        # (PRIVATE_FIXTURE_PROFILE_FLOORS), computed before the run and never
        # moved by it: not by its `registered` count, not by its observed
        # skips, so a public row that left the registry or stopped running
        # falls under the floor either way, and no margin absorbs it. An
        # explicit --min-tests value is used verbatim (R2-F8).
        effective = floor
        note = ''
        entry = PRIVATE_FIXTURE_PROFILE_FLOORS.get(self.cfg.profile.name)
        absent = entry is not None and not private_fixtures_overlay()
        if absent:
            full, pinned = entry
            pinned = min(pinned, PRIVATE_FIXTURE_ROW_COUNT)
            if floor == full - pinned and not self.cfg.min_tests_explicit:
                # Only the table's own lowering is reported: an explicit
                # --min-tests that happens to equal full minus pinned was not
                # lowered by anything (N5).
                note = (f'; lowered by {pinned} pinned private-fixture '
                        f'placeholder rows (full floor {full})')
            # N4: without the overlay every pinned row this run registers must
            # have SKIPPED. The floor counts every row that ran, pinned or not,
            # so a pinned row that ran without its fixtures -- or one that was
            # disabled, or never started -- would hide the loss of a public
            # row behind its own count. (A row registered only in one world is
            # the two-world registration check's finding, not the floor's.)
            if rows is not None:
                pinned_names = self.pinned_private_fixture_rows('ctest-floor')
                if pinned_names is not None:
                    if registered_names is None:
                        self.fail_stage(
                            'ctest-floor',
                            'the ctest -N listing carried no row names, so the pinned '
                            'rows that ran cannot be checked in the fixtures-absent world')
                    else:
                        did_not_skip = [name for name in sorted(registered_names & pinned_names)
                                        if name not in set(rows.skipped)]
                        if did_not_skip:
                            self.fail_stage(
                                'ctest-floor',
                                f'pinned rows that ran: {len(did_not_skip)} '
                                f'({", ".join(did_not_skip)}); every registered pinned '
                                f'private-fixture row must skip without the overlay')
        # N6: test_native_live_websocket's 77 is not a lost row in the ABSENT
        # world, where main's kernel floor counted that skip as a run (its
        # number sat one below the registered population for this row). The
        # one named row keeps that allowance there, without being pinned;
        # with the overlay present every row must run, as before, nothing
        # else changes.
        tolerated = ([WEBSOCKET_SKIP_ROW]
                     if rows is not None and WEBSOCKET_SKIP_ROW in rows.skipped
                     and not private_fixtures_overlay() else [])
        counted = rows.ran + len(tolerated) if rows is not None else 0
        clause = (f' ({WEBSOCKET_SKIP_ROW} skipped: exit 77 without WebSocket '
                  f'support, counted as run, allowed as on main)' if tolerated else '')
        # Supplemental checks must never stand in for a lost pin.
        if self.narrowed:
            for name in sorted(OVERLAY_EXTRA_ROWS & executed):
                counted -= 1
                clause += (f'; {name} is not a pinned row and is '
                           f'not counted: the floor of {effective} counts the pinned rows only')
            pins = self.pinned_private_fixture_rows('ctest-floor') or frozenset()
            own = ((self.own_overlay_rows or frozenset()) & executed) - pins - OVERLAY_EXTRA_ROWS
            if own:
                counted -= len(own)
                clause += (f'; {len(own)} more rows that the private files register are not '
                           f'counted: the floor of {effective} counts the pinned rows only')
        if unreadable:
            self.fail_stage(
                'ctest-floor',
                f'ctest printed row lists the floor cannot read ({unreadable}); '
                f'the floor of {floor} rows cannot be verified')
        elif rows is None:
            self.fail_stage(
                'ctest-floor',
                f'ctest printed no row count; the floor of {floor} rows cannot be verified')
        elif counted < effective:
            self.fail_stage(
                'ctest-floor',
                f'ctest ran {rows.ran} rows, below the floor of {effective} for the '
                f'{self.cfg.profile.name} profile{rows.not_counted()}{note}{clause}; a registered '
                'row left the suite or stopped running, or lower the floor with --min-tests '
                'on purpose')
        else:
            self.pass_stage('ctest-floor',
                            f'ctest ran {rows.ran} rows (floor {effective})'
                            f'{rows.not_counted()}{note}{clause}')

    def private_selection(self, registry: 'tuple[str, ...]',
                          stage: str) -> 'tuple[str, ...] | None':
        """The private leg's rows: registered pins, supplemental overlay checks and
        every row that the overlay registers itself.

        None after failing `stage` closed: an unreadable or truncated pin, a
        registry holding no pinned row, or an inventory that doesn't say who
        registered a row cannot select the private population.
        """
        pinned = self.pinned_private_fixture_rows(stage)
        if pinned is None:
            return None
        own = self.overlay_rows(stage)
        if own is None:
            return None
        selection = tuple(name for name in registry
                          if name in pinned or name in OVERLAY_EXTRA_ROWS or name in own)
        if not set(selection) & pinned:
            self.fail_stage(stage, 'NOT COMPARED: the private leg found no pinned private '
                            'row in the CTest registry')
            return None
        return selection

    def overlay_rows(self, stage: str) -> 'frozenset[str] | None':
        """The rows that the overlay registers itself, or None after failing `stage` closed."""
        if self.own_overlay_rows is None:
            inventory = self.invoke(
                'ctest-row-origins',
                ['ctest', '--test-dir', str(self.cfg.build_dir), '--show-only=json-v1'],
                stream_output=False)
            listing = self.invoke(
                'overlay-tracked-files',
                ['git', '-C', str(self.cfg.source), 'ls-files', '-z', '--', 'tests'],
                stream_output=False)
            try:
                if inventory.returncode or listing.returncode:
                    raise ValueError('CTest\'s inventory or git\'s list of files failed')
                tracked = frozenset(name for name in listing.stdout.decode().split('\0') if name)
                if not tracked:
                    raise ValueError('git tracks no file under tests/')
                self.own_overlay_rows = overlay_registered_rows(
                    inventory.stdout, self.cfg.source, tracked)
            except (OSError, KeyError, IndexError, TypeError, ValueError) as error:
                self.fail_stage(stage, 'NOT COMPARED: the rows that the private files register '
                                f'cannot be told from the public ones: {error!r}')
                return None
        return self.own_overlay_rows

    def pinned_private_fixture_rows(self, stage: str) -> 'frozenset[str] | None':
        """The pinned row names, or None after failing `stage` closed.

        The pin file speaks for the pinned population only while it carries the
        PRIVATE_FIXTURE_ROW_COUNT names its own header records: an unreadable or
        truncated pin cannot clear the rows it lost, so both fail closed.
        """
        try:
            pinned = private_fixture_rows(self.cfg.source, expand_equivalence=False)
        except OSError as error:
            self.fail_stage(
                stage,
                f'{PRIVATE_FIXTURE_ROWS_FILE} is unreadable, so the '
                f'private_fixtures rows cannot be checked ({error})')
            return None
        if len(pinned) != PRIVATE_FIXTURE_ROW_COUNT:
            self.fail_stage(
                stage,
                f'{PRIVATE_FIXTURE_ROWS_FILE} names {len(pinned)} rows, not the '
                f'{PRIVATE_FIXTURE_ROW_COUNT} its own header records; a truncated pin '
                'cannot clear the rows it lost')
            return None
        try:
            return expand_equivalence_test_names(pinned, self.cfg.source)
        except (OSError, SyntaxError, ValueError) as error:
            self.fail_stage(stage, f'cannot expand the equivalence private-fixture pin: {error}')
            return None

    def reject_private_fixture_skips(self, rows: 'CTestRows | None', *, output: bytes = b'',
                                     registered_names: frozenset[str] | None = None,
                                     selected_names: frozenset[str] | None = None,
                                     excluded_names: frozenset[str] | None = None) -> set[str]:
        """Check private coverage and return the names with execution evidence."""
        stage = 'ctest-private-fixtures'
        if rows is None:
            self.fail_stage(stage, 'NOT COMPARED: expected CTest results for the private run; '
                            'no readable row lists')
            return set()
        pinned = self.pinned_private_fixture_rows(stage)
        if pinned is None:
            return set()
        if not rows.total and not rows.disabled:
            self.fail_stage(stage, 'NOT COMPARED: expected a nonempty private CTest selection; '
                            'reported 0 rows')
            return set()
        findings = []
        own = frozenset()
        if self.narrowed and registered_names is not None:
            own = self.overlay_rows(stage)
            if own is None:
                return set()
        required = pinned | OVERLAY_EXTRA_ROWS | own
        if self.cfg.explicit_exclusion:
            if excluded_names is None:
                findings.append(f'--exclude-label {self.cfg.exclude_label}: expected excluded row '
                                'names, none available')
            else:
                findings.extend(f'{name}: excluded by --exclude-label {self.cfg.exclude_label}'
                                for name in sorted(required & excluded_names))

        # A balanced count can hide a lost result. Compare the required names
        # on this shard only; the full registry still determines availability.
        registry = registered_names or frozenset()
        if selected_names is None:
            selected_names = registry - (excluded_names or frozenset())
        listed = {*rows.skipped, *rows.not_run, *rows.disabled}
        text = output.decode('utf-8', 'replace')
        summary = ctest_summary(text)
        executed = {match['name'] for match in CTEST_NAMED_RESULT.finditer(
            text[:summary.start()] if summary else text)
            if not match['result'].startswith(('***Skipped', '***Not Run'))} - listed
        findings.extend(f'{name}: no CTest result' for name in sorted(
            (selected_names & required) - executed - listed))
        # Two numbers that have to be the same: the rows that the private files
        # register, pinned ones included, and those of them that this leg ran.
        # What the selection lost would otherwise look like a green run.
        private = (pinned | own) & registry
        accounted = ''
        if self.narrowed and registered_names is not None:
            chosen = set(self.summary.get('ctestUnshardedSelectedNames') or selected_names)
            findings.extend(f'{name}: the private files register it, and this run left it out'
                            for name in sorted(private - chosen))
            played = private & executed
            self.summary['ctestPrivateRegistered'] = len(private)
            self.summary['ctestPrivatePlayed'] = len(played)
            here = '' if chosen <= selected_names else ' (on all shards together)'
            accounted = (f'; the private files register {len(private)} rows{here}, '
                         f'{len(played)} of them were played')
        lab = {}
        for name in LAB_ONLY_FIXTURE_ROWS:
            if name not in registry:
                if self.lab_only_tests and self.cfg.profile.name not in LIVE_ONLY_PROFILES:
                    lab[name] = 'missing'
                    findings.append(f'{name}: not registered with PINEFORGE_LAB_ONLY_TESTS=ON')
                else:
                    lab[name] = 'unavailable'
            elif name in executed:
                lab[name] = 'ran'
            elif name in selected_names:
                lab[name] = 'not run'
            elif excluded_names and name in excluded_names:
                lab[name] = 'excluded'
            else:
                lab[name] = 'other shard'
        self.summary['ctestLabOnly'] = lab

        # Labelled selections already check every unpinned non-result in
        # ctest-exclusion (or the multi-shard floor), including the conditional
        # platform skip. A full run has no such accounting, even on native.
        skipped = {n for n in rows.skipped if not self.cfg.exclude_label or n in required}
        test_dir = self.cfg.build_dir
        if self.cfg.profile.name in LIVE_ONLY_PROFILES:
            test_dir /= 'runner'
        reasons = private_skip_output(test_dir / 'Testing/Temporary/LastTest.log',
                                      set(rows.skipped) | executed)
        for name in sorted(skipped | reasons.keys()):
            status = 'Skipped' if name in rows.skipped else 'inner skip'
            for path in sorted(reasons.get(name, {''})):
                detail = 'no fixture path reported'
                if path:
                    state = 'present on disk' if (self.cfg.source / path).exists() else 'missing'
                    detail = f'reported path ({state}): {path}'
                findings.append(f'{name}: {status}; {detail}')
        findings.extend(f'{name}: {status}' for status, names in (
            ('Disabled', rows.disabled), ('Not Run', rows.not_run)) for name in names
            if not self.cfg.exclude_label or name in required)
        if findings:
            self.fail_stage(stage, f'NOT COMPARED: required rows did not run with private-fixtures '
                            f'at {fixture_revision()}{accounted}:\n' + '\n'.join(findings))
        else:
            self.pass_stage(stage, f'checked CTest results against {len(pinned)} private row pins; '
                            f'{rows.ran} executed; {len(rows.skipped)} selected skips{accounted}')
        return executed

    def finish(self, status: str, code: int) -> int:
        self.finish_disk_telemetry()
        self.summary['status'] = status
        self.summary['exitCode'] = code
        self.write_summary()
        if self.cfg.stream_output:
            elapsed = time.monotonic() - self.run_started
            width = max((len(stage['name']) for stage in self.stages), default=len('stage'))
            print(f"{'stage':<{width}}  {'rc':>3}  {'seconds':>9}")
            for stage in self.stages:
                print(f"{stage['name']:<{width}}  {stage_rc(stage):>3}  {stage['seconds']:9.3f}")
            print(f"{'total':<{width}}       {elapsed:9.3f}  {self.test_report}", flush=True)
        return code


def build_config(argv: list[str] | None = None, *, source: Path = ROOT,
                 runner: Runner | None = None, stream_output: bool | None = None,
                 which: Callable[[str], str | None] = shutil.which) -> VerifyConfig:
    args = parse_args(argv, source=source)
    cfg = validate_config(args, source=source, which=which)
    if runner is not None:
        cfg.runner = runner
    if stream_output is not None:
        cfg.stream_output = stream_output
    return cfg


def main(argv: list[str] | None = None, *, runner: Runner | None = None,
         stream_output: bool | None = None,
         which: Callable[[str], str | None] = shutil.which) -> int:
    try:
        cfg = build_config(argv, runner=runner, stream_output=stream_output, which=which)
    except ConfigError as error:
        print(f'ci_verify: {error}', file=sys.stderr)
        return 2
    driver = Driver(cfg)
    try:
        return driver.run()
    except ConfigError as error:
        print(f'ci_verify: {error}', file=sys.stderr)
        driver.fail_stage('config', str(error))
        return driver.finish('failed', 2)
    except Exception as error:
        driver.fail_stage('driver', str(error))
        return driver.finish('failed', 1)


if __name__ == '__main__':
    raise SystemExit(main())
