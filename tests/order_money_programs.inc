// Derived, not measured
// The long loses as much equity as the margin requirement falls.
{"capital=1000;long=1;short=1;slippage=0;fee=percent 0;step=0.01;tick=0.01;point=1",
 "1", "no", "-", "-",
 "10000,10000,10000,10000 10000,10100,9900,10000 "
 "10000,10000,10000,10000 10000,10000,10000,10000 "
 "10000,10000,10000,10000 10000,10000,10000,10000 "
 "10000,10000,10000,10000 10000,10000,10000,10000 "
 "10000,10000,10000,10000 10000,10000,10000,10000",
 "0.1 U=entry:A:buy:10:mkt",
 "1:U:+10@10000:mkt",
 "0,10,10,10,10,10,10,10,10,10"},
// At 101 the short is 20 short of margin. Four lots of 19 steps buy back 0.76.
{"capital=1000;long=1;short=1;slippage=0;fee=percent 0;step=0.01;tick=0.01;point=1",
 "1", "no", "-", "-",
 "10000,10000,10000,10000 10000,10100,9900,10000 "
 "10000,10000,10000,10000 10000,10000,10000,10000 "
 "10000,10000,10000,10000 10000,10000,10000,10000 "
 "10000,10000,10000,10000 10000,10000,10000,10000 "
 "10000,10000,10000,10000 10000,10000,10000,10000 10000",
 "0.1 U=entry:A:sell:10:mkt",
 "1:U:-10@10000:mkt 1:Margin:+0.76@10100:mkt",
 "0,-9.24,-9.24,-9.24,-9.24,-9.24,-9.24,-9.24,-9.24,-9.24"},
// Derived, not measured. A call in the entry's own bar leaves the entry's exit working.
{"capital=10000;long=0.5;short=0.5;slippage=0;fee=order 0;step=1;tick=0.01;point=1",
 "1", "no", "-", "-",
 "10000,10000,10000,10000 10000,10001,9800,9820 "
 "9820,9820,9820,9820 9820,9820,9820,9820 "
 "9820,9820,9820,9820 9820,9820,9820,9820 "
 "9820,9820,9820,9820 9820,9820,9820,9820 "
 "9820,9820,9820,9820 9820,9820,9820,9820 "
 "9820",
 "0.1 S=entry:S:sell:200:mkt X=exit:X:S:all:buy:lim9850",
 "1:S:-200@10000:mkt 1:Margin:+1@10001:mkt 1:X:+199@9850:lim",
 "0,0,0,0,0,0,0,0,0,0"},
// Derived, not measured. An exit first called at that bar's close fills in
// the next one, at its level.
{"capital=10000;long=0.5;short=0.5;slippage=0;fee=order 0;step=1;tick=0.01;point=1",
 "1", "no", "-", "-",
 "10000,10000,10000,10000 10000,10001,9800,9900 "
 "9900,10020,9890,10010 10010,10010,10010,10010 "
 "10010,10010,10010,10010 10010,10010,10010,10010 "
 "10010,10010,10010,10010 10010,10010,10010,10010 "
 "10010,10010,10010,10010 10010,10010,10010,10010 "
 "10010",
 "0.1 S=entry:S:sell:200:mkt | 1.1 X=exit:X:S:all:buy:stp10001",
 "1:S:-200@10000:mkt 1:Margin:+1@10001:mkt 2:X:+199@10001:stp",
 "0,-199,0,0,0,0,0,0,0,0"},
// Derived, not measured. After a call the exit works for what is left, in the rest of the bar.
{"capital=10000;long=0.5;short=0.5;slippage=0;fee=order 2;step=1;tick=0.01;point=1",
 "1", "no", "-", "-",
 "10000,10000,10000,10000 10000,10050,9950,10000 "
 "10000,10400,9500,9550 9550,9550,9550,9550 "
 "9550,9550,9550,9550 9550,9550,9550,9550 "
 "9550,9550,9550,9550 9550,9550,9550,9550 "
 "9550,9550,9550,9550 9550,9550,9550,9550 "
 "9550",
 "0.1 S=entry:S:sell:180:mkt X=exit:X:S:all:buy:lim9600",
 "1:S:-180@10000:mkt 2:Margin:+4@10400:mkt 2:X:+176@9600:lim",
 "0,-180,0,0,0,0,0,0,0,0"},
