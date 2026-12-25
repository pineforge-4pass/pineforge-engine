/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Report sink C ABI declarations for path and borrowed stream sinks,
 * receipt queries and report-only summaries.
 * No definitions or runtime feature probe are supplied by this contract.
 * Include this additive header explicitly, as for execution_observer.h.
 */

#ifndef PINEFORGE_REPORT_SINK_H
#define PINEFORGE_REPORT_SINK_H

#include <pineforge/pineforge.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Path sink descriptor.
 *  struct_size is sizeof(pf_report_sink_v1), version is 1. The setter copies
 *  the strings. The engine creates or truncates path, writes the version-1
 *  header at run begin, and writes checked, buffered records. The trailer
 *  returns once the whole file has reached the disk. A file without a name,
 *  opened by its creator, removed, and given as "/dev/fd/N", is written
 *  through the page cache and waits for no disk: it is gone with the process.
 *  NULL run_id means ""; NULL scratch_dir means the directory of path.
 *  Report scratch files are engine-private and live until
 *  #strategy_release_run_results_v1, the next run, or handle destruction.
 *  Releasing the run's results leaves the published output file in place. */
typedef struct pf_report_sink_v1 {
    uint32_t    struct_size;
    uint32_t    version;
    const char* path;
    const char* run_id;
    const char* scratch_dir;
} pf_report_sink_v1;

/** Borrowed sequential stream sink descriptor.
 *  struct_size is sizeof(pf_report_sink_fd_v1), version is 1. fd is the
 *  caller-selected write end of a FIFO or AF_UNIX SOCK_STREAM socket; there
 *  is no library default fd number. NULL run_id means ""; it is copied.
 *  No path or scratch directory is supplied or derived for this sink.
 *
 *  The caller keeps fd open through the run and report capture. The library
 *  neither duplicates nor closes it, including on replacement, removal,
 *  failure, abort or handle destruction. The caller closes it to deliver EOF
 *  to the trusted finalizer. A new run on the same fd appends a new stream;
 *  use a fresh stream per run when the reader expects one header/trailer.
 *  Each begin checks that fd is open and matches its installed device/inode
 *  identity; a closed or replaced descriptor fails with report_sink_failed.
 *  A host that dup2s a fresh FIFO onto the same descriptor number for the
 *  next run must install the sink again.
 *
 *  Bytes, canonical JSON, hashes, LF framing and the 1 MiB line limit are
 *  identical to the path sink. Writes are strictly sequential: no open,
 *  creation, seek, pwrite, truncation, unlink or rename on this route.
 *  Partial writes and EINTR are retried; EAGAIN blocks in poll() with bounded
 *  buffering. Only a successful run writes a trailer, as its last line.
 *  Failure or abort leaves no valid trailer; the receipt stays incomplete.
 *
 *  Socket writes use send(..., MSG_NOSIGNAL). For a FIFO the host MUST ignore
 *  SIGPIPE (Python does by default; C hosts use signal(SIGPIPE, SIG_IGN))
 *  so a closed reader becomes the typed report_sink_failed error. The
 *  library never changes process-wide SIGPIPE disposition. A successful new inherited-arena attach sets SIGXFSZ to SIG_IGN process-wide; detach does not restore it. Hosts relying on their SIGXFSZ handler or default termination must account for this before attaching an arena. */
typedef struct pf_report_sink_fd_v1 {
    uint32_t    struct_size;
    uint32_t    version;
    int         fd;
    const char* run_id;
} pf_report_sink_fd_v1;

/** Descriptor of a result file: the same rows in binary blocks, described in
 *  docs/pages/result-file.md, instead of lines of JSON.
 *  sink.struct_size is sizeof(pf_report_sink_blocks_v1), sink.version is 2;
 *  the other members of sink mean what they mean above. Install it with
 *  strategy_set_report_sink_v1(state, &blocks.sink). A library that only
 *  knows the lines answers -1.
 *  origin is a JSON object as text, at most 64 KiB, that says where the
 *  strategy and its bars come from. It is copied into the head of the file and
 *  not examined; NULL means {}. more is 1 when the caller itself adds a part
 *  behind the rows, else 0: a file whose last end block says 1 is cut off.
 *  reserved is 0.
 *
 *  Every double is kept bit for bit; one that is not finite is missing, as it
 *  is null in the lines. Whole numbers have their full 64 bits here. A run
 *  with more than 16,377 plotted values fails when it begins. Receipt,
 *  summary and diagnostics are those of the lines; sha256_hex is the check
 *  sum in the end block, and reserved[0] of the receipt says which tables the
 *  file has. A run that fails or is stopped leaves a file without an end
 *  block. */
