// Measured pins of the engine layout that PF_STREAM_ENGINE_LAYOUT_VERSION
// stands for: the size of BacktestEngine and of NativeExecutionConsumer, and
// the offset and size of each member the live runner's reader touches
// (tests/test_stream_engine_layout.cpp names them and compares them).
//
// Row forms, one per line:
//   PF_STREAM_LAYOUT_STAMP(<stamp>u)
//   PF_STREAM_LAYOUT_SIZE(<class>, <bytes>)
//   PF_STREAM_LAYOUT_MEMBER(<class>, <member path>, <offset>, <bytes>)
//
// Measured on Linux x86_64 with GNU libstdc++. No number here is edited by
// hand: when the layout moves, raise the stamp in include/pineforge/pineforge.h
// and replace every row below with the table the test prints for the new
// stamp. The preflight stage abi-pin-guard refuses a change of these rows that
// does not raise the stamp.
// expectation corrected: 22u -> 23u, because the engine tick copy became layout padding.
// The layout stamp covers the entry clock, booked total and output descriptor.
// In layout 25 the symbol and native state each gain a string and two
// vectors, shifting later members by 80 bytes.
// Layout 25 also includes running_calculations_ and has_stream_marks_ in the consumer.
PF_STREAM_LAYOUT_STAMP(25u)
PF_STREAM_LAYOUT_SIZE(BacktestEngine, 6544)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, active_equity_report_mode_, 1408, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, bar_magnifier_enabled_, 3144, 1)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, bars_in_market_, 1328, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, broker_state_hashes_, 1352, 24)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, chart_timezone_, 752, 32)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, current_bar_.close, 920, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, diag_input_bars_processed_, 5456, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, diag_magnifier_sample_ticks_processed_, 5480, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, diag_magnifier_sub_bars_processed_, 5472, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, diag_needs_aggregation_, 5492, 1)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, diag_script_bars_processed_, 5464, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, diag_script_tf_ratio_, 5488, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, equity_curve_, 1304, 24)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, execution_consumer_slot_.ptr, 5536, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, first_bar_open_, 1336, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, initial_capital_, 152, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, input_tf_, 3168, 32)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, last_error_, 5496, 32)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, last_run_status_, 5340, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, optional_report_mode_, 6393, 1)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, range_end_trades_, 984, 184)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, report_mode_, 6336, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, report_sink_state_.enabled, 5880, 1)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, report_sink_state_.receipt.complete, 6184, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, report_sink_state_.selected_equity_stream, 6296, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, script_tf_seconds_, 3232, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, security_eval_states_, 3728, 24)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, stream_phase_, 3560, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, trace_buffer_, 5352, 24)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, trace_names_, 5376, 24)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, trades_, 976, 8)
PF_STREAM_LAYOUT_SIZE(NativeExecutionConsumer, 12000)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, consumed_high_water_, 2304, 8)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, rows_current_, 2312, 1)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, running_spec_, 1752, 8)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, selected_epoch_.admitted_selected, 11424, 1)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, selected_epoch_.generation_counter, 11440, 8)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, selected_epoch_.phase_observed, 11425, 1)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, state_, 448, 1288)
