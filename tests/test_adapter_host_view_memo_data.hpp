// K-IDX follow-up: re-pins v19 broker-state hashes after the coordinate fold.
// Current expectations: historical v19 harvest plus later corrections below.
// F09 live correction harvested with PF_HOST_VIEW_MEMO_DUMP=1 against
// 227c2236 and the corrected 8da00ac9 runtime tree; historical pins unchanged.
// expectation corrected: every run's broker-state hash moved once, because v19
// folds the continuation over live state word-wise (native-consumer/v9) and
// the broker-state hash folds a running closed-row digest
// (pineforge-broker-state/v19); trades, trade digests, net profits and errors
// did not move:
//   batch/A: hash=10993652456342934788 -> hash=9607052712954665547
//   batch/B: hash=9540537160828157475 -> hash=10777439908775197412
//   stream/A: hash=6159194991465133697 -> hash=13425120520971970084
//   stream/B: hash=17697507986854574129 -> hash=8709754572180659129
//   interleaved/A: hash=6159194991465133697 -> hash=13425120520971970084
//   interleaved/B: hash=17697507986854574129 -> hash=8709754572180659129
//   round_robin/A1: hash=6159194991465133697 -> hash=13425120520971970084
//   round_robin/B: hash=17697507986854574129 -> hash=8709754572180659129
//   round_robin/A2: hash=6159194991465133697 -> hash=13425120520971970084
//   rebuilt/0: hash=10993652456342934788 -> hash=9607052712954665547
//   rebuilt/1: hash=9540537160828157475 -> hash=10777439908775197412
//   rebuilt/2: hash=10993652456342934788 -> hash=9607052712954665547
//   rebuilt/3: hash=9540537160828157475 -> hash=10777439908775197412
// expectation corrected (v19-B): the batch runs' broker-state hash moved once
// more, because v19-B folds the instants of the last two driver points, the
// FX-roll check's previous point, for a run with a staged FX curve and a
// margin model (the driver log that held them is no longer kept); trades,
// trade digests, net profits and errors did not move, and the stream runs,
// with no staged curve, did not move at all:
//   batch/A: hash=9607052712954665547 -> hash=11441494716296226561
//   batch/B: hash=10777439908775197412 -> hash=2328126988218613423
//   rebuilt/0: hash=9607052712954665547 -> hash=11441494716296226561
//   rebuilt/1: hash=10777439908775197412 -> hash=2328126988218613423
//   rebuilt/2: hash=9607052712954665547 -> hash=11441494716296226561
//   rebuilt/3: hash=10777439908775197412 -> hash=2328126988218613423
// expectation corrected (v19-E): every run's broker-state hash moved once more, because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); harvested with PF_HOST_VIEW_MEMO_DUMP=1 against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272: the stream runs equal V19-E's tip, the batch runs also fold V19-B's FX-roll driver instants;
// trades, trade digests, net profits and errors did not move:
//   batch/A: hash=11441494716296226561 -> hash=10773891632206972342
//   batch/B: hash=2328126988218613423 -> hash=17469022339767313045
//   stream/A: hash=13425120520971970084 -> hash=9662791836503609096
//   stream/B: hash=8709754572180659129 -> hash=466321451949962607
//   interleaved/A: hash=13425120520971970084 -> hash=9662791836503609096
//   interleaved/B: hash=8709754572180659129 -> hash=466321451949962607
//   round_robin/A1: hash=13425120520971970084 -> hash=9662791836503609096
//   round_robin/B: hash=8709754572180659129 -> hash=466321451949962607
//   round_robin/A2: hash=13425120520971970084 -> hash=9662791836503609096
//   rebuilt/0: hash=11441494716296226561 -> hash=10773891632206972342
//   rebuilt/1: hash=2328126988218613423 -> hash=17469022339767313045
//   rebuilt/2: hash=11441494716296226561 -> hash=10773891632206972342
//   rebuilt/3: hash=2328126988218613423 -> hash=17469022339767313045
// expectation corrected (whole-lot close): host A's runs and host B's streamed
// runs close a pyramided book with strategy.close by exactly its own sum,
// whose last lot K-ULP3 closes whole (two such closes in batch/A and in
// stream/A, one in stream/B, none in batch/B). The closing row now books
// the lot's whole size, one ulp above the rest fl(U - C) it booked before,
// whose one-ulp dust lot the host then swept unbooked; the trade
// digest, the net profit's last digits and the broker-state hash move with
// that row. Trade counts and errors did not move, and batch/B and the
// rebuilt runs of host B did not move at all:
//   batch/A: fnv=5e2bd1d9860df94c net=71.786509342348751 hash=10773891632206972342
//     -> fnv=e337022ac3d8b681 net=71.786509342348978 hash=11831117278087605757
//   stream/A: fnv=dc1bbc35b4b25a7f net=17.321792890020532 hash=9662791836503609096
//     -> fnv=a0e7b82126f9e8de net=17.321792890020646 hash=1782579242963268431
//   stream/B: fnv=5247894006b9a51c net=-306.89379320283734 hash=466321451949962607
//     -> fnv=3eaaaacd90998d64 net=-306.89379320283734 hash=3909006125715448229
//   interleaved/A: fnv=dc1bbc35b4b25a7f net=17.321792890020532 hash=9662791836503609096
//     -> fnv=a0e7b82126f9e8de net=17.321792890020646 hash=1782579242963268431
//   interleaved/B: fnv=5247894006b9a51c net=-306.89379320283734 hash=466321451949962607
//     -> fnv=3eaaaacd90998d64 net=-306.89379320283734 hash=3909006125715448229
//   round_robin/A1: fnv=dc1bbc35b4b25a7f net=17.321792890020532 hash=9662791836503609096
//     -> fnv=a0e7b82126f9e8de net=17.321792890020646 hash=1782579242963268431
//   round_robin/B: fnv=5247894006b9a51c net=-306.89379320283734 hash=466321451949962607
//     -> fnv=3eaaaacd90998d64 net=-306.89379320283734 hash=3909006125715448229
//   round_robin/A2: fnv=dc1bbc35b4b25a7f net=17.321792890020532 hash=9662791836503609096
//     -> fnv=a0e7b82126f9e8de net=17.321792890020646 hash=1782579242963268431
//   rebuilt/0: fnv=5e2bd1d9860df94c net=71.786509342348751 hash=10773891632206972342
//     -> fnv=e337022ac3d8b681 net=71.786509342348978 hash=11831117278087605757
//   rebuilt/2: fnv=5e2bd1d9860df94c net=71.786509342348751 hash=10773891632206972342
//     -> fnv=e337022ac3d8b681 net=71.786509342348978 hash=11831117278087605757
// expectation corrected (adapter hash cleanup): every run's broker-state hash changes within v19: dead PineExecutionAdapter::path_order_ leaves pineforge-source-adapter/v4, script cancellation retires every named exit leg and the kernel releases withdrawn legs, and unbindable origins leave their kernel cohort rosters; this TU's harvest switch reproduced every old pin on main 91d65ad6 and harvested the corrected tree;
// trades, trade digests, net profits and errors did not move:
//   batch/A: hash=11831117278087605757 -> hash=13831511007419341774
//   batch/B: hash=17469022339767313045 -> hash=16942810041893704776
//   stream/A: hash=1782579242963268431 -> hash=3001610611355826173
//   stream/B: hash=3909006125715448229 -> hash=8241673901617223988
//   interleaved/A: hash=1782579242963268431 -> hash=3001610611355826173
//   interleaved/B: hash=3909006125715448229 -> hash=8241673901617223988
//   round_robin/A1: hash=1782579242963268431 -> hash=3001610611355826173
//   round_robin/B: hash=3909006125715448229 -> hash=8241673901617223988
//   round_robin/A2: hash=1782579242963268431 -> hash=3001610611355826173
//   rebuilt/0: hash=11831117278087605757 -> hash=13831511007419341774
//   rebuilt/1: hash=17469022339767313045 -> hash=16942810041893704776
//   rebuilt/2: hash=11831117278087605757 -> hash=13831511007419341774
//   rebuilt/3: hash=17469022339767313045 -> hash=16942810041893704776
// expectation corrected (hash and script-coordinate integration): every run's broker-state hash moved once more, because the integrated tree folds the corrected Pine hash inputs and script-bar coordinate together (each correction was previously pinned independently); harvested once on the integrated tree with this TU's harvest switch;
// trades, trade digests, net profits and errors did not move:
//   batch/A: hash=13831511007419341774 -> hash=496593797863776142
//   batch/B: hash=16942810041893704776 -> hash=5316201723780989919
//   stream/A: hash=3001610611355826173 -> hash=4351362905685696693
//   stream/B: hash=8241673901617223988 -> hash=1033336853289890500
//   interleaved/A: hash=3001610611355826173 -> hash=4351362905685696693
//   interleaved/B: hash=8241673901617223988 -> hash=1033336853289890500
//   round_robin/A1: hash=3001610611355826173 -> hash=4351362905685696693
//   round_robin/B: hash=8241673901617223988 -> hash=1033336853289890500
//   round_robin/A2: hash=3001610611355826173 -> hash=4351362905685696693
//   rebuilt/0: hash=13831511007419341774 -> hash=496593797863776142
//   rebuilt/1: hash=16942810041893704776 -> hash=5316201723780989919
//   rebuilt/2: hash=13831511007419341774 -> hash=496593797863776142
//   rebuilt/3: hash=16942810041893704776 -> hash=5316201723780989919
// expectation corrected (integrated source rules v19 hash correction): every run's broker-state hash changes within unreleased v19: the Pine excursion model leaves the source fold, FIFO exits reserve their own entry quantity, transient coof_fill_forced_ and the post-fill margin waypoint enter the fold, and cash-fee percent-of-equity sizing folds the snapshot's strategy.equity; every intervening commit kept the pins from the pending-entry timestamp correction (1518fa8f); this TU's switch harvested the integrated tree and every commit boundary;
// trades, trade digests, net profits and errors did not move:
//   batch/A: hash=496593797863776142 -> hash=14113207875665531755 [H-THIN]
//   batch/B: hash=5316201723780989919 -> hash=3001060687180726304 [H-THIN]
//   stream/A: hash=4351362905685696693 -> hash=1927432040325474646 [H-THIN]
//   stream/B: hash=1033336853289890500 -> hash=13106388348010577033 [H-THIN]
//   interleaved/A: hash=4351362905685696693 -> hash=1927432040325474646 [H-THIN]
//   interleaved/B: hash=1033336853289890500 -> hash=13106388348010577033 [H-THIN]
//   round_robin/A1: hash=4351362905685696693 -> hash=1927432040325474646 [H-THIN]
//   round_robin/B: hash=1033336853289890500 -> hash=13106388348010577033 [H-THIN]
//   round_robin/A2: hash=4351362905685696693 -> hash=1927432040325474646 [H-THIN]
//   rebuilt/0: hash=496593797863776142 -> hash=14113207875665531755 [H-THIN]
//   rebuilt/1: hash=5316201723780989919 -> hash=3001060687180726304 [H-THIN]
//   rebuilt/2: hash=496593797863776142 -> hash=14113207875665531755 [H-THIN]
//   rebuilt/3: hash=5316201723780989919 -> hash=3001060687180726304 [H-THIN]
// expectation corrected (F09, 7 live values), because the REALTIME range-end hook
// no longer re-marks the stored point or re-folds hashed extremes; trades,
// trade digests, net profits, errors and historical hashes do not move:
//   stream/A: hash=1927432040325474646 -> hash=8731081580846022313
//   stream/B: hash=13106388348010577033 -> hash=7355849797745033112
//   interleaved/A: hash=1927432040325474646 -> hash=8731081580846022313
//   interleaved/B: hash=13106388348010577033 -> hash=7355849797745033112
//   round_robin/A1: hash=1927432040325474646 -> hash=8731081580846022313
//   round_robin/B: hash=13106388348010577033 -> hash=7355849797745033112
//   round_robin/A2: hash=1927432040325474646 -> hash=8731081580846022313
// expectation corrected (global exit children): the broker-state hash of every run of host class B
// moved once, because the source adapter's state now folds TradingView's entry-id table once it holds two entry ids or its peak passes 13 keys (TradingView's global exit children, pineforge-source-adapter/v4);
// trades, trade digests, net profits and errors did not move; harvested with
// PF_HOST_VIEW_MEMO_DUMP=1 against main 700c5d24 (every old pin reproduced) and this tree:
//   batch/B: hash=3001060687180726304 -> hash=15614000236465510904
//   stream/B: hash=7355849797745033112 -> hash=18079279218813467184
//   interleaved/B: hash=7355849797745033112 -> hash=18079279218813467184
//   round_robin/B: hash=7355849797745033112 -> hash=18079279218813467184
//   rebuilt/1: hash=3001060687180726304 -> hash=15614000236465510904
//   rebuilt/3: hash=3001060687180726304 -> hash=15614000236465510904
// Re-harvested once more with PF_HOST_VIEW_MEMO_DUMP=1 after the global exit children change was rebased
// onto main 5089d44d (its confirmed-bar stream change re-pinned this table): these runs move from the merged
// pins in their broker-state hash only; trades, trade digests, net profits and errors did not move:
//   stream/B: hash=17910290071998838724 -> hash=4502510350709822124
//   interleaved/B: hash=17910290071998838724 -> hash=4502510350709822124
//   round_robin/B: hash=17910290071998838724 -> hash=4502510350709822124
// expectation corrected (G + L source money fold, 13 of 13 runs), because the source layer's fold (pineforge-source-adapter/v4) now folds the adapter's G + L source money (gains and losses, two realized-money accumulators) wherever their sum differs from the engine's running net profit; every closed trade is unchanged in every Trade field, as are the counts and net profits; harvested with this TU's own switch on the tree that adds the G + L money:
//   batch/A: hash=14113207875665531755 -> hash=12629210294549389608
//   batch/B: hash=15614000236465510904 -> hash=11624460762363654931
//   stream/A: hash=10392177668692518367 -> hash=16383339362501048882
//   stream/B: hash=4502510350709822124 -> hash=12101474821779718764
//   interleaved/A: hash=10392177668692518367 -> hash=16383339362501048882
//   interleaved/B: hash=4502510350709822124 -> hash=12101474821779718764
//   round_robin/A1: hash=10392177668692518367 -> hash=16383339362501048882
//   round_robin/B: hash=4502510350709822124 -> hash=12101474821779718764
//   round_robin/A2: hash=10392177668692518367 -> hash=16383339362501048882
//   rebuilt/0: hash=14113207875665531755 -> hash=12629210294549389608
//   rebuilt/1: hash=15614000236465510904 -> hash=11624460762363654931
//   rebuilt/2: hash=14113207875665531755 -> hash=12629210294549389608
//   rebuilt/3: hash=15614000236465510904 -> hash=11624460762363654931
// Integration head (6cac82ce51), harvested with engine 3dc24bad43 (the integration head
// with the PF_HOST_VIEW_MEMO_DUMP dump forced on): 13 of 13 runs moved in the hash= field only; trades, fnv and net
// (and error) are identical on every run. Cause: the exit and trade scratch folds of 3c6f46d159 and the provider's
// context.versions of 4b5ef3dd28; design, not a bug. The dump owns these values, never edit one by hand.
// expectation corrected (scope-allocation hash correction, kPinned hash= fields, 13 of 13 runs), because the removal of the scope-allocation counter fold from the broker-state hash (1b89731330; measured: green on its parent b4a3f76738, red on it) moves the hash; trades, counts and every non-hash value did not move; harvested from this test's own mismatch output on 2cf32840b8, with private fixtures overlaid, using this test's harvest output:
//   batch/A: hash=10711477516890444176 -> hash=2519106336441837047
//   batch/B: hash=4162910698961082552 -> hash=9959768908743741568
//   stream/A: hash=10119151085004608240 -> hash=11739218832916586075
//   stream/B: hash=5559672457081137574 -> hash=8115458682293477793
//   interleaved/A: hash=10119151085004608240 -> hash=11739218832916586075
//   interleaved/B: hash=5559672457081137574 -> hash=8115458682293477793
//   round_robin/A1: hash=10119151085004608240 -> hash=11739218832916586075
//   round_robin/B: hash=5559672457081137574 -> hash=8115458682293477793
//   round_robin/A2: hash=10119151085004608240 -> hash=11739218832916586075
//   rebuilt/0: hash=10711477516890444176 -> hash=2519106336441837047
//   rebuilt/1: hash=4162910698961082552 -> hash=9959768908743741568
//   rebuilt/2: hash=10711477516890444176 -> hash=2519106336441837047
//   rebuilt/3: hash=4162910698961082552 -> hash=9959768908743741568
// expectation corrected (the merged changes of this pull request, kPinned hash= fields, 13 of 13 runs):
// every run moved in its broker-state hash only; trades, trade digests, net profits and errors did not
// move. Old and new values are this test's own pinned and observed printout on the merged head:
//   batch/A: hash=2519106336441837047 -> hash=13591936383020998806
//   batch/B: hash=9959768908743741568 -> hash=297462747005351237
//   stream/A: hash=11739218832916586075 -> hash=14256949205794729764
//   stream/B: hash=8115458682293477793 -> hash=16774285206636018086
//   interleaved/A: hash=11739218832916586075 -> hash=14256949205794729764
//   interleaved/B: hash=8115458682293477793 -> hash=16774285206636018086
//   round_robin/A1: hash=11739218832916586075 -> hash=14256949205794729764
//   round_robin/B: hash=8115458682293477793 -> hash=16774285206636018086
//   round_robin/A2: hash=11739218832916586075 -> hash=14256949205794729764
//   rebuilt/0: hash=2519106336441837047 -> hash=13591936383020998806
//   rebuilt/1: hash=9959768908743741568 -> hash=297462747005351237
//   rebuilt/2: hash=2519106336441837047 -> hash=13591936383020998806
//   rebuilt/3: hash=9959768908743741568 -> hash=297462747005351237
// expectation corrected (#1223): every run's broker-state hash moved once more, because the consumer identity stepped to native-consumer/v10;
// trades, trade digests, net profits and errors did not move:
//   batch/A: hash=13591936383020998806 -> hash=11742946048149945297
//   batch/B: hash=297462747005351237 -> hash=8165938978050877115
//   stream/A: hash=14256949205794729764 -> hash=14569775984643263375
//   stream/B: hash=16774285206636018086 -> hash=18430434735685506151
//   interleaved/A: hash=14256949205794729764 -> hash=14569775984643263375
//   interleaved/B: hash=16774285206636018086 -> hash=18430434735685506151
//   round_robin/A1: hash=14256949205794729764 -> hash=14569775984643263375
//   round_robin/B: hash=16774285206636018086 -> hash=18430434735685506151
//   round_robin/A2: hash=14256949205794729764 -> hash=14569775984643263375
//   rebuilt/0: hash=13591936383020998806 -> hash=11742946048149945297
//   rebuilt/1: hash=297462747005351237 -> hash=8165938978050877115
//   rebuilt/2: hash=13591936383020998806 -> hash=11742946048149945297
//   rebuilt/3: hash=297462747005351237 -> hash=8165938978050877115
// expectation corrected (kPinned, 6 of 13 rows), because the adapter now
// includes the requested exit percentage when it hashes placement records.
// The trade counts, trade fingerprints, net profit and errors did not move.
// expectation corrected: old hashes -> new hashes, because PyramidEntry samples are hashed.
// expectation corrected: old trade digests, net profits and state hashes ->
// new ones, because a share of the equity is money rounded to ten digits and
// its size is cut to whole units of 0.00000001 (rule 18 of docs/order-machine.md);
// every trade keeps its times and prices. The hash folds the order machine's
// state and no longer the empty adapter tables.
// expectation corrected: broker v20 -> v21, including consumer v13
// (docs/pages/native-engine.md:1999, docs/pages/abi-stability.md:810-811,
// CHANGELOG.md:45). Only the hash field moved in the 13 train-f rows.
// expectation corrected (13 of 13 rows): an order size without a declared quantity step is cut down
// to its first six digits (rule 18). Trade counts stay 23 and 35; the trade digests, the nets (by 3 to
// 33 millionths) and the broker-state hash moved. Values as this test printed them on the join with
// that change:
//   batch/A, rebuilt/0, rebuilt/2: fnv=138aaa3a9846d335 -> 8d9e41aa321c4bde, net 71.786509275066919 -> 71.788906011996687
//   batch/B, rebuilt/1, rebuilt/3: fnv=3a2eacf2c1b72b12 -> dd9ce2bfe043036b, net -268.32270530725282 -> -268.3207071019981
//   stream/A, interleaved/A, round_robin/A1, round_robin/A2: fnv=e9908b9ec62cea4d -> 6db2566589652ed7, net 17.321792844797073 -> 17.322060509996845
//   stream/B, interleaved/B, round_robin/B: fnv=391aece56b3275a7 -> 05e6ef0c19034ce8, net -306.89379294719811 -> -306.8928604669984
constexpr Pinned kPinned[] = {
    {"batch/A",
     "trades=23 fnv=8d9e41aa321c4bde net=71.788906011996687 "
     "hash=4211877355339031999 error=''"},
    {"batch/B",
     "trades=35 fnv=dd9ce2bfe043036b net=-268.3207071019981 "
     "hash=5603411774021474572 error=''"},
    {"stream/A",
     "trades=23 fnv=6db2566589652ed7 net=17.322060509996845 hash=1033346194132460755 error=''"},
    {"stream/B",
     "trades=35 fnv=05e6ef0c19034ce8 net=-306.8928604669984 hash=8505520554227184708 error=''"},
    {"interleaved/A",
     "trades=23 fnv=6db2566589652ed7 net=17.322060509996845 hash=1033346194132460755 error=''"},
    {"interleaved/B",
     "trades=35 fnv=05e6ef0c19034ce8 net=-306.8928604669984 hash=8505520554227184708 error=''"},
    {"round_robin/A1",
     "trades=23 fnv=6db2566589652ed7 net=17.322060509996845 hash=1033346194132460755 error=''"},
    {"round_robin/B",
     "trades=35 fnv=05e6ef0c19034ce8 net=-306.8928604669984 hash=8505520554227184708 error=''"},
    {"round_robin/A2",
     "trades=23 fnv=6db2566589652ed7 net=17.322060509996845 hash=1033346194132460755 error=''"},
    {"rebuilt/0",
     "trades=23 fnv=8d9e41aa321c4bde net=71.788906011996687 "
     "hash=4211877355339031999 error=''"},
    {"rebuilt/1",
     "trades=35 fnv=dd9ce2bfe043036b net=-268.3207071019981 "
     "hash=5603411774021474572 error=''"},
    {"rebuilt/2",
     "trades=23 fnv=8d9e41aa321c4bde net=71.788906011996687 "
     "hash=4211877355339031999 error=''"},
    {"rebuilt/3",
     "trades=35 fnv=dd9ce2bfe043036b net=-268.3207071019981 "
     "hash=5603411774021474572 error=''"},
};