typedef struct pf_report_sink_blocks_v1 {
    pf_report_sink_v1 sink;
    const char* origin;
    uint32_t    more;
    uint32_t    reserved;
} pf_report_sink_blocks_v1;

/** The same for a borrowed stream: sink.struct_size is
 *  sizeof(pf_report_sink_fd_blocks_v1), sink.version is 2. Install it with
 *  strategy_set_report_sink_fd_v1(state, &blocks.sink). Ownership, waiting and
 *  errors of the stream are those of pf_report_sink_fd_v1. */
typedef struct pf_report_sink_fd_blocks_v1 {
    pf_report_sink_fd_v1 sink;
    const char* origin;
    uint32_t    more;
    uint32_t    reserved;
} pf_report_sink_fd_blocks_v1;

/** What reserved[0] of a receipt adds up for a result file (version 2): the
 *  tables that the file has beside equity and trades, those without a row
 *  among them. A caller that adds a part of its own needs them for its end
 *  block. For the lines of version 1 it stays 0. */
#define PF_REPORT_SINK_HAS_OUTPUTS 1 /**< series, events and constant */
#define PF_REPORT_SINK_HAS_TRACE   2 /**< trace */
#define PF_REPORT_SINK_HAS_HASHES  4 /**< hashes */

/** Trailer receipt.
 *  The seven counts correspond to E, T, O, V, K, X, H in that order.
 *  sha256_hex is the trailer's lowercase SHA-256, NUL-terminated, and is ""
 *  until the trailer exists. complete becomes 1 once the trailer is written.
 *  trades_retained is 1 when closedtrades.* history stays script-readable.
 *  The explicit seven-byte reserved field gives a 144-byte layout with no
 *  implicit padding; its first byte is described above, the others are 0.
 *  PF_ABI_VERSION is 5; no existing report/trade grows.
 *  The caller initializes struct_size and version before querying a receipt;
 *  the query returns 0 with a receipt or -1 for invalid arguments, as below. */
typedef struct pf_report_sink_receipt_v1 {
    uint32_t struct_size, version;
    int64_t  count_e, count_t, count_o, count_v, count_k, count_x, count_h;
    char     sha256_hex[65];
    uint8_t  reserved[7];
    uint32_t complete;
    uint32_t trades_retained;
} pf_report_sink_receipt_v1;

PF_STATIC_ASSERT(sizeof(pf_report_sink_receipt_v1) == 144);
PF_STATIC_ASSERT(offsetof(pf_report_sink_receipt_v1, count_e) == 8);
PF_STATIC_ASSERT(offsetof(pf_report_sink_receipt_v1, sha256_hex) == 64);
PF_STATIC_ASSERT(offsetof(pf_report_sink_receipt_v1, reserved) == 129);
PF_STATIC_ASSERT(offsetof(pf_report_sink_receipt_v1, complete) == 136);
PF_STATIC_ASSERT(offsetof(pf_report_sink_receipt_v1, trades_retained) == 140);

/** Report-only T-row summary, independent of the 144-byte
 *  trailer receipt above. Size 72, alignment 8, with no implicit padding:
 *  struct_size 0, version 4, count_t 8, wins 16, losses 24, best_trade 32,
 *  worst_trade 40, max_drawdown 48, nonfinite_t_field 56, complete 60, open_count 64.
 *
 *  Rows enter in global T order, using the original report doubles. Wins
 *  and losses count strictly positive/negative P&L; either zero counts as
 *  neither. A Pine script's open rows count in none of the four. Best/worst
 *  start with the first P&L that counts and retain the previous operand on
 *  ties (including signed zero). In a complete summary both are NaN if no
 *  row counts. A break-even close counts as 0.
 *  Drawdown is the nonpositive minimum of cumulative trade P&L minus its
 *  running peak, both starting at +0.0; it is not equity-curve drawdown.
 *
 *  nonfinite_t_field remains at offset 56 for layout compatibility and
 *  is always zero. A non-finite T double is written as null (absent).
 *  complete mirrors the trailer receipt. Values are published only with
 *  a successful trailer; until then they are zero and complete is 0. */