// Derived, not measured. A refused turn leaves the stop asleep beyond its
// level. The call wakes it, and it fills at the call's price.
{"capital=10000;long=0.5;short=0.5;slippage=0;fee=order 2;step=1;tick=0.01;point=1",
 "1", "no", "-", "-",
 "10000,10000,10000,10000 10000,10010,9950,9980 "
 "10080,10100,10060,10070 10020,10020,10020,10020 "
 "10020,10020,10020,10020 10020,10020,10020,10020 "
 "10020,10020,10020,10020 10020,10020,10020,10020 "
 "10020,10020,10020,10020 10020,10020,10020,10020 "
 "10020",
 "0.1 S=entry:S:sell:199:mkt X=exit:X:S:all:buy:stp10050 | 1.1 L=entry:L:buy:201:mkt "
 "Y=exit:X:S:all:buy:stp10050",
 "1:S:-199@10000:mkt 2:Margin:+12@10080:mkt 2:Y:+187@10080:stp",
 "0,-199,0,0,0,0,0,0,0,0"},
// Derived, not measured. With money enough there is no call, and the stop sleeps on.
{"capital=20000;long=0.5;short=0.5;slippage=0;fee=order 2;step=1;tick=0.01;point=1",
 "1", "no", "-", "-",
 "10000,10000,10000,10000 10000,10010,9950,9980 "
 "10080,10100,10060,10070 10020,10020,10020,10020 "
 "10020,10020,10020,10020 10020,10020,10020,10020 "
 "10020,10020,10020,10020 10020,10020,10020,10020 "
 "10020,10020,10020,10020 10020,10020,10020,10020 "
 "10020",
 "0.1 S=entry:S:sell:199:mkt X=exit:X:S:all:buy:stp10050 | 1.1 L=entry:L:buy:401:mkt "
 "Y=exit:X:S:all:buy:stp10050",
 "1:S:-199@10000:mkt",
 "0,-199,-199,-199,-199,-199,-199,-199,-199,-199"},
// Derived, not measured. An exit that a call has brought back follows the script's later price.
{"capital=10000;long=0.5;short=0.5;slippage=0;fee=order 2;step=1;tick=0.01;point=1",
 "1", "no", "-", "-",
 "10000,10000,10000,10000 10000,10010,9960,9980 "
 "10000,10100,9880,9950 9950,9960,9550,9580 "
 "9580,9600,9480,9520 9520,9520,9520,9520 "
 "9520,9520,9520,9520 9520,9520,9520,9520 "
 "9520,9520,9520,9520 9520,9520,9520,9520 "
 "9520",
 "0.1 S=entry:S:sell:199:mkt X=exit:X:S:all:buy:lim9700 | 1.1 Y=exit:X:S:all:buy:lim9600 | "
 "2.1 Z=exit:X:S:all:buy:lim9500 | 3.1 W=exit:X:S:all:buy:lim9500",
 "1:S:-199@10000:mkt 2:Margin:+16@10100:mkt 4:W:+183@9500:lim",
 "0,-199,-183,-183,0,0,0,0,0,0"},
// Derived, not measured. Slippage moves the call's price past the stop,
// but not the market: the stop waits for its level.
{"capital=10000;long=0.5;short=0.5;slippage=2;fee=order 2;step=1;tick=0.01;point=1",
 "1", "no", "-", "-",
 "10000,10000,10000,10000 10000,10010,9960,9980 "
 "10000,10050,9940,9970 9970,10060,9960,10040 "
 "10040,10040,10040,10040 10040,10040,10040,10040 "
 "10040,10040,10040,10040 10040,10040,10040,10040 "
 "10040,10040,10040,10040 10040,10040,10040,10040 "
 "10040",
 "0.1 S=entry:S:sell:199:mkt X=exit:X:S:all:buy:stp10051",
 "1:S:-199@9998:mkt 2:Margin:+8@10052:mkt 3:X:+191@10053:stp",
 "0,-199,-191,0,0,0,0,0,0,0"},
// Derived, not measured. Two exits share what a call leaves in the order
// of their calls, and fill in the order of their prices.
{"capital=10000;long=0.5;short=0.5;slippage=0;fee=order 0;step=1;tick=0.01;point=1",
 "1", "no", "-", "-",
 "10000,10000,10000,10000 10000,10001,9500,9550 "
 "9550,9550,9550,9550 9550,9550,9550,9550 "
 "9550,9550,9550,9550 9550,9550,9550,9550 "
 "9550,9550,9550,9550 9550,9550,9550,9550 "
 "9550,9550,9550,9550 9550,9550,9550,9550 "
 "9550",
 "0.1 S=entry:S:sell:200:mkt X=exit:X:S:100:buy:lim9600 Y=exit:Y:S:100:buy:lim9800",
 "1:S:-200@10000:mkt 1:Margin:+1@10001:mkt 1:Y:+99@9800:lim 1:X:+100@9600:lim",
 "0,0,0,0,0,0,0,0,0,0"},
