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
// expectation corrected: 35u -> 36u, because the engine class is made of a handle and nine parts now,
// and the fields of one part stand together, so every member below has another place. Members that
// left both classes since the last stamp make BacktestEngine 1344 bytes smaller (7520 to 6176) and
// the consumer 2824 (11248 to 8424). equity_curve_ and state_ hold more than before.
// expectation corrected: 36u -> 37u, because the consumer keeps the rows that a joined chart reads where
// others lie outside the hours: it is 64 bytes larger, and selected_epoch_ sits 64 bytes later.
// The consumer also keeps how the run's own bars of days are stamped, the dates that they show, the rows
// as its requests read them and on which evening a Monday opens: 216 bytes more. state_ and the members
// after it sit 16 bytes later, selected_epoch_ 216.
// BacktestEngine's list of all trading days also says whether the run has rows from ahead of it: the class is
// 8 bytes larger, and the members from trades_ on sit 8 bytes later.
// expectation corrected: 37u -> 39u (no release has 38), because the engine also keeps whether somebody has set the session's kind,
// regular or extended. bar_magnifier_enabled_ sits 1 byte later; no size and no other offset below moves.
// expectation corrected: 39u -> 40u, because the consumer keeps at its end the live row that waits for what trades
// behind its close, and behind which closes such rows have come: it grows from 8704 to 8776 bytes, and no offset moves.
PF_STREAM_LAYOUT_STAMP(40u)
PF_STREAM_LAYOUT_SIZE(BacktestEngine, 6184)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, active_equity_report_mode_, 3324, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, bar_magnifier_enabled_, 1078, 1)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, bars_in_market_, 3280, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, broker_state_hashes_, 3296, 24)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, chart_timezone_, 928, 32)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, current_bar_.close, 1296, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, diag_input_bars_processed_, 5080, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, diag_magnifier_sample_ticks_processed_, 5104, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, diag_magnifier_sub_bars_processed_, 5096, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, diag_needs_aggregation_, 5116, 1)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, diag_script_bars_processed_, 5088, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, diag_script_tf_ratio_, 5112, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, equity_curve_, 3248, 32)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, execution_consumer_slot_.ptr, 6176, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, first_bar_open_, 5712, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, initial_capital_, 264, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, input_tf_, 1080, 32)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, last_error_, 16, 32)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, last_run_status_, 8, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, optional_report_mode_, 5588, 1)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, range_end_trades_, 2992, 184)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, report_mode_, 5584, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, report_sink_state_.enabled, 5120, 1)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, report_sink_state_.receipt.complete, 5424, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, report_sink_state_.selected_equity_stream, 5544, 8)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, script_tf_seconds_, 1324, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, security_eval_states_, 5824, 24)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, stream_phase_, 5784, 4)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, trace_buffer_, 4976, 24)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, trace_names_, 5000, 24)
PF_STREAM_LAYOUT_MEMBER(BacktestEngine, trades_, 2984, 8)
PF_STREAM_LAYOUT_SIZE(NativeExecutionConsumer, 8776)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, consumed_high_water_, 2176, 8)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, rows_current_, 2184, 1)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, running_spec_, 1624, 8)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, selected_epoch_.admitted_selected, 8104, 1)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, selected_epoch_.generation_counter, 8120, 8)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, selected_epoch_.phase_observed, 8105, 1)
PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, state_, 224, 1392)