typedef struct pf_report_sink_summary_v1 {
#if defined(__cplusplus)
    alignas(8)
#elif defined(_MSC_VER)
    __declspec(align(8))
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
    _Alignas(8)
#elif defined(__GNUC__)
    __attribute__((aligned(8)))
#endif
    uint32_t struct_size;
    uint32_t version;
    int64_t  count_t;
    int64_t  wins;
    int64_t  losses;
    double   best_trade;
    double   worst_trade;
    double   max_drawdown;
    int32_t  nonfinite_t_field;
    uint32_t complete;
    int64_t  open_count; /**< T rows still open; count_t - open_count is the closed count. */
} pf_report_sink_summary_v1;

PF_STATIC_ASSERT(sizeof(pf_report_sink_summary_v1) == 72);
PF_STATIC_ASSERT(offsetof(pf_report_sink_summary_v1, struct_size) == 0);
PF_STATIC_ASSERT(offsetof(pf_report_sink_summary_v1, version) == 4);
PF_STATIC_ASSERT(offsetof(pf_report_sink_summary_v1, count_t) == 8);
PF_STATIC_ASSERT(offsetof(pf_report_sink_summary_v1, wins) == 16);
PF_STATIC_ASSERT(offsetof(pf_report_sink_summary_v1, losses) == 24);
PF_STATIC_ASSERT(offsetof(pf_report_sink_summary_v1, best_trade) == 32);
PF_STATIC_ASSERT(offsetof(pf_report_sink_summary_v1, worst_trade) == 40);
PF_STATIC_ASSERT(offsetof(pf_report_sink_summary_v1, max_drawdown) == 48);
PF_STATIC_ASSERT(offsetof(pf_report_sink_summary_v1, nonfinite_t_field) == 56);
PF_STATIC_ASSERT(offsetof(pf_report_sink_summary_v1, complete) == 60);
PF_STATIC_ASSERT(offsetof(pf_report_sink_summary_v1, open_count) == 64);
#if defined(__cplusplus)
PF_STATIC_ASSERT(alignof(pf_report_sink_summary_v1) == 8);
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
PF_STATIC_ASSERT(_Alignof(pf_report_sink_summary_v1) == 8);
#endif

/** Fixed-size annualization provenance from the emitted v1 records.
 *  Independent of both existing receipts; no wire or legacy layout changes.
 *  first/last are the first/last presented E rows, not input-feed endpoints.
 *  trade_at_start is 1 iff any emitted T row has entry_bar_index <= 0.
 *  Published only after a successful trailer. No sink, failure, abort or
 *  an unstarted generation yields all-zero values and complete 0.
 *  Read through strategy_report_sink_diagnostics_v1 (pineforge.h). */
typedef struct pf_report_sink_diagnostics_v1 {
    uint32_t struct_size;
    uint32_t version;
    int64_t count_e;
    pf_equity_point_t first;
    pf_equity_point_t last;
    uint32_t trade_at_start;
    uint32_t complete;
} pf_report_sink_diagnostics_v1;

PF_STATIC_ASSERT(sizeof(pf_report_sink_diagnostics_v1) == 72);
PF_STATIC_ASSERT(offsetof(pf_report_sink_diagnostics_v1, count_e) == 8);
PF_STATIC_ASSERT(offsetof(pf_report_sink_diagnostics_v1, first) == 16);
PF_STATIC_ASSERT(offsetof(pf_report_sink_diagnostics_v1, last) == 40);
PF_STATIC_ASSERT(offsetof(pf_report_sink_diagnostics_v1, trade_at_start) == 64);
PF_STATIC_ASSERT(offsetof(pf_report_sink_diagnostics_v1, complete) == 68);

/** Returns report sink ABI version 1. */
PF_API uint32_t pf_report_sink_version(void);