// Derived, not measured. A call brings all three exits back; the third
// gets what the first two leave.
{"capital=10000;long=0.5;short=0.5;slippage=0;fee=order 2;step=1;tick=0.01;point=1",
 "1", "no", "-", "-",
 "10000,10000,10000,10000 10000,10050,9950,10000 "
 "10000,10400,9500,9550 9550,9550,9550,9550 "
 "9550,9550,9550,9550 9550,9550,9550,9550 "
 "9550,9550,9550,9550 9550,9550,9550,9550 "
 "9550,9550,9550,9550 9550,9550,9550,9550 "
 "9550",
 "0.1 S=entry:S:sell:180:mkt X=exit:X:S:60:buy:lim9700 Y=exit:Y:S:60:buy:lim9600 "
 "Z=exit:Z:S:all:buy:stp10600",
 "1:S:-180@10000:mkt 2:Margin:+4@10400:mkt 2:X:+60@9700:lim 2:Y:+60@9600:lim",
 "0,-180,-56,-56,-56,-56,-56,-56,-56,-56"},
// Recorded on TradingView with other numbers. Half of the equity per
// entry. On one bar the script closes its short, enters long, closes the
// long and enters short. There is no long to close yet, and the second
// short would leave more than the account can carry.
{"capital=10000;long=1;short=1;slippage=0;fee=percent 0;step=1;tick=0.01;point=1",
 "1", "yes", "-", "-",
 "10000,10000,10000,10000 10000,10000,9900,9900 "
 "9900,9950,9900,9950 9950,9950,9950,9950 "
 "9950,9950,9950,9950 9950,9950,9950,9950 "
 "9950,9950,9950,9950 9950,9950,9950,9950 "
 "9950,9950,9950,9950 9950,9950,9950,9950 "
 "9950",
 "0.1 1=entry:S:sell:50:mkt | 1.1 2=close:S:all:line1 3=entry:L:buy:50:mkt "
 "4=close:L:all:line2 5=entry:S:sell:50:mkt | 4.1 6=close_all",
 "0:1:-50@10000:mkt 1:2:+50@9900:mkt 1:3:+50@9900:mkt 4:6:-50@9950:mkt",
 "0,-50,50,50,50,0,0,0,0,0"},
// Recorded on TradingView with other numbers. The same calls with all of
// the equity, traded at the next open.
{"capital=10000;long=1;short=1;slippage=0;fee=percent 0;step=1;tick=0.01;point=1",
 "1", "no", "-", "-",
 "10000,10000,10000,10000 10000,10000,9900,9900 "
 "9900,9950,9900,9950 9950,9950,9950,9950 "
 "9950,9950,9950,9950 9950,9950,9950,9950 "
 "9950,9950,9950,9950 9950,9950,9950,9950 "
 "9950,9950,9950,9950 9950,9950,9950,9950 "
 "9950",
 "0.1 1=entry:S:sell:100:mkt | 1.1 2=close:S:all:line1 3=entry:L:buy:102:mkt "
 "4=close:L:all:line2 5=entry:S:sell:102:mkt | 4.1 6=close_all",
 "1:1:-100@10000:mkt 2:2:+100@9900:mkt 2:3:+102@9900:mkt 5:6:-102@9950:mkt",
 "0,-100,102,102,102,0,0,0,0,0"},
// Derived, not measured. The first calls with twenty times the money: now
// the second short trades too.
{"capital=200000;long=1;short=1;slippage=0;fee=percent 0;step=1;tick=0.01;point=1",
 "1", "yes", "-", "-",
 "10000,10000,10000,10000 10000,10000,9900,9900 "
 "9900,9950,9900,9950 9950,9950,9950,9950 "
 "9950,9950,9950,9950 9950,9950,9950,9950 "
 "9950,9950,9950,9950 9950,9950,9950,9950 "
 "9950,9950,9950,9950 9950,9950,9950,9950 "
 "9950",
 "0.1 1=entry:S:sell:50:mkt | 1.1 2=close:S:all:line1 3=entry:L:buy:50:mkt "
 "4=close:L:all:line2 5=entry:S:sell:50:mkt | 4.1 6=close_all",
 "0:1:-50@10000:mkt 1:2:+50@9900:mkt 1:3:+50@9900:mkt 1:5:-100@9900:mkt 4:6:+50@9950:mkt",
 "0,-50,-50,-50,-50,0,0,0,0,0"},
