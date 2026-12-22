# order_stop_grid_product_overflow

ceil(level / tick) is 2, and its product with tick overflows.

expectation corrected: refused -> runs, because TradingView counts such a price like any huge one. The run completes: the order stands at an infinite stop, no bar reaches it, and the script cancels it on bar 3. Source construction uses the finite literal `1.5e308`; it does not generate an infinity in Pine. The symbol fixture supplies positive finite mintick `1e+308` through the real `--syminfo` setter.

The paired completion control is `arith/order_stop_grid_product_finite`. The native boundary file is `tests/test_value_admission_arith.cpp`, row `order_stop_grid_product_overflow`. The C++ near-boundary/bit-control rows are stronger arithmetic identity checks than this completion-only process probe.

Bars follow a hand-written constant-feed rule: 40 minute bars from Unix ms 1700000040000, every OHLC value 100, volume 1. No market data. Margins and slippage are zero. The script cancels outstanding orders and closes any position on bar 3. `min_trades=0` permits a valid remote stop to stay unfilled; status/report completion is mandatory.

Authored only: no transpilation, compile, engine, or probe run in this lane. If the real codegen refuses this finite literal or another construct, retain the pinned runtime expectation and report the first diagnostic; do not count the refusal as S runtime coverage or infer a different expected code from its output.