/** Install, replace or remove (NULL descriptor) the sink.
 *  Returns 0 accepted; -1 bad struct_size, version, path or handle, or invalid environment arena;
 *  -2 stream running/beginning; -3 run in progress or removal while an
 *  ordinary run's scratch curve is live. Strings are copied.
 *  A refused removal keeps the sink and its summary report unchanged;
 *  it never restores a full curve array from scratch.
 *  Sealed trade rows (ledger base > 0) also refuse removal with -3 and
 *  set_trade_history_streamable(false) with coded logic_error engine_invariant,
 *  preserving the sink, receipt and report without rehydrating rows until a
 *  new run begin clears size/base to 0 (ordinary scratch ownership still
 *  independently refuses removal).
 *  Completed fd generations allow NULL through either setter to detach the
 *  next-run sink while preserving their receipt, summary and borrowed fd.
 *  The sink composes with the execution observer and selected window. Write errors
 *  fail the run with the sink I/O code in docker/run_failure_codes.json.
 *  With a sink, pf_report_t contains summary
 *  scalars, total_trades and metrics; trades, equity_curve, broker_state_hash and
 *  trace are NULL with length 0. Thus total_trades need not equal trades_len, and
 *  equity/hash lengths need not equal script_bars_processed. Counts and SHA-256 come from the receipt.
 *  Without a sink the existing entry points and report behavior stay unchanged.
 *  A non-NULL descriptor attaches the environment arena if configured: PF_SCRATCH_ARENA_FD=5 and positive PF_SCRATCH_ARENA_BYTES, with validation passing.
 *  The first successful attach sets SIGXFSZ to SIG_IGN process-wide; the prior disposition is not restored. Same fd/size reattaches are no-ops.
 *  Hosts relying on their SIGXFSZ handler or default termination must account for this before attaching. */
PF_API int strategy_set_report_sink_v1(pf_strategy_t, const pf_report_sink_v1*);

/** Install, replace or remove (NULL) the single sink using a borrowed fd.
 *  Mutually exclusive with strategy_set_report_sink_v1: either setter
 *  replaces the other kind. NULL through either setter removes next-run
 *  configuration only when the generation guards permit it.
 *  Returns 0 accepted; -1 bad handle, struct_size, version, negative fd or invalid environment arena;
 *  -2 stream running/beginning; -3 run in progress or removal of a
 *  scratch-backed or sealed-base generation, as the path setter.
 *  A successfully completed fd generation permits NULL through either setter
 *  to detach next-run configuration while preserving its receipt, summary
 *  and borrowed fd. Path generations have no completed-generation detach:
 *  their scratch/base guards still apply. A refusal preserves the generation.
 *  Descriptor I/O/type and installed device/inode identity are checked at
 *  each run begin; a closed, replaced or non-stream descriptor fails the run
 *  with report_sink_failed. A host that dup2s a fresh FIFO onto the same
 *  descriptor number for the next run must install the sink again. Summary
 *  reports and strategy_report_sink_receipt_v1 follow the path sink rules.
 *  A non-NULL descriptor attaches the environment arena if configured: PF_SCRATCH_ARENA_FD=5 and positive PF_SCRATCH_ARENA_BYTES, with validation passing.
 *  The first successful attach sets SIGXFSZ to SIG_IGN process-wide; the prior disposition is not restored. Same fd/size reattaches are no-ops.
 *  Hosts relying on their SIGXFSZ handler or default termination must account for this before attaching. */
PF_API int strategy_set_report_sink_fd_v1(pf_strategy_t, const pf_report_sink_fd_v1*);

/** Query the sink receipt.
 *  The caller initializes the query structure before use, as for
 *  strategy_execution_observation_v1 in execution_observer.h.
 *  Set out->struct_size to sizeof(*out) and out->version to 1.
 *
 *  Returns 0 with the receipt filled; -1 with *out unchanged for a bad
 *  handle, struct_size or version. With no sink installed, returns 0 with
 *  all counts 0, sha256_hex "", complete 0.
 *
 *  Failed, refused, aborted or truncated runs have no valid trailer;
 *  a receipt without completion is not a valid sink. */
PF_API int strategy_report_sink_receipt_v1(pf_strategy_t, pf_report_sink_receipt_v1*);

/** Query the T-row summary for either the path or fd sink.
 *  Initialize out->struct_size to sizeof(*out), out->version to 1.
 *  Returns 0 filled; -1 with *out unchanged for NULL out, bad handle,
 *  struct_size or version, exactly as strategy_report_sink_receipt_v1.
 *  No sink, an unstarted run, failure or abort yields zero values and
 *  complete 0. After successful report capture, count_t equals the trailer's
 *  count_t and complete is 1. A null T double is not an error and does
 *  not set nonfinite_t_field.
 *  Queries never capture a report, read a sink, or advance the fold; repeated
 *  reads return the same value. Replacement/removal and new runs reset it. */
