// Differential expectations for tests/test_adapter_range_end_relower.cpp.
//
// The adapter keeps the terminal trade rows separate from the account.
// The two remaining lots have a weighted entry of 101. The last point
// uses the close of 105. The strings use state_text's %.17g spelling.
//
// `kernel` is the kernel's own run-end producer
// (report_policy = KernelRecorded, report_open_position_at_end = true) on the
// same tape. Both curves carry the entry fees from the opening fill.
//
// RE1–RE4 expectation corrected: fill hours 1,3 -> 0,2, because both
// hosts date fills at their bars' opens. The final mark keeps its own hour.

// Derived from rule 17 and rule 25 (machine play); no TradingView reading
// expectation corrected: both bounds 100800 -> 100000 and rise 0 -> 800, because the gain is open.
const Expected kRE1{"RE1",
    // Source: derived: rules-o :253 (6e), test_adapter_range_end_relower.cpp:305-310; expectation corrected: 100200/200 -> (100000 + (105 - 101) * 200)/((105 - 101) * 200), because the mark uses the chart close.
    "closed=0 report=2 | L 100 @0:100->3:105 pnl=500 comm=0 ru=500 dd=0 oae=1 | L 100 @2:102->3:105 pnl=300 comm=0 ru=300 dd=0 oae=1 | last[3] eq=100800 op=800 | maxeq=100000 mineq=100000 maxdd=0 maxru=800",
    // Source: derived: rules-o :253 (6e), test_adapter_range_end_relower.cpp:305-310; expectation corrected: 100200/200 -> (100000 + (105 - 101) * 200)/((105 - 101) * 200), because the mark uses the chart close.
    "closed=0 report=2 | L 100 @0:100->3:105 pnl=500 comm=0 ru=500 dd=0 oae=1 | L 100 @2:102->3:105 pnl=300 comm=0 ru=300 dd=0 oae=1 | last[3] eq=100800 op=800 | maxeq=100000 mineq=100000 maxdd=0 maxru=800"};

// Both runs deduct 10.5 per lot for the estimated exit when computing profit.
// RE2 and RE3 expectation corrected: 20.5 -> 10 and 20.699999999999999 -> 10.199999999999999,
// because the exit has not traded, so its fee is not shown.
// Derived from rule 17 (machine play); no TradingView reading
// expectation corrected: bounds 100779.8 -> 100000/99990 and rise 0 -> 789.8, because the entry lowers the balance.
const Expected kRE2{"RE2",
    // Source: derived: rules-o :253 (6e), test_adapter_range_end_relower.cpp:318-323; expectation corrected: 100179.8/200 -> (100000 + (105 - 101) * 200 - 20.20)/((105 - 101) * 200), because the mark uses the chart close.
    "closed=0 report=2 | L 100 @0:100->3:105 pnl=479.5 comm=10 ru=490 dd=10 oae=1 | L 100 @2:102->3:105 pnl=279.30000000000001 comm=10.199999999999999 ru=289.80000000000001 dd=10.199999999999999 oae=1 | last[3] eq=100779.8 op=800 | maxeq=100000 mineq=99990 maxdd=20.19999999999709 maxru=789.80000000000291",
    // Source: derived: rules-o :253 (6e), test_adapter_range_end_relower.cpp:318-323; expectation corrected: 100179.8/200 -> (100000 + (105 - 101) * 200 - 20.20)/((105 - 101) * 200), because the mark uses the chart close.
    "closed=0 report=2 | L 100 @0:100->3:105 pnl=479.5 comm=10 ru=490 dd=10 oae=1 | L 100 @2:102->3:105 pnl=279.30000000000001 comm=10.199999999999999 ru=289.80000000000001 dd=10.199999999999999 oae=1 | last[3] eq=100779.8 op=800 | maxeq=100000 mineq=99990 maxdd=20.19999999999709 maxru=789.80000000000291"};

// Derived from rule 17 (machine play); no TradingView reading
// expectation corrected: bounds 101379.8/98979.8 -> 100000/99990, drop 2400 -> 1020.2,
// rise 1800 -> 1389.8, because only the lots update the bounds.
const Expected kRE3{"RE3",
    // Source: derived: rules-o :253 (6e), test_adapter_range_end_relower.cpp:328-333; expectation corrected: 100179.8/200 -> (100000 + (105 - 101) * 200 - 20.20)/((105 - 101) * 200), because the mark uses the chart close.
    "closed=0 report=2 | L 100 @0:100->5:105 pnl=479.5 comm=10 ru=790 dd=1010 oae=1 | L 100 @2:102->5:105 pnl=279.30000000000001 comm=10.199999999999999 ru=589.79999999999995 dd=610.20000000000005 oae=1 | last[5] eq=100779.8 op=800 | maxeq=100000 mineq=99990 maxdd=1020.1999999999971 maxru=1389.8000000000029",
    // Source: derived: rules-o :253 (6e), test_adapter_range_end_relower.cpp:328-333; expectation corrected: 100179.8/200 -> (100000 + (105 - 101) * 200 - 20.20)/((105 - 101) * 200), because the mark uses the chart close.
    "closed=0 report=2 | L 100 @0:100->5:105 pnl=479.5 comm=10 ru=790 dd=1010 oae=1 | L 100 @2:102->5:105 pnl=279.30000000000001 comm=10.199999999999999 ru=589.79999999999995 dd=610.20000000000005 oae=1 | last[5] eq=100779.8 op=800 | maxeq=100000 mineq=99990 maxdd=1020.1999999999971 maxru=1389.8000000000029"};

const Expected kRE4{"RE4",
    "closed=1 report=1 | L 100 @0:100->2:102 pnl=200 comm=0 ru=200 dd=0 oae=0 | last[3] eq=100200 op=0 | maxeq=100200 mineq=100000 maxdd=0 maxru=200",
    "closed=1 report=1 | L 100 @0:100->2:102 pnl=200 comm=0 ru=200 dd=0 oae=0 | last[3] eq=100200 op=0 | maxeq=100200 mineq=100000 maxdd=0 maxru=200"};
