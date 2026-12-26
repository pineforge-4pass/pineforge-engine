// Made-up order programs for the order link replay, tab-separated, the header line first.
// Read by test_order_link_programs.cpp. Each program places its open lots one bar at a time,
// may leave orders resting from the bar before, then sends its calls on one bar. Market
// orders fill at the next open ("open") or at the same close ("close"). A "far" price stays
// out of reach; a plain number is a distance the next bar has already passed. "trades" lists
// pieces opener>closer:units, with Z for units still open at the end; the trades and the final
// position are compared. "absent exits": an exit names an id that never opens, so it closes
// nothing. "programs": entries, orders, closes and cancels on a flat chart. From 7 on several
// entries come in one calculation, on both sides. Each call gets its units, and the limit on
// entries its answer, as if the calls before it had filled. Then all buys fill before the sells,
// with these units. "default" is a size that the call leaves out: 1 unit. "closes": a close
// of one id, of half a lot, or of every lot. "exits": exits out of reach or filled at the open.
{"absent exits", R"PFTSV(set	test	n	cap	fills at	open lots	resting since an earlier bar	calls	book after each call	orders at the end	trades	exits at the end	cover at the end	ids before	bars	close rule
own-x	own	1	2	open	B+2	-	exit:X:C:all:sell:stp1	B+2	-	S1>Z:2	-	-	-	2025-01-06T00:00Z 100,100.5,99.5,100.25 100.25,100.75,99.75,100.5 100.5,101,100,100.75	FIFO
own-x	own	2	2	open	-	-	exit:X:B:all:buy:stp2 entry:C:sell:1:mkt	0 C-1	2:sell:1:mkt	2>Z:1	-	-	-	2025-01-06T00:00Z 100,100.5,99.5,100.25 100.25,100.75,99.75,100.5 100.5,101,100,100.75	FIFO
)PFTSV"},
{"programs", R"PFTSV(set	test	n	cap	fills at	open lots	resting since an earlier bar	calls	book after each call	orders at the end	trades	close rule
own-p	own	1	2	open	-	-	order:P:buy:2	P+2	1:buy:2:mkt	1>Z:2	FIFO
own-p	own	2	2	open	B+3	-	close:B:all:line1	0	1:sell:3:mkt	S1>1:3	FIFO
own-p	own	3	2	open	B-1	-	entry:C:sell:2:mkt	B-1/C-2	1:sell:2:mkt	1>Z:2 S1>Z:1	FIFO
own-p	own	4	1	open	B+2	-	entry:C:buy:1:mkt	B+2	-	S1>Z:2	FIFO
own-p	own	5	2	close	-	entry:D:sell:1:limfar	cancel:D entry:B:buy:1:mkt	0 B+1	2:buy:1:mkt	2>Z:1	FIFO
own-p	own	6	2	open	B+1 C+2	-	close_all	0	1:sell:3:mkt	S1>1:1 S2>1:2	FIFO
own-p	own	7	1	open	-	-	entry:A:buy:2:mkt entry:B:sell:3:mkt	A+2 B-3	1:buy:2:mkt 2:sell:5:mkt	1>2:2 2>Z:3	FIFO
own-p	own	8	1	open	-	-	entry:B:sell:3:mkt entry:A:buy:2:mkt	B-3 A+2	1:sell:3:mkt 2:buy:5:mkt	2>1:3 2>Z:2	FIFO
own-p	own	9	1	close	-	-	entry:A:buy:2:mkt entry:B:sell:3:mkt entry:C:buy:1:mkt	A+2 B-3 C+1	1:buy:2:mkt 2:sell:5:mkt 3:buy:4:mkt	1>2:2 3>2:3 3>Z:1	FIFO
own-p	own	10	1	open	D+4	-	entry:B:sell:3:mkt entry:A:buy:2:mkt	B-3 A+2	1:sell:7:mkt 2:buy:5:mkt	S1>1:4 2>1:3 2>Z:2	FIFO
own-p	own	11	1	open	D-4	-	entry:A:buy:2:mkt entry:B:sell:3:mkt entry:C:sell:1:mkt	A+2 B-3 B-3	1:buy:6:mkt 2:sell:5:mkt	S1>1:4 1>2:2 2>Z:3	FIFO
own-p	own	12	7	open	D-4	-	entry:A:buy:2:mkt entry:B:sell:3:mkt entry:C:sell:1:mkt	A+2 B-3 B-3/C-1	1:buy:6:mkt 2:sell:5:mkt 3:sell:1:mkt	S1>1:4 1>2:2 2>Z:3 3>Z:1	FIFO
own-p	own	13	7	open	D+4	-	entry:A:buy:default:mkt entry:B:sell:default:mkt entry:C:sell:default:mkt	D+4/A+1 B-1 B-1/C-1	1:buy:1:mkt 2:sell:6:mkt 3:sell:1:mkt	S1>2:4 1>2:1 2>Z:1 3>Z:1	FIFO
own-p	own	14	1	open	D+4	-	entry:B:sell:3:mkt close:D:all:line1 entry:A:buy:2:mkt	B-3 B-3 A+2	1:sell:7:mkt 3:buy:5:mkt	S1>1:4 3>1:3 3>Z:2	FIFO
own-p	own	15	1	open	D+4	-	close:D:all:line1 entry:B:sell:3:mkt entry:A:buy:2:mkt	0 B-3 A+2	1:sell:4:mkt 2:sell:3:mkt 3:buy:5:mkt	S1>1:4 3>2:3 3>Z:2	FIFO
own-p	own	16	1	open	D+4	-	entry:A:buy:2:lim1 close:D:all:line1 entry:C:buy:1:mkt	D+4 0 C+1	2:sell:4:mkt 3:buy:1:mkt	S1>2:4 3>Z:1	FIFO
)PFTSV"},
{"closes", R"PFTSV(set	test	n	cap	fills at	open lots	resting since an earlier bar	calls	book after each call	orders at the end	trades	exits at the end	cover at the end	ids before	bars	close rule
own-c	own	1	3	open	B+2 C+3	-	close:C:all:line1	B+2	1:sell:3:mkt	S1>Z:2 S2>1:3	1@S2:3	1:covering	-	2025-01-06T00:00Z 100,100.5,99.5,100.25 100.25,100.75,99.75,100.5 100.5,101,100,100.75	ANY
own-c	own	2	2	open	B-1 C-2	-	close_all	0	1:buy:3:mkt	S1>1:1 S2>1:2	1@S1:1 1@S2:2	1:covering	-	2025-01-06T00:00Z 100,100.5,99.5,100.25 100.25,100.75,99.75,100.5 100.5,101,100,100.75	ANY
own-c	own	3	2	open	C+4	-	close:C:half:line1	C+2	1:sell:2:mkt	S1>1:2 S1>Z:2	1@S1:2	1:covering	-	2025-01-06T00:00Z 100,100.5,99.5,100.25 100.25,100.75,99.75,100.5 100.5,101,100,100.75	ANY
)PFTSV"},
{"exits", R"PFTSV(set	test	n	cap	fills at	open lots	resting since an earlier bar	calls	book after each call	orders at the end	trades	exits at the end	cover at the end	ids before	bars	close rule
own-e	own	1	2	open	B+2	-	exit:X:B:all:sell:limfar	B+2	-	S1>Z:2	1@S1:2	1:covering	-	2025-01-06T00:00Z 100,100.5,99.5,100.25 100.25,100.75,99.75,100.5 100.5,101,100,100.75	FIFO
own-e	own	2	2	open	B-3	-	exit:Y:B:all:buy:stp2	B-3	-	S1>1:3	1@S1:3	1:covering	-	2025-01-06T00:00Z 100,100.5,99.5,100.25 100.25,100.75,99.75,100.5 100.5,101,100,100.75	FIFO
own-e	own	3	2	open	B-2 C-1	-	exit:V:*:all:buy:limfar	B-2/C-1	-	S1>Z:2 S2>Z:1	1@S1:2 1@S2:1	1:covering	-	2025-01-06T00:00Z 100,100.5,99.5,100.25 100.25,100.75,99.75,100.5 100.5,101,100,100.75	FIFO
)PFTSV"},
