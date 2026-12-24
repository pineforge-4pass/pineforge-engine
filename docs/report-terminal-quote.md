# Report-only terminal chart quote

The quote is the chart's last price: its time and its close. It prices a position
that is still open at the end. Every run may give it, on any chart timeframe,
with or without finer bars. It matters where the run's own bars end at another
price or one chart bar earlier.

The harness gives it to a magnified intraday run, whose finer feed replaces the
chart's own bars. In every other run the last close comes from the chart input
itself, so it already is this price. The native chart feed is declared through
`PINEFORGE_RUN_REPORT_CHART_QUOTE` and its `_SHA256` pin. The harness verifies
that it is the original chart input, selects its terminal bar inside the original
inclusive requested range, and passes only its timestamp and close to the Pine
host. It does not register a security feed, change execution bars, or extend the
run.

`PineStrategyHost::present_report` puts this quote into the report after
completion. It changes the rows of positions that are still open
(`open_at_end`): exit time, exit price, profit and profit in percent, less an
exit fee worked out at the quote. Their `commission` is the entry fee already
paid and stays. The last point of the equity curve gets the quote's time and
keeps its amount, which goes by the run's own last price. The net profit stays,
too: it holds closed trades and the fees paid for open ones. Entry fields,
quantity, excursions, bar indexes, actual trades, hashes, trace and diagnostic
counters, and preceding equity points stay unchanged.

The quote is inert during active streams and failed runs, and when older than the
completed mark or more than one chart interval ahead. Repeated reports are
idempotent. This input is deliberately absent from the broker-state hash: its
immutable feed pin belongs to the caller's input manifest. No runtime C ABI
export or codegen change is needed; reserved numeric metadata keys bridge
generated strategies, and direct hosts have an explicit setter and clearer.

A selected-window run (`strategy_set_selected_window_v1`) takes the quote as a
pre-begin input only. Before its first admitted begin, and on every handle
without a selected window, the writers behave as above. Once the selected run
has sealed (completed, failed or aborted), none of them stores:
`set_report_terminal_quote` returns false, and `set_syminfo_metadata` for the two
reserved keys and `clear_report_terminal_quote` throw
`SelectedWindowQueryAfterSeal` (`selected_window_query_after_seal`) before any
store, whatever the value. The C export `strategy_set_syminfo_metadata` is void
and swallows that exception, so a caller checks `strategy_state_query_status_v1`,
which answers `PF_STATE_QUERY_SELECTED_WINDOW_AFTER_SEAL_V1` for exactly this
condition. The refusal latches no run failure, changes no error, status or first
cause, and leaves the captured report as it was, so a repeated read presents the
quote the run was given. `tests/test_selected_quote_seal.cpp` forces every route
and compares the host object's bytes across the rejected call.

The accepted window has two chart-grid points: the completed mark itself or
exactly one chart interval later. A month has no fixed length, so on a monthly
chart only the completed mark itself fits. Off-grid timestamps and quotes beyond
a session gap are inert. Direct hosts can inspect
`report_terminal_quote_applied(report)` without mutating state. The harness
returns `report_terminal_quote.applied` from the presented terminal timestamps
and logs `APPLIED` or `INERT` after the run, rather than treating declaration as
application. It reads timestamps only, not the exit price, so a quote stamped at
the completed mark itself, where the terminal timestamps already match without
it, logs `APPLIED` even if the engine declined it. A quote one interval later
is reported exactly. A quote persists on a
reused host until explicitly cleared.

Runtime fingerprint provenance includes the declared quote's timestamp, close
and native feed SHA-256, even when inert. ON and OFF fingerprints differ, as do
quotes differing in any of those three values; undeclared fingerprints retain
their old shape.

## Presentation fields and known limits

Derived report metrics count as presentation only while execution trades,
fills, book and state remain byte-identical.

| Group | Fields allowed to change |
|---|---|
| Synthetic `open_at_end` row | `exit_time`, tick-rounded `exit_price`, `pnl`, `pnl_pct` |
| Final equity point | `time_ms` |
| `metrics.equity` | Monthly/bar Sharpe and Sortino, CAGR and Calmar, through the final point's time. Drawdown and run-up percentages stay fixed because both use the amounts and bases saved during execution. |

Account run-up and drawdown keep the execution path's result.
The projected row retains its old `max_runup`, `max_drawdown` and
`exit_bar_index`: the quote does not invent a traversed path or an execution
bar. `buy_hold_return` and its percentage retain the last executed close.
The last equity point is relabelled, not appended, so the ordinary completed
mark disappears and the curve can have a two-interval gap; TradingView has an
additional point. Crossing a month boundary creates a one-point trailing
monthly bucket for Sharpe/Sortino and makes the previous equity point the
closing month's sample. Those derived metrics are not validated against
TradingView by the trade-only grader; only the terminal trade mark is evidenced.
