// Differential expectations for tests/test_adapter_range_end_relower.cpp.
//
// The adapter keeps the terminal trade rows separate from the account.
// The two remaining lots have a weighted entry of 101. The last point
// uses the close of 105. The strings use state_text's %.17g spelling.
//
// `kernel` is the kernel's own run-end producer
// (report_policy = KernelRecorded, report_open_position_at_end = true) on the
// same tape. The adapter's curve carries the entry fees from the opening fill
// and its extremes follow every look; the kernel's curve and extremes take
// the equity at each bar's close, where a lot's fees come with its close.
//
// The adapter dates a row on the script bar's open and the bare host at the
// fill's own time, here the close, so every fill hour is one bar apart
// between the halves. The final mark is the same bar on both.
// RE1–RE4, the kernel: expectation corrected: fill hours 0,2 -> 1,3, for that reason.

// Derived from rule 17 and rule 25 (machine play); no TradingView reading
// expectation corrected: both bounds 100800 -> 100000 and rise 0 -> 800, because the gain is open.
const Expected kRE1{"RE1",
    // Source: derived: rules-o :253 (6e), test_adapter_range_end_relower.cpp:305-310; expectation corrected: 100200/200 -> (100000 + (105 - 101) * 200)/((105 - 101) * 200), because the mark uses the chart close.
    "closed=0 report=2 | L 100 @0:100->3:105 pnl=500 comm=0 ru=500 dd=0 oae=1 | L 100 @2:102->3:105 pnl=300 comm=0 ru=300 dd=0 oae=1 | last[3] eq=100800 op=800 | maxeq=100000 mineq=100000 maxdd=0 maxru=800",
    // expectation corrected: bounds 100000 -> 100800 and rise 800 -> 0, because the closes
    // 100000, 100000, 100200, 100800 only make new peaks, and each starts the rise anew.
    "closed=0 report=2 | L 100 @1:100->3:105 pnl=500 comm=0 ru=500 dd=0 oae=1 | L 100 @3:102->3:105 pnl=300 comm=0 ru=300 dd=0 oae=1 | last[3] eq=100800 op=800 | maxeq=100800 mineq=100800 maxdd=0 maxru=0"};

// Both runs deduct 10.5 per lot for the estimated exit when computing profit.
// RE2 and RE3, the adapter: expectation corrected: 20.5 -> 10 and 20.699999999999999 -> 10.199999999999999,
// because the exit has not traded, so its fee is not shown.
// RE2 and RE3, the kernel: expectation corrected: 10 -> 20.5 and 10.199999999999999 -> 20.699999999999999,
// because its row counts like a close at the mark and shows both fees.
// RE2 and RE3, the kernel: expectation corrected: 20.699999999999999 -> 20.700000000000003 and
// 10.199999999999999 -> 10.200000000000001, as 1.16.0 has them, because a run that does not ask for
// ten digits rounds no money (docs/pages/native-engine.md, "How the account reckons").
// Derived from rule 17 (machine play); no TradingView reading
// expectation corrected: bounds 100779.8 -> 100000/99990 and rise 0 -> 789.8, because the entry lowers the balance.
const Expected kRE2{"RE2",
    // Source: derived: rules-o :253 (6e), test_adapter_range_end_relower.cpp:318-323; expectation corrected: 100179.8/200 -> (100000 + (105 - 101) * 200 - 20.20)/((105 - 101) * 200), because the mark uses the chart close.
    "closed=0 report=2 | L 100 @0:100->3:105 pnl=479.5 comm=10 ru=490 dd=10 oae=1 | L 100 @2:102->3:105 pnl=279.30000000000001 comm=10.199999999999999 ru=289.80000000000001 dd=10.199999999999999 oae=1 | last[3] eq=100779.8 op=800 | maxeq=100000 mineq=99990 maxdd=20.19999999999709 maxru=789.80000000000291",
    // expectation corrected: equity 100779.8 -> 100800, bounds 100000/99990 -> 100800, drop 20.2 -> 0
    // and rise 789.8 -> 0, because an open lot's fee is booked with its close: the closes are RE1's.
    "closed=0 report=2 | L 100 @1:100->3:105 pnl=479.5 comm=20.5 ru=490 dd=10 oae=1 | L 100 @3:102->3:105 pnl=279.30000000000001 comm=20.700000000000003 ru=289.80000000000001 dd=10.200000000000001 oae=1 | last[3] eq=100800 op=800 | maxeq=100800 mineq=100800 maxdd=0 maxru=0"};

// Derived from rule 17 (machine play); no TradingView reading
// expectation corrected: bounds 101379.8/98979.8 -> 100000/99990, drop 2400 -> 1020.2,
// rise 1800 -> 1389.8, because only the lots update the bounds.
const Expected kRE3{"RE3",
    // Source: derived: rules-o :253 (6e), test_adapter_range_end_relower.cpp:328-333; expectation corrected: 100179.8/200 -> (100000 + (105 - 101) * 200 - 20.20)/((105 - 101) * 200), because the mark uses the chart close.
    "closed=0 report=2 | L 100 @0:100->5:105 pnl=479.5 comm=10 ru=790 dd=1010 oae=1 | L 100 @2:102->5:105 pnl=279.30000000000001 comm=10.199999999999999 ru=589.79999999999995 dd=610.20000000000005 oae=1 | last[5] eq=100779.8 op=800 | maxeq=100000 mineq=99990 maxdd=1020.1999999999971 maxru=1389.8000000000029",
    // expectation corrected: equity 100779.8 -> 100800, bounds 100000/99990 -> 101400/99000, drop
    // 1020.2 -> 2400 and rise 1389.8 -> 1800, because the closes are 100000, 99000, 100200, 101400,
    // 99000 and 100800: 101400 - 99000 is the drop, 100800 - 99000 the rise.
    "closed=0 report=2 | L 100 @1:100->5:105 pnl=479.5 comm=20.5 ru=790 dd=1010 oae=1 | L 100 @3:102->5:105 pnl=279.30000000000001 comm=20.700000000000003 ru=589.79999999999995 dd=610.20000000000005 oae=1 | last[5] eq=100800 op=800 | maxeq=101400 mineq=99000 maxdd=2400 maxru=1800"};

const Expected kRE4{"RE4",
    "closed=1 report=1 | L 100 @0:100->2:102 pnl=200 comm=0 ru=200 dd=0 oae=0 | last[3] eq=100200 op=0 | maxeq=100200 mineq=100000 maxdd=0 maxru=200",
    // expectation corrected: low 100000 -> 100200 and rise 200 -> 0, because the best close starts the rise anew.
    "closed=1 report=1 | L 100 @1:100->3:102 pnl=200 comm=0 ru=200 dd=0 oae=0 | last[3] eq=100200 op=0 | maxeq=100200 mineq=100200 maxdd=0 maxru=0"};
