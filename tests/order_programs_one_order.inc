// Recorded on TradingView in December 2026. An id has one order: a call takes the
// place of the id's older order, whatever price that one waits for.
// cap, fills at, lots before, waiting orders, calls, trades
// A market call takes the place of the id's priced order, from this calculation.
{"2", "open", "B+2", "-", "entry:A:sell:1:stpfar entry:A:sell:1:mkt entry:B:buy:2:mkt", "3>2:1 3>Z:2 S1>2:2"},
{"3", "open", "B+3", "entry:D:sell:1:stpfar entry:D:sell:3:limfar", "entry:A:sell:1:stp5 entry:C:buy:1:mkt entry:A:sell:1:mkt", "2>3:1 3>Z:1 S1>3:3"},
{"3", "open", "B+4 B+2 C+4", "-", "cancel:P entry:A:sell:3:limfar entry:A:sell:2:mkt entry:B:buy:1:mkt", "4>3:2 4>Z:1 S1>3:4 S2>3:2 S3>3:4"},
{"3", "open", "B-1", "-", "entry:A:buy:2:stp3 entry:A:buy:3:stp4 cancel:B entry:B:sell:1:mkt entry:A:buy:2:mkt", "5>4:1 5>Z:2 S1>5:1"},
{"2", "open", "-", "-", "entry:B:sell:3:stp3 entry:B:sell:3:mkt close_all entry:B:sell:3:mkt entry:B:sell:1:lim4", "5>Z:1"},
// The same with a priced order from an earlier bar.
{"2", "open", "-", "entry:D:sell:2:stpfar entry:C:buy:3:limfar", "entry:C:buy:3:mkt entry:C:buy:2:mkt entry:D:sell:3:lim3", "2>3:2 3>Z:3"},
{"2", "open", "-", "entry:C:buy:3:stpfar entry:B:buy:1:stpfar", "entry:B:buy:3:mkt entry:B:buy:3:mkt entry:C:buy:3:stp5", "2>Z:3 3>Z:3"},
{"2", "open", "-", "entry:B:buy:1:stpfar entry:D:sell:3:stpfar", "entry:B:buy:2:mkt entry:B:buy:3:mkt entry:A:sell:2:mkt entry:D:sell:2:mkt", "2>3:3 3>Z:2 4>Z:2"},
{"2", "open", "-", "entry:B:sell:1:limfar entry:C:sell:3:limfar", "entry:B:sell:2:mkt entry:B:sell:2:mkt close_all entry:D:buy:1:mkt", "4>2:2 4>Z:1"},
{"2", "open", "-", "entry:B:sell:1:limfar entry:D:buy:3:stpfar", "entry:B:sell:1:mkt entry:B:sell:2:mkt entry:D:buy:1:lim3 cancel:A entry:A:buy:2:lim5 close:A:all:line6 cancel:B", "3>Z:1 5>Z:2"},
// strategy.order shares the key with an entry of the same id.
{"2", "open", "B+1", "-", "entry:C:buy:3:lim3 order:C:buy:2 cancel:A close:A:all:line4 order:A:sell:1", "2>Z:2 S1>5:1"},
{"2", "open", "-", "entry:C:sell:1:stpfar", "entry:B:sell:2:lim4 order:C:sell:2 order:B:sell:2:stp3 entry:B:sell:1:lim3 cancel:B", "2>Z:2"},
{"1", "open", "B+1", "entry:A:sell:1:stpfar", "order:B:buy:2 entry:D:sell:1:mkt cancel_all entry:A:sell:1:stpfar order:A:sell:2", "5>Z:1 S1>5:1"},
{"3", "close", "B+1", "-", "entry:C:buy:3:mkt entry:D:sell:2:limfar cancel:B order:D:sell:1 cancel:C", "S1>4:1"},
// A market order called twice corrects itself, alone or beside a priced order of another id.
{"2", "open", "-", "-", "entry:D:buy:3:mkt entry:D:buy:3:mkt entry:C:sell:1:mkt", "2>3:3 3>Z:1"},
{"2", "open", "-", "-", "entry:B:buy:1:mkt entry:B:buy:1:mkt entry:D:sell:3:mkt", "2>3:1 3>Z:3"},
{"2", "open", "-", "entry:A:sell:1:limfar", "cancel:D entry:B:buy:3:mkt close:B:half:line3 entry:B:buy:1:mkt entry:D:sell:2:stp3", "4>5:1 5>Z:2"},
{"2", "open", "-", "-", "order:C:sell:1:stp4 entry:A:buy:2:mkt entry:A:buy:3:mkt entry:B:sell:2:mkt cancel:C", "3>4:3 4>Z:2"},
{"2", "open", "-", "entry:C:sell:1:limfar", "entry:A:buy:0:mkt entry:A:buy:3:mkt entry:B:sell:2:mkt entry:B:sell:3:mkt entry:D:buy:2:stp3", "2>4:3 5>Z:6"},
// A market call, a priced call and a market call of one id: only the last one is left.
{"1", "open", "C-1", "entry:A:buy:2:limfar", "entry:A:buy:3:mkt entry:B:sell:3:mkt entry:D:buy:2:mkt entry:B:sell:2:stpfar entry:B:sell:3:mkt", "1>5:3 3>5:2 3>Z:3 S1>1:1"},
{"1", "open", "-", "entry:C:buy:3:limfar entry:C:buy:2:stpfar", "entry:C:buy:2:lim4 entry:B:buy:3:mkt entry:A:sell:3:mkt entry:B:buy:2:lim4 entry:B:buy:2:mkt", "1>Z:1 3>1:1 5>3:5"},
// With orders on the close: a later call of the id takes the place of a market entry called behind a close.
{"2", "close", "B+2 B+4", "entry:C:buy:3:limfar", "close:B:all:line1 entry:B:buy:2:mkt entry:B:buy:1:limfar", "S1>1:2 S2>1:4"},
{"2", "close", "B+3 B+1", "-", "close:B:all:line1 entry:A:sell:3:stpfar entry:D:sell:3:mkt entry:D:sell:3:stpfar", "S1>1:3 S2>1:1"},
{"3", "close", "B-2 B-2 C-3", "-", "close:C:all:line1 entry:A:buy:2:mkt order:P:sell:2 entry:B:sell:2:stpfar entry:A:buy:3:mkt entry:B:sell:3:stp3", "3>Z:2 6>Z:3 S1>1:2 S2>1:1 S2>5:1 S3>5:2 S3>Z:1"},
