# max_position_size_na

Observed: `strategy.risk.max_position_size(na)` stops the run. Here the call
on bar 5 comes before the entry. Only omitting the call leaves the size
unlimited.

The error number `RE10001` and the wording are derived from the zero and
negative size cases: “Invalid value of the 'contracts' argument in
'strategy.risk.max_position_size'. It must be > 0.”

expectation corrected: min_trades 1 -> 0, because the call stops the run
before the first order.

Feed rule for i=0..39: timestamp=1736121600000+60000*i, O=100, H=101,
L=99, C=100, volume=1000+10*i. All bars are synthetic and finite. No engine,
compiler, transpiler, test or corpus was run while authoring this probe.
