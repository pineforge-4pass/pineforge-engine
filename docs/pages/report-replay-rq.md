# Settlement and equity replay records {#report_replay_rq}

This opt-in extension retains the original engine operands needed to replay
realized P&L and reported equity as binary64 operations. It supplements the
[report schema](report-schema.md) within the existing
[ABI guarantee](abi-stability.md).

`--report-replay` requests annotated
JSON; `--report-replay-sink PATH` explicitly negotiates a separate
`pf-report-replay/v1` companion. S carries `initial_capital`, `pointvalue` and
the raw `net_profit_sum`. Existing primary `pf-report-sink/v1` E/T records,
header, receipt, counts and bytes keep their current meanings. The current
module uses ABI 10. Enabling replay does not change the size of a C report,
trade or equity point.

## R records and JSON trade members

There is exactly one R for each final primary T, including report-only
terminal trades. Positions include the tag at position 0. From 2.0.0 on
R3–R15 are null in every row; a file of 1.16.0 or earlier fills them in a
divided row.

| Position | Member | Meaning |
| --- | --- | --- |
| R1 | `n` | Existing one-based final T number. |
| R2 | `settlement_index` | Zero-based physical-close addition index; null only for a terminal row. From 2.0.0 on each closed row has its own index. In an older file the slices of one source share it. |
| R3 | `parent_id` | Canonical decimal **string** of the full uint64 applied-event ordinal, scoped to this run. |
| R4 | `slice_index` | Zero-based replacement emission index, retained through later permutations. |
| R5 | `slice_count` | Total replacement rows for that parent, independent of the original close count. |
| R6 | `recut_fields` | Exactly `[]` for ANY; exactly `["qty","commission","pnl","pnl_pct","max_runup","max_drawdown"]` for FIFO. |
| R7 | `child_index` | Original child/transaction roster index. |
| R8 | `transaction_qty` | Whole child transaction quantity, before slicing. |
| R9 | `whole_qty` | Original kernel close quantity. |
| R10 | `whole_pnl` | Original net P&L booked once into the kernel accumulator. |
| R11 | `whole_commission` | Original combined entry and exit commission. |
| R12 | `whole_max_runup` | Original favorable excursion operand. |
| R13 | `whole_max_drawdown` | Original adverse excursion operand. |
| R14 | `whole_exit_fee` | Original exit-fee quote; null when fees are disabled or the branch is ANY. |
| R15 | `transaction_fee` | Rounded whole-child exit-fee quote; same applicability as R14. |

Under the option, each JSON trade has `settlement_index` and `recut`.
Each cut that the account books is a row of its own, under ANY as under FIFO.
It has its own `settlement_index`, `recut: null` and R3–R15 all null, and its
quantity, fees, P&L and excursions are the booked ones. A terminal row
additionally has R2 null.

### Divided rows in older files

Version 1.16.0 and earlier booked a closed lot whole and divided it among the
rows of an exit afterwards. A divided row has a `recut` object containing all
R3–R15 member names above, and the reader still accepts it. The rest of this
section describes these files.

**Money recut iff `recut_fields` is non-empty.** ANY still requires a complete
marker: it copies source quantities, money, percentages and excursions
bit for bit while changing row order. Empty fields do not mean an unamended
row. FIFO retains the six-field list even when recomputation happens to
preserve some numerical values.

Each parent's indices cover `0..slice_count-1` exactly once. All slices with
the same R2 agree on their original whole operands. The marker belongs to
the row and stays with it if the row moves.

Indices and counts use checked exact JSON integers, at most `2**53-1`.
The parent uses a string even above that bound, up to `"18446744073709551615"`.
Applicable monetary operands are finite binary64 values with round-trip
representations; null means inapplicable.

For FIFO replay, walk children in slice emission order and consume source
lots in settlement order. Take `q=min(left,wanted)`, then apply the existing
ten-significant-digit money function R to `left-q` and `wanted-q`.
With `share=q/whole_qty`, enabled fees use
`a=R(max(0,whole_commission-whole_exit_fee)*share)`,
`b=R(transaction_fee*q/transaction_qty)` and `fee=R(a+b)`.
Disabled fees use the producer's explicit `+0.0`.
Then `pnl=R((whole_pnl+whole_commission)*share)-fee`,
`cost=(entry_price*q)*pointvalue+a`, and
`pnl_pct=(cost>0 ? (pnl/cost)*100 : 0)`. Multiply each whole excursion by
share. Preserve each operation and rounding boundary; the supplied operands
avoid guessing historical fees or recovering pre-rounding values.

## Q records and equity-point members

Q has positions `["Q",point_index,time_ms,settlement_count,net_profit_sum,
equity_basis,equity_term,open_fee_sum]`. Q1 is the zero-based final E ordinal
and Q2 equals that E's time. There is one Q per E, including a selected anchor.
Join by point index; the anchor and first observation can share a timestamp.
Each script bar reports equity at its close. A converted script reports it
right after the bar's last fill at that fill's price, or at the close if there
was no fill.

The five JSON point members are:

| Member | Meaning |
| --- | --- |
| `settlement_count` / Q3 | Physical-close prefix included in this snapshot; null for the synthetic anchor. |
| `net_profit_sum` / Q4 | Historical raw accumulator for that prefix; null only for the anchor. |
| `equity_basis` / Q5 | Closed set: `kernel_open`, `range_end`, `terminal_quote`, `anchor`. |
| `equity_term` / Q6 | Actual finite operand added last, preserved even when displayed `open_profit` is zeroed. |
| `open_fee_sum` / Q7 | What the open lots have paid at their entries. A converted script has this sum, and so has a native run that sets both `NativeRunSpec::ten_digit_money` and `NativeRunSpec::report_entry_fee_when_paid`. In every other run it is zero. |