// Recorded on TradingView. Units and fills are the recorded ones; prices,
// fee and capital are one and a half times. A long of two fifths of the
// equity is closed and a short is opened at the next open. The whole short
// fills; the fees leave it short of money in its first bar.
{"capital=29874852000;long=1;short=1;slippage=0;fee=unit 1500;step=1;tick=0.5;point=200",
 "1", "no", "L", "L:+1952@61200",
 "61380,61380,61380,61380 61380,61416,61272,61305 "
 "61305,61305,61305,61305 61305,61305,61305,61305 "
 "61305,61305,61305,61305 61305,61305,61305,61305 "
 "61305,61305,61305,61305 61305,61305,61305,61305 "
 "61305,61305,61305,61305 61305,61305,61305,61305 "
 "61305",
 "0.1 1=close:L:all:line1 2=entry:T:sell:4872:mkt",
 "1:1:-1952@61380:mkt 1:2:-4872@61380:mkt 1:Margin:+1@61380:mkt 1:Margin:+20@61416:mkt",
 "1952,-4851,-4851,-4851,-4851,-4851,-4851,-4851,-4851,-4851"},
// Recorded on TradingView. Units and fills are the recorded ones; prices,
// fee and capital are one and a half times. One stop turns a small long
// into a short inside the bar, and the calls follow it.
{"capital=30189266100;long=1;short=1;slippage=0;fee=unit 1500;step=1;tick=0.5;point=200",
 "1", "no", "L", "L:+498@60558",
 "60456,60456,60456,60456 60450,60498,60420,60489 "
 "60489,60669,60489,60594 60594,60594,60594,60594 "
 "60594,60594,60594,60594 60594,60594,60594,60594 "
 "60594,60594,60594,60594 60594,60594,60594,60594 "
 "60594,60594,60594,60594 60594,60594,60594,60594 "
 "60594",
 "0.1 2=entry:T:sell:4992:stp60450",
 "1:2:-5490@60450:stp 1:Margin:+1@60450:mkt 1:Margin:+28@60498:mkt 2:Margin:+28@60669:mkt",
 "498,-4963,-4935,-4935,-4935,-4935,-4935,-4935,-4935,-4935"},
// Recorded on TradingView: a stop for a fiftieth of a short and a margin
// call at one open. No call waits over the gap, so the stop fills first
// and the call is for what is still missing after it.
{"capital=100000;long=1;short=1;slippage=0;fee=percent 0;step=1;tick=0.01;point=1",
 "1", "no", "-", "-",
 "10000,10000,10000,10000 10000,10000,10000,10000 "
 "10010,10010,10010,10010 10300,10300,10300,10300 "
 "10300,10300,10300,10300 10400,10400,10400,10400 "
 "10400,10400,10400,10400 10400,10400,10400,10400 "
 "10400,10400,10400,10400 10400,10400,10400,10400 "
 "10400",
 "0.1 1=entry:S:sell:1000:mkt 2=exit:X:S:20:buy:stp10051 | "
 "4.1 3=close_all",
 "1:1:-1000@10000:mkt 2:Margin:+4@10010:mkt 3:2:+20@10300:stp "
 "3:Margin:+136@10300:mkt 5:3:+840@10400:mkt",
 "0,-1000,-996,-840,-840,0,0,0,0,0"},
// Recorded on TradingView: the open leaves a long short of money, and an
// order that turns it fills there. It closes the long whole; nothing is
// called.
{"capital=20204;long=0.5;short=0.5;slippage=0;fee=percent 0;step=1;tick=1;point=4",
 "1", "no", "-", "-",
 "100,100,100,100 100,100,100,100 "
 "100,100,100,100 87,87,87,87 "
 "87,87,87,87 87,87,87,87 "
 "87,87,87,87 87,87,87,87 "
 "87,87,87,87 87,87,87,87 "
 "87",
 "0.1 1=entry:L:buy:90:mkt 2=exit:X:L:all:sell:lim200+stp25 | "
 "2.1 3=entry:S:sell:50:mkt 4=exit:Y:S:all:buy:lim25+stp200",
 "1:1:+90@100:mkt 3:3:-140@87:mkt",
 "0,90,90,-50,-50,-50,-50,-50,-50,-50"},
// Recorded on TradingView: the same for a short, with all the equity in
// each order. The short closes whole; one unit of the new long is called.
{"capital=20204;long=1;short=1;slippage=0;fee=percent 0;step=1;tick=1;point=4",
 "1", "no", "-", "-",
 "100,100,100,100 100,100,100,100 "
 "100,100,100,100 101,101,101,101 "
 "101,101,101,101 101,101,101,101 "
 "101,101,101,101 101,101,101,101 "
 "101,101,101,101 101,101,101,101 "
 "101",
 "0.1 1=entry:S:sell:50:mkt 2=exit:X:S:all:buy:lim50+stp200 | "
 "2.1 3=entry:L:buy:50:mkt 4=exit:Y:L:all:sell:lim200+stp50",
 "1:1:-50@100:mkt 3:3:+100@101:mkt 3:Margin:-1@101:mkt",
 "0,-50,-50,49,49,49,49,49,49,49"},