PF_API int strategy_report_sink_summary_v1(pf_strategy_t, pf_report_sink_summary_v1*);

/** Lines of a report file, and their rows as JSON text.
 *  The caller hands over the lines behind the header, in pieces of any size.
 *  An E line gives an object with time_ms, equity and open_profit. A T line
 *  gives one with the header's names from n to entry_incarnation and with
 *  entry_commission. Each object has a comma behind it.
 *  An O line gives one value to each of the lists that the caller asks for.
 *  If it asks for none, these lines stay with it.
 *  The file of strategy_set_report_replay_v1 has a line for each point and for
 *  each trade, in the same order. If the caller hands them over too, a row gets
 *  their values at its end: a point settlement_count, net_profit_sum,
 *  equity_basis, equity_term and open_fee_sum, a trade settlement_index and
 *  recut. Then no row is taken without its line there.
 *
 *  The text of a value goes over as it stands. It isn't read, so it isn't
 *  checked either: whether these are the lines that the engine wrote says the
 *  digest over them, which the caller compares with the receipt. The digest of
 *  the replay's lines is in the trailer of their file. Only the profits of the
 *  closed trades are read, and only with a replay: gains + losses or profit is
 *  the net profit of its S line, unless the program has given a closed trade
 *  another profit.
 *  Nothing is opened, nothing is kept between two calls, no strategy is needed.
 *
 *  struct_size is sizeof(pf_report_rows_v1), version is 1. Expected LP64 sizes
 *  are 32 for a list and 168, without implicit padding. */
typedef struct pf_report_list_v1 {
    uint32_t    value;        /**< its place among the header's fields: 1 is open_ms, 3 is v0 */
    uint32_t    whole;        /**< 1: whole numbers, shown without their ".0" */
    char*       text;         /**< where the values go, each with a comma behind it */
    uint64_t    text_room;    /**< bytes that fit there */
    uint64_t    text_size;    /**< result: bytes written */
} pf_report_list_v1;

typedef struct pf_report_rows_v1 {
    uint32_t    struct_size;
    uint32_t    version;
    const char* text;         /**< starts with a line */
    uint64_t    text_size;
    char*       equity;       /**< where the rows of E lines go */
    uint64_t    equity_room;  /**< bytes that fit there */
    char*       trades;       /**< where the rows of T lines go */
    uint64_t    trades_room;
    pf_report_list_v1* lists; /**< for the values of O lines, in the order of these values */
    uint64_t    list_count;
    const char* replay;       /**< NULL, or lines of the replay's file: the next one of a row first */
    uint64_t    replay_size;
    /* Results: */
    uint64_t    text_used;    /**< bytes of the lines taken */
    uint64_t    equity_size;  /**< bytes written */
    uint64_t    equity_rows;
    uint64_t    trades_size;
    uint64_t    trades_rows;
    uint64_t    list_rows;    /**< O lines taken; each list has so many values more */
    uint64_t    replay_used;  /**< bytes of the replay's lines taken, one line for each row */
    /* Sums over all calls, 0 before the first: each call adds the closed trades that it takes. */
    double      gains;
    double      losses;       /**< 0 or below */
    double      profit;       /**< both in one sum */
} pf_report_rows_v1;

/* What pf_report_rows_take_v1 returns. */
#define PF_REPORT_ROWS_TAKEN 0       /* every whole line is taken; what is left is the start of one */
#define PF_REPORT_ROWS_OTHER_LINE 1  /* the next line is of another kind, a trade without a quantity, an O line
                                        without a value that a list asks for, or a row for which the replay
                                        has a line of another one */
#define PF_REPORT_ROWS_NO_ROOM 2     /* the next row may not fit; one always fits into 1024 bytes, a value of a
                                        list into 64. Or its line of the replay isn't there to its end */
#define PF_REPORT_ROWS_INVALID (-1)  /* the arguments make no sense; nothing is taken */

PF_API int pf_report_rows_take_v1(pf_report_rows_v1*);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PINEFORGE_REPORT_SINK_H */