Let C be the effective capital, W what the closed trades of the prefix have won,
L what they have lost, N the net profit of Q4 and X the sum of Q7. In a converted
script and in a run with `ten_digit_money`, N is `W - L`. Any other run keeps N as one sum of all
results. Every point but the anchor is added up in this order:

- without an X: `(C + N) + equity_term`
- with an X: `(C + (W - (L + X))) + equity_term`

With an X the term is the gross open profit. Without one it is the open profit
as the report counts it: less the fees of the open lots if they count when they
are paid.

| Basis | The point |
| --- | --- |
| `kernel_open` | As the run recorded it. |
| `range_end` | With the open rows priced at the end. The point keeps its mark and fees. |
| `terminal_quote` | With the time of the quote. The point keeps its mark, rate and fees. |
| `anchor` | The equity is `C`; Q3 and Q4 are null, Q6 and Q7 are explicit `+0.0`. |

In a file from before Q7 was added, a Q record ends at Q6. Its X counts as zero, because its
terms are already less the open fees. At a `terminal_quote` its term also holds
N, so the equity there is `C + equity_term`.

The anchor uses the selected effective capital, rather than inventing a
historical engine observation. A zero-trade run still has genuine `+0.0` S3
and `+0.0` at every non-anchor Q4. An open terminal position can make displayed
equity differ from `C + N`; subtracting capital from that equity loses the
operand this extension is intended to retain.

## Exact replay and availability

Require the distinct non-null R2 values to be exactly `0..M-1`, and in an older
file agreement among the slices of one source. For a point, take the final
closed rows whose R2 is below Q3, in the order of the list. Start each sum at
`+0.0`. Add the P&L of each row to W if it is above zero, otherwise take it off
L. N is `W - L`, or the one sum of every P&L; one of the two has to hold for the
whole file. Compare the 64 bits of N over all closed rows to S3, of N at a point
to every non-null Q4, and of the equity to the point's E. There is no tolerance,
regrouping, compensation or subtraction from equity.

Compare parsed engine/companion values before any canonical re-encoding.
Signed zero is significant: S3 or non-null Q4 with `-0.0` is invalid, while
the P&L of a single row may be `-0.0`.

The header of the companion holds the fixed descriptors of S, Q and R, its
trailer the counts of all three. Hash header and data lines including LF,
excluding the trailer; verify counts, digest, trailer and EOF. Its
`base_sha256` must equal the verified primary's digest whenever a primary
sink is present. Standalone direct JSON/C capture may omit that binding.

**For sealed or streamed runs, the companion is mandatory for exact replay.**
Read R from that companion after the run. Missing companion, a missing R for
any T, unequal Q/E coverage, incomplete receipt or wrong primary binding
makes exact replay **UNAVAILABLE**. A validator reports that verdict and
does not fall back to a row fold, an after-run ledger read or a tolerance.

A run whose program has given a closed trade another profit has no exact
replay. The companion carries the net profit of the account, which such a
change leaves as it was. The rows don't add up to it, and the reader refuses
the pair with the reason `replay_mismatch`.

`pf_sink.ReplaySinkReader(path, primary_path=primary_path)` validates the
companion and its association with a verified primary. Exhaust the iterator
before trusting its `complete`, `trailer` or `sha256`; yielded records remain
provisional until then. An unbound reader checks format and receipt only.
`ReplaySinkFormatError.code` is
`r_record_invalid` or `q_record_invalid` for malformed unbound records.
Bound failures use `exact_replay_unavailable` with a structured
`code_args["reason"]`: missing companion/trailer, count/hash/binding failure,
trailing bytes, invalid R/Q/settlement/parent coverage, disagreeing source
operands, or a replay mismatch. S format errors use `s_record_invalid`,
`missing_s`, `duplicate_s` and `trailer_out_of_order`. The R6 descriptor type
is `str[]?`; the reader accepts only the two specified field lists.

`pineforge-run` and `run_json.py` go through both files once, side by side.
They check the digests, the counts, the run id, the binding and S against the
engine. `run_json.py` also adds up the closed rows and refuses the run if N
isn't S3. Neither of them works out N and the equity at each point: that is
left to the bound reader.

Native collection keeps the points in a fixed 64 KiB window over
checked disk/arena storage; a closed row needs none. Recording and emission take
O(T+Q) work for T final rows and Q points. Sealing writes R with T; released
E points consume their Q. Selected capture retains only selected provenance
and its anchor. Bound Python validation uses temporary SQLite tables, on the
disk unless `PINEFORGE_WORK_FILES=memory` is set, and
bounded caches, with O((T+Q) log(T+Q)) index work. It stores original engine
lines and bit blobs, comparing parsed doubles before any monetary re-encoding.
Without the option a run keeps nothing of this and counts nothing for it.

Host-owned custom curves without recorded operand provenance and summary
recording modes are refused. A presenter changing the equity expression must
retain its actual operands; an unmatched expression receives
`report_shape_unsupported`, never reconstructed operands.
For an fd primary, the producer checks the companion receipt and binding to
the native primary receipt. The receiver must materialize and verify both
streams with the bound reader before asserting exact replay.

The two-build byte check and fixture setup are described in
[CI and interface notes](../replay-ci-README.md).
