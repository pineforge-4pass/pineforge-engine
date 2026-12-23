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
// Each of the consumer's two bar view bindings also holds the chart-only bars.
// The equity fold keeps one double fewer, so later engine members sit 8 bytes earlier.
// expectation corrected: 25u -> 26u, because BacktestEngine gains the virtual set_host_symbol_string
// and NativeRunSpec keeps max_unfilled_orders, a word after exact_waypoint_execution, so the
// consumer's state_ grows by 8 bytes and every consumer member after it moves by 8; no other
// size or offset moves.
// expectation corrected: 26u -> 27u, because the native margin policy options leave the run spec,
// so the consumer's state_ is 104 bytes smaller, the members after it up to rows_current_ sit 112
// bytes earlier, and selected_epoch_ and the consumer's size move by 216; BacktestEngine does not move.
// expectation corrected: 27u -> 28u, because the order machine now stores
// live and projected balances behind the consumer's order link pointer.
// expectation corrected: 28u -> 29u, because the engine and consumer classes changed since the
// last stamp (measured again below): BacktestEngine grows from 6576 to 7336 bytes, the members from
// stream_phase_ on sit 760 bytes later, those before it up to 16 bytes earlier, and the consumer is
// 200 bytes smaller.
// expectation corrected: 29u -> 30u, because drawing copies changed the layouts
// of DrawingFile, DrawingLabelSource and DrawingSlot.
// expectation corrected: 30u -> 31u, because the run-memory stores grow BacktestEngine from 7336 to
// 7520 bytes (members from stream_phase_ on sit 96 bytes later, those from last_run_status_ on 184
// bytes later) and the consumer's selected_epoch_ sits 24 bytes earlier in an 11648-byte consumer.
// expectation corrected: 31u -> 32u, because the run virtuals take the bar magnifier switch as an
// int; no size or offset moves.
// expectation corrected: 32u -> 33u, because SymInfo and NativeRunSpec each gain two strings of 32
// bytes, regular_hours and extended_hours: BacktestEngine grows from 7520 to 7584 bytes and
// NativeExecutionConsumer from 11648 to 11712, the members after them sit 64 bytes later and state_
// is 64 bytes larger.
// The consumer also keeps the bounds on a program's lists behind one pointer, where the number of
// map pairs stood; that moves no size and no offset.
// BacktestEngine also gains the virtuals set_aux_security_feed_borrowed, hours_end_requests,
// set_currency_rate_series and set_chart_bars, and has_account_currency_fx_at becomes one, which
// move none either.
// expectation corrected: 33u -> 34u, because up to 1,024 values of a series or of an indicator's
// window lie in one block, the consumer stores how far a run has come on its calendar in place of
// its interval cache, and the scratch stores, the lot totals, the aggregator and an order's
// binding each keep one member more. No size and no offset below moves.
// expectation corrected: 34u -> 35u, because the consumer loses the switch between two forms of a
// journal step, a list nobody filled and four members nobody read: it is 80 bytes smaller and
// selected_epoch_ sits 80 bytes earlier.
// NativeMarginModel also gains the bool margin_call_covers_cost: state_ is 8 bytes larger, and the
// consumer's members after it and its size move by 8.
// Members that nobody read any more leave both classes. BacktestEngine is 64 bytes smaller: the
// members from chart_timezone_ on sit 8 bytes earlier, those from input_tf_ on 16, and
// optional_report_mode_ 64. The consumer is 392 bytes smaller: state_ and the members after it sit
// 32 bytes earlier, selected_epoch_ 304.
PF_STREAM_LAYOUT_STAMP(35u)
PF_STREAM_LAYOUT_SIZE(BacktestEngine, 7520)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, active_equity_report_mode_, 1480, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, bar_magnifier_enabled_, 3208, 1)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, bars_in_market_, 1400, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, broker_state_hashes_, 1424, 24)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, chart_timezone_, 840, 32)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, current_bar_.close, 1008, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, diag_input_bars_processed_, 6472, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, diag_magnifier_sample_ticks_processed_, 6496, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, diag_magnifier_sub_bars_processed_, 6488, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, diag_needs_aggregation_, 6508, 1)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, diag_script_bars_processed_, 6480, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, diag_script_tf_ratio_, 6504, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, equity_curve_, 1376, 24)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, execution_consumer_slot_.ptr, 6552, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, first_bar_open_, 1408, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, initial_capital_, 152, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, input_tf_, 3224, 32)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, last_error_, 6512, 32)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, last_run_status_, 6356, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, optional_report_mode_, 7369, 1)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, range_end_trades_, 1064, 184)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, report_mode_, 7360, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, report_sink_state_.enabled, 6896, 1)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, report_sink_state_.receipt.complete, 7200, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, report_sink_state_.selected_equity_stream, 7320, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, script_tf_seconds_, 3288, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, security_eval_states_, 4656, 24)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, stream_phase_, 4488, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, trace_buffer_, 6368, 24)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, trace_names_, 6392, 24)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, trades_, 1056, 8)
PF_STREAM_LAYOUT_SIZE(NativeExecutionConsumer, 11248)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, consumed_high_water_, 2272, 8)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, rows_current_, 2280, 1)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, running_spec_, 1720, 8)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, selected_epoch_.admitted_selected, 10768, 1)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, selected_epoch_.generation_counter, 10784, 8)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, selected_epoch_.phase_observed, 10769, 1)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, state_, 416, 1296)
