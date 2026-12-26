/*
 * test_native_c_api.c — the pure-C consumer of <pineforge/native_c_api.h>.
 *
 * Compiled by the C compiler, so any C++ syntax that leaks into the new
 * header is a hard build failure, exactly like test_c_abi.c. It owns both
 * halves of the L13 evidence that can be written in C:
 *
 *   - the twin scenarios, whose records
 *     test_native_c_api_twin.cpp compares against the C++ host, and
 *   - pf_native_c_api_checks(), the behaviour suite: the documented refusals
 *     for a mis-sized struct and an unknown or unsupported tag, the
 *     replace / cancel / cancel_all / execute_current round-trips, the
 *     callback-failure latch and stable event polling.
 *
 * No assert(): the Release gate defines NDEBUG and would no-op every row.
 */

#include "native_c_api_twin.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, (msg));    \
            ++failures;                                                        \
        }                                                                      \
    } while (0)

#define CHECK_EQ_INT(actual, expected, msg)                                    \
    do {                                                                       \
        const long long _a = (long long)(actual);                              \
        const long long _e = (long long)(expected);                            \
        if (_a != _e) {                                                        \
            fprintf(stderr, "FAIL %s:%d  %s (got %lld, want %lld)\n",          \
                    __FILE__, __LINE__, (msg), _a, _e);                        \
            ++failures;                                                        \
        }                                                                      \
    } while (0)

/* ── The shared feed ────────────────────────────────────────────── */

#define TWIN_BARS 40

static pf_bar_t twin_bars[TWIN_BARS];
static int twin_bars_ready = 0;

const pf_bar_t* pf_twin_bars(int* n) {
    if (!twin_bars_ready) {
        int i;
        for (i = 0; i < TWIN_BARS; ++i) {
            const double open = 100.0 + (double)i;
            twin_bars[i].open = open;
            twin_bars[i].high = open + 2.0;
            twin_bars[i].low = open - 1.0;
            twin_bars[i].close = open + 1.0;
            twin_bars[i].volume = 5.0;
            twin_bars[i].timestamp = (int64_t)i * 300000;
        }
        twin_bars_ready = 1;
    }
    if (n) *n = TWIN_BARS;
    return twin_bars;
}

/* ── The run specification, identical in both twin arms ─────────── */

static pf_native_run_spec_v1 twin_spec(void) {
    pf_native_run_spec_v1 spec;
    memset(&spec, 0, sizeof(spec));
    spec.struct_size = (uint32_t)sizeof(spec);
    spec.session_key = "native-c-api-twin";
    spec.run_number = 1;
    spec.input_tf = "5";
    spec.script_tf = "5";
    spec.ticker = "MOCK";
    spec.tickerid = "TEST:MOCK";
    spec.type = "crypto";
    spec.currency = "USDT";
    spec.basecurrency = "ETH";
    spec.description = "";
    spec.volumetype = "";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.chart_timezone = "";
    spec.initial_capital = 10000.0;
    spec.point_value = 1.0;
    spec.account_fx = 1.0;
    spec.price_tick = 0.01;
    spec.slippage_ticks = 0;
    spec.fee_kind = 0;            /* Percent */
    spec.fee_value = 0.0;
    spec.optional_mask = 0;
    spec.close_execution = 0;     /* NextEligiblePoint */
    spec.allowed_open_directions = 3; /* Both */
    return spec;
}

static pf_native_request_v1 blank_request(void) {
    pf_native_request_v1 request;
    memset(&request, 0, sizeof(request));
    request.struct_size = (uint32_t)sizeof(request);
    request.version = PF_NATIVE_API_VERSION;
    return request;
}

static pf_native_callbacks_v1 blank_callbacks(void* user) {
    pf_native_callbacks_v1 table;
    memset(&table, 0, sizeof(table));
    table.struct_size = (uint32_t)sizeof(table);
    table.version = PF_NATIVE_API_VERSION;
    table.user = user;
    return table;
}

/* ── Twin arms ──────────────────────────────────────────────────── */

typedef struct twin_state {
    pf_strategy_t host;
    int           calculations;
    int           sized;          /* 1 = the Sized arm. */
    int           command_error;  /* first non-zero status a command returned. */
    uint64_t      entry;
    uint64_t      exit;
    pf_twin_sizing sizing;
} twin_state;

static int twin_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    twin_state* state = (twin_state*)user;
    (void)bar;
    if (at->struct_size != sizeof(pf_native_decision_v1)) {
        state->command_error = -1000;
        return 0;
    }
    ++state->calculations;
    if (state->calculations == PF_TWIN_ENTRY_BAR) {
        pf_native_request_v1 request = blank_request();
        int rc;
        if (state->sized) {
            request.intent = PF_NATIVE_INTENT_SIZED;
            request.intent_value = 1000.0;
            request.side = PF_NATIVE_SIDE_LONG;
            request.size_basis = PF_NATIVE_SIZE_BASIS_CASH;
            request.size_time = PF_NATIVE_SIZE_AT_MATCH;
            request.grid_policy = PF_NATIVE_GRID_SNAP;
            request.label = "twin-sized";
        } else {
            request.intent = PF_NATIVE_INTENT_TRANSACT;
            request.intent_value = 1.0;
            request.label = "twin-long";
        }
        rc = strategy_native_submit_v1(state->host, &request, &state->entry, NULL);
        if (rc != PF_NATIVE_OK && state->command_error == 0) state->command_error = rc;
    } else if (state->calculations == PF_TWIN_EXIT_BAR) {
        pf_native_request_v1 request = blank_request();
        int rc;
        request.intent = PF_NATIVE_INTENT_FLATTEN;
        request.label = "twin-flat";
        rc = strategy_native_submit_v1(state->host, &request, &state->exit, NULL);
        if (rc != PF_NATIVE_OK && state->command_error == 0) state->command_error = rc;
    }
    return 0;
}

static void collect_events(pf_strategy_t host, pf_twin_result* out) {
    static pf_native_event_v1 events[PF_TWIN_MAX_EVENTS];
    int written;
    int i;
    memset(events, 0, sizeof(events));
    written = strategy_native_events_v1(host, 0, events, PF_TWIN_MAX_EVENTS);
    if (written < 0) written = 0;
    out->event_count = written;
    for (i = 0; i < written; ++i) {
        out->event_ordinal[i] = events[i].ordinal;
        out->event_kind[i] = events[i].kind;
        if (events[i].kind == PF_NATIVE_EVENT_APPLIED) {
            out->applied_price[i] = events[i].resolved_price;
            out->applied_closed[i] = events[i].closed_units;
            out->applied_opened[i] = events[i].opened_units;
        }
    }
}

static int twin_run_feed(pf_twin_result* out, const pf_native_callbacks_v1* table,
                         const pf_native_run_spec_v1* spec, const pf_bar_t* bars, int n) {
    twin_state* state = (twin_state*)table->user;
    pf_report_t report;
    int rc;
    int i;

    memset(out, 0, sizeof(*out));
    memset(&report, 0, sizeof(report));

    state->host = strategy_native_host_create_v1(table);
    if (!state->host) return -1;

    if (strategy_configure_native_v1(state->host, spec) != 0) {
        strategy_native_host_free(state->host);
        return -2;
    }

    rc = strategy_native_run_v1(state->host, bars, n, &report);
    out->completed = (rc == PF_NATIVE_OK) ? 1 : 0;

    out->trade_count = report.total_trades;
    if (out->trade_count > PF_TWIN_MAX_TRADES) out->trade_count = PF_TWIN_MAX_TRADES;
    for (i = 0; i < out->trade_count; ++i) {
        out->trades[i].entry_price = report.trades[i].entry_price;
        out->trades[i].exit_price = report.trades[i].exit_price;
        out->trades[i].qty = report.trades[i].qty;
        out->trades[i].pnl = report.trades[i].pnl;
        out->trades[i].entry_time = report.trades[i].entry_time;
        out->trades[i].exit_time = report.trades[i].exit_time;
        out->trades[i].is_long = report.trades[i].is_long;
    }
    strategy_native_report_free_v1(&report);

    strategy_native_position_v1(state->host, &out->signed_units, &out->average_price,
                                &out->lots);
    collect_events(state->host, out);
    strategy_native_host_free(state->host);
    return state->command_error;
}

static int twin_run(pf_twin_result* out, int sized) {
    twin_state state = {0};
    pf_native_callbacks_v1 table = blank_callbacks(&state);
    pf_native_run_spec_v1 spec = twin_spec();
    int n;
    const pf_bar_t* bars = pf_twin_bars(&n);
    state.sized = sized;
    table.on_bar = twin_on_bar;
    return twin_run_feed(out, &table, &spec, bars, n);
}

int pf_twin_run_c_market(pf_twin_result* out) { return twin_run(out, 0); }

int pf_twin_run_c_sized(pf_twin_result* out) { return twin_run(out, 1); }

static int sizing_defaults_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    twin_state* state = (twin_state*)user;
    pf_native_request_v1 request = blank_request();
    (void)bar;
    if (at->interval_index == 0) {
        request.intent = PF_NATIVE_INTENT_SIZED;
        request.size_basis = PF_NATIVE_SIZE_BASIS_EQUITY_FRACTION;
        request.intent_value = 0.5;
        if (state->sizing == PF_TWIN_SIZE_AT_CALL) request.size_time = PF_NATIVE_SIZE_AT_ACCEPTANCE;
        if (state->sizing == PF_TWIN_RESERVE_FEE) request.reserve_percent_fee = 1;
    } else if (at->interval_index == 1) {
        request.intent = PF_NATIVE_INTENT_FLATTEN;
    } else {
        return 0;
    }
    state->command_error = strategy_native_submit_v1(state->host, &request, NULL, NULL);
    return state->command_error;
}

int pf_twin_run_c_sizing_defaults(pf_twin_result* out, const pf_bar_t* bars, int n,
                                  uint32_t fee_kind, double fee_value, pf_twin_sizing sizing) {
    twin_state state = {0};
    pf_native_callbacks_v1 table = blank_callbacks(&state);
    pf_native_run_spec_v1 spec = twin_spec();
    state.sizing = sizing;
    table.on_bar = sizing_defaults_on_bar;
    spec.fee_kind = fee_kind;
    spec.fee_value = fee_value;
    spec.optional_mask |= PF_NATIVE_SPEC_OPTIONAL_QUANTITY_GRID;
    spec.quantity_grid = 1.0;
    return twin_run_feed(out, &table, &spec, bars, n);
}

/* ── The cancel_where twin arm ──────────────────────────────────── */

/* Three resting limits nobody can fill, whose identity fields cross: "leg" is
 * the label of two of them and the comment of the third. A form that read the
 * wrong field would therefore cancel the wrong rows, not none. */
typedef struct cancel_where_state {
    pf_strategy_t          host;
    int                    calculations;
    int                    command_error;
    pf_twin_cancel_where*  out;
} cancel_where_state;

static int cancel_where_submit(cancel_where_state* state, const char* label,
                               const char* comment) {
    pf_native_request_v1 request = blank_request();
    int rc;
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = 1.0;
    request.trigger = PF_NATIVE_TRIGGER_LIMIT;
    request.p1 = 1.0;
    request.label = label;
    request.comment = comment;
    rc = strategy_native_submit_v1(state->host, &request, NULL, NULL);
    if (rc != PF_NATIVE_OK && state->command_error == 0) state->command_error = rc;
    return rc;
}

static int cancel_where_on_bar(void* user, const pf_bar_t* bar,
                               const pf_native_decision_v1* at) {
    cancel_where_state* state = (cancel_where_state*)user;
    (void)bar;
    (void)at;
    ++state->calculations;
    if (state->calculations != 5 || state->out->ran) return 0;
    state->out->ran = 1;

    if (cancel_where_submit(state, "leg", "entry") != PF_NATIVE_OK) return 0;
    if (cancel_where_submit(state, "leg", "exit") != PF_NATIVE_OK) return 0;
    if (cancel_where_submit(state, "other", "leg") != PF_NATIVE_OK) return 0;

    state->out->comment_hits = strategy_native_cancel_where_v1(
        state->host, "leg", PF_NATIVE_FIELD_COMMENT);
    state->out->live_after_comment = strategy_native_working_len_v1(state->host);
    state->out->label_hits = strategy_native_cancel_where_v1(
        state->host, "leg", PF_NATIVE_FIELD_LABEL);
    state->out->live_after_label = strategy_native_working_len_v1(state->host);
    state->out->unmatched_hits = strategy_native_cancel_where_v1(
        state->host, "nobody", PF_NATIVE_FIELD_LABEL);

    /* The two documented C refusals. Neither is a command: the book is
     * already empty and stays that way. */
    state->out->refused_unknown_field =
        strategy_native_cancel_where_v1(state->host, "leg", 77u) == PF_NATIVE_E_TAG;
    state->out->refused_null_text =
        strategy_native_cancel_where_v1(state->host, NULL, PF_NATIVE_FIELD_LABEL)
        == PF_NATIVE_E_ARGUMENT;
    return 0;
}

int pf_twin_run_c_cancel_where(pf_twin_cancel_where* out) {
    cancel_where_state state;
    pf_native_callbacks_v1 table;
    pf_native_run_spec_v1 spec = twin_spec();
    const pf_bar_t* bars;
    int n = 0;
    int rc;

    memset(out, 0, sizeof(*out));
    memset(&state, 0, sizeof(state));
    state.out = out;

    table = blank_callbacks(&state);
    table.on_bar = cancel_where_on_bar;

    state.host = strategy_native_host_create_v1(&table);
    if (!state.host) return -1;
    if (strategy_configure_native_v1(state.host, &spec) != 0) {
        strategy_native_host_free(state.host);
        return -2;
    }
    bars = pf_twin_bars(&n);
    rc = strategy_native_run_v1(state.host, bars, n, NULL);
    out->completed = (rc == PF_NATIVE_OK) ? 1 : 0;
    strategy_native_host_free(state.host);
    return state.command_error;
}

/* ── The pyramid arm (N18): open lots through the C API ─────────── */

typedef struct pyramid_state {
    pf_strategy_t   host;
    int             calculations;
    int             command_error;  /* first non-zero status a command returned. */
    int             failures;       /* refusal rows checked inside the callback. */
    pf_twin_result* out;
} pyramid_state;

static void copy_text(char* dst, const char* src) {
    size_t n = src ? strlen(src) : 0;
    if (n >= PF_TWIN_TEXT) n = PF_TWIN_TEXT - 1;
    memset(dst, 0, PF_TWIN_TEXT);
    if (n) memcpy(dst, src, n);
}

static void observe_lots(pyramid_state* state, double mark) {
    pf_twin_result* out = state->out;
    pf_twin_observation* obs;
    int count, i;
    if (out->observation_count >= PF_TWIN_OBSERVATIONS) return;
    obs = &out->observations[out->observation_count++];
    memset(obs, 0, sizeof(*obs));
    obs->calculation = state->calculations;
    count = strategy_native_open_lot_count_v1(state->host, mark);
    obs->count = count;
    for (i = 0; i < count && i < PF_TWIN_MAX_LOTS; ++i) {
        pf_native_open_lot_v1 row;
        pf_twin_lot* lot = &obs->lots[i];
        memset(&row, 0, sizeof(row));
        row.struct_size = (uint32_t)sizeof(row);
        if (strategy_native_open_lot_get_v1(state->host, i, &row) != PF_NATIVE_OK) {
            if (state->command_error == 0) state->command_error = -2000 - i;
            continue;
        }
        lot->ordinal = row.ordinal;
        lot->entry_incarnation = row.entry_incarnation;
        lot->cycle = row.cycle;
        lot->side = row.side;
        lot->entry_bar_index = row.entry_bar_index;
        lot->entry_time_ms = row.entry_time_ms;
        lot->entry_price = row.entry_price;
        lot->signed_units = row.signed_units;
        lot->entry_commission = row.entry_commission;
        lot->mark = row.mark;
        lot->unrealized_pnl = row.unrealized_pnl;
        lot->favorable_excursion = row.favorable_excursion;
        lot->adverse_excursion = row.adverse_excursion;
        copy_text(lot->entry_label, row.entry_label);
        copy_text(lot->entry_comment, row.entry_comment);
        /* The row is its own version and its own size. */
        if (row.struct_size != sizeof(row) || row.version != PF_NATIVE_API_VERSION) {
            if (state->command_error == 0) state->command_error = -3000 - i;
        }
    }
}

/* Inside a callback there is no global CHECK context; see LCHECK below. */
#define PCHECK(state, cond, msg)                                               \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, (msg));    \
            ++(state)->failures;                                               \
        }                                                                      \
    } while (0)

static int pyramid_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    pyramid_state* state = (pyramid_state*)user;
    pf_native_request_v1 request;
    int rc = PF_NATIVE_OK;
    (void)at;
    ++state->calculations;

    /* Observations first: the book the previous command left. */
    if (state->calculations == PF_TWIN_PYRAMID_OBSERVE_A
        || state->calculations == PF_TWIN_PYRAMID_OBSERVE_B
        || state->calculations == PF_TWIN_PYRAMID_OBSERVE_C
        || state->calculations == PF_TWIN_PYRAMID_OBSERVE_D) {
        observe_lots(state, bar->close);
    }
    if (state->calculations == PF_TWIN_PYRAMID_OBSERVE_A) {
        /* The documented refusals, and a NaN mark: booking facts kept, the
         * marked P&L NaN, the label still borrowed from the new snapshot. */
        pf_native_open_lot_v1 row;
        const double nan = strtod("nan", NULL);
        int n;
        memset(&row, 0, sizeof(row));
        row.struct_size = (uint32_t)sizeof(row);
        PCHECK(state, strategy_native_open_lot_get_v1(state->host, 3, &row) == PF_NATIVE_E_ARGUMENT,
               "an out-of-range open-lot index was not refused");
        PCHECK(state, strategy_native_open_lot_get_v1(state->host, -1, &row) == PF_NATIVE_E_ARGUMENT,
               "a negative open-lot index was not refused");
        PCHECK(state, strategy_native_open_lot_get_v1(state->host, 0, NULL) == PF_NATIVE_E_ARGUMENT,
               "a NULL open-lot row was not refused");
        row.struct_size = (uint32_t)sizeof(row) + 8u;
        PCHECK(state, strategy_native_open_lot_get_v1(state->host, 0, &row) == PF_NATIVE_E_STRUCT,
               "a mis-sized open-lot row was not refused");
        n = strategy_native_open_lot_count_v1(state->host, nan);
        PCHECK(state, n == 3, "a NaN mark changed the row count");
        memset(&row, 0, sizeof(row));
        row.struct_size = (uint32_t)sizeof(row);
        if (strategy_native_open_lot_get_v1(state->host, 0, &row) == PF_NATIVE_OK) {
            PCHECK(state, row.unrealized_pnl != row.unrealized_pnl, "a NaN mark did not leave the P&L NaN");
            PCHECK(state, row.mark != row.mark, "a NaN mark was not reported as NaN");
            PCHECK(state, row.entry_label != NULL && strcmp(row.entry_label, "L1") == 0,
                   "a NaN mark lost the entry label");
            PCHECK(state, row.signed_units == 1.0, "a NaN mark lost the units");
        } else {
            PCHECK(state, 0, "open_lot_get refused row 0 after a NaN-mark snapshot");
        }
        /* Restore the marked snapshot the record compares. */
        PCHECK(state, strategy_native_open_lot_count_v1(state->host, bar->close) == 3,
               "the re-marked snapshot has another row count");
    }

    request = blank_request();
    switch (state->calculations) {
    case PF_TWIN_PYRAMID_L1:
        request.intent = PF_NATIVE_INTENT_TRANSACT; request.intent_value = 1.0;
        request.label = "L1"; request.comment = "first";
        rc = strategy_native_submit_v1(state->host, &request, NULL, NULL);
        break;
    case PF_TWIN_PYRAMID_L2:
        request.intent = PF_NATIVE_INTENT_TRANSACT; request.intent_value = 2.0;
        request.label = "L2"; request.comment = "second";
        rc = strategy_native_submit_v1(state->host, &request, NULL, NULL);
        break;
    case PF_TWIN_PYRAMID_L3:
        request.intent = PF_NATIVE_INTENT_TRANSACT; request.intent_value = 1.0;
        request.label = "L3"; request.comment = "third";
        rc = strategy_native_submit_v1(state->host, &request, NULL, NULL);
        break;
    case PF_TWIN_PYRAMID_PARTIAL:
        request.intent = PF_NATIVE_INTENT_REDUCE;
        request.reduce_size = PF_NATIVE_REDUCE_EXPLICIT_UNITS;
        request.intent_value = 1.5;
        request.label = "partial";
        rc = strategy_native_submit_v1(state->host, &request, NULL, NULL);
        break;
    case PF_TWIN_PYRAMID_REVERSE:
        request.intent = PF_NATIVE_INTENT_REVERSE_TO; request.intent_value = -1.0;
        request.label = "REV"; request.comment = "flip";
        rc = strategy_native_submit_v1(state->host, &request, NULL, NULL);
        break;
    case PF_TWIN_PYRAMID_FLAT:
        request.intent = PF_NATIVE_INTENT_FLATTEN;
        request.label = "flat";
        rc = strategy_native_submit_v1(state->host, &request, NULL, NULL);
        break;
    default:
        break;
    }
    if (rc != PF_NATIVE_OK && state->command_error == 0) state->command_error = rc;
    return 0;
}

int pf_twin_run_c_pyramid(pf_twin_result* out) {
    pyramid_state state;
    pf_native_callbacks_v1 table;
    pf_native_run_spec_v1 spec = twin_spec();
    pf_report_t report;
    const pf_bar_t* bars;
    int n = 0;
    int rc;
    int i;

    memset(out, 0, sizeof(*out));
    memset(&state, 0, sizeof(state));
    memset(&report, 0, sizeof(report));
    state.out = out;
    spec.fee_kind = 2;   /* CashPerExecution */
    spec.fee_value = PF_TWIN_PYRAMID_FEE;

    table = blank_callbacks(&state);
    table.on_bar = pyramid_on_bar;

    state.host = strategy_native_host_create_v1(&table);
    if (!state.host) return -1;
    if (strategy_configure_native_v1(state.host, &spec) != 0) {
        strategy_native_host_free(state.host);
        return -2;
    }

    bars = pf_twin_bars(&n);
    rc = strategy_native_run_v1(state.host, bars, n, &report);
    out->completed = (rc == PF_NATIVE_OK) ? 1 : 0;

    out->trade_count = report.total_trades;
    if (out->trade_count > PF_TWIN_MAX_TRADES) out->trade_count = PF_TWIN_MAX_TRADES;
    for (i = 0; i < out->trade_count; ++i) {
        out->trades[i].entry_price = report.trades[i].entry_price;
        out->trades[i].exit_price = report.trades[i].exit_price;
        out->trades[i].qty = report.trades[i].qty;
        out->trades[i].pnl = report.trades[i].pnl;
        out->trades[i].entry_time = report.trades[i].entry_time;
        out->trades[i].exit_time = report.trades[i].exit_time;
        out->trades[i].is_long = report.trades[i].is_long;
        out->trade_commission[i] = report.trades[i].commission;
        out->trade_max_runup[i] = report.trades[i].max_runup;
        out->trade_max_drawdown[i] = report.trades[i].max_drawdown;
    }
    strategy_native_report_free_v1(&report);

    strategy_native_position_v1(state.host, &out->signed_units, &out->average_price,
                                &out->lots);
    /* After the run the book is flat: the snapshot is empty from outside a
     * callback too, and a foreign handle is refused. */
    if (strategy_native_open_lot_count_v1(state.host, 100.0) != 0 && state.command_error == 0) {
        state.command_error = -4000;
    }
    if (strategy_native_open_lot_count_v1(NULL, 100.0) != PF_NATIVE_E_HANDLE
        && state.command_error == 0) {
        state.command_error = -4001;
    }
    collect_events(state.host, out);
    strategy_native_host_free(state.host);
    if (state.failures != 0 && state.command_error == 0) state.command_error = -5000 - state.failures;
    return state.command_error;
}

/* ── Behaviour suite ────────────────────────────────────────────── */

/* Refusals are decided before the command reaches the kernel, so they are
 * observable from outside a callback on a merely Ready handle. */
static void check_struct_and_tag_refusals(void) {
    pf_native_callbacks_v1 table = blank_callbacks(NULL);
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_request_v1 request;
    pf_native_state_v1 state;
    pf_strategy_t host;
    pf_native_callbacks_v1 bad = blank_callbacks(NULL);

    bad.struct_size = (uint32_t)sizeof(bad) + 8u;
    CHECK(strategy_native_host_create_v1(&bad) == NULL, "mis-sized callback table accepted");
    bad = blank_callbacks(NULL);
    bad.version = PF_NATIVE_API_VERSION + 1u;
    CHECK(strategy_native_host_create_v1(&bad) == NULL, "unknown table version accepted");
    CHECK(strategy_native_host_create_v1(NULL) == NULL, "NULL callback table accepted");

    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "host create failed");
    if (!host) return;
    CHECK_EQ_INT(strategy_configure_native_v1(host, &spec), 0, "configure_native_v1");

    request = blank_request();
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = 1.0;
    request.struct_size = (uint32_t)sizeof(request) - 4u;
    CHECK_EQ_INT(strategy_native_submit_v1(host, &request, NULL, NULL),
                 PF_NATIVE_E_STRUCT, "mis-sized request not refused");

    request = blank_request();
    request.version = PF_NATIVE_API_VERSION + 1u;
    CHECK_EQ_INT(strategy_native_submit_v1(host, &request, NULL, NULL),
                 PF_NATIVE_E_STRUCT, "unknown request version not refused");

    request = blank_request();
    request.intent = 99u;
    CHECK_EQ_INT(strategy_native_submit_v1(host, &request, NULL, NULL),
                 PF_NATIVE_E_TAG, "unknown intent tag not refused");

    /* expectation corrected: -3 -> -7, because intent 4 is now declared
     * but host sizing cannot represent an independent opening. */
    request = blank_request();
    request.intent = 4u;
    request.intent_value = 1.0;
    CHECK_EQ_INT(strategy_native_submit_v1(host, &request, NULL, NULL),
                 PF_NATIVE_E_UNSUPPORTED, "independent host sizing must report unsupported");

    request = blank_request();
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.trigger = 42u;
    CHECK_EQ_INT(strategy_native_submit_v1(host, &request, NULL, NULL),
                 PF_NATIVE_E_TAG, "unknown trigger tag not refused");

    request = blank_request();
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = 1.0;
    request.owner = PF_NATIVE_OWNER_WAIT_FOR_APPLIED;  /* no incarnations supplied */
    CHECK_EQ_INT(strategy_native_submit_v1(host, &request, NULL, NULL),
                 PF_NATIVE_E_ARGUMENT, "owner without a parent not refused");

    /* A well-formed command outside a callback is a state refusal, never an
     * exception and never a mutation. */
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = 1.0;
    CHECK_EQ_INT(strategy_native_submit_v1(host, &request, NULL, NULL),
                 PF_NATIVE_E_STATE, "submit outside a callback not refused");

    memset(&state, 0, sizeof(state));
    state.struct_size = (uint32_t)sizeof(state) + 4u;
    CHECK_EQ_INT(strategy_native_state_v1(host, &state), PF_NATIVE_E_STRUCT,
                 "mis-sized state struct not refused");
    memset(&state, 0, sizeof(state));
    state.struct_size = (uint32_t)sizeof(state);
    CHECK_EQ_INT(strategy_native_state_v1(host, &state), PF_NATIVE_OK, "state read");
    CHECK_EQ_INT(state.lifecycle, PF_NATIVE_LIFECYCLE_READY, "configured host is not Ready");
    CHECK_EQ_INT(state.failure_code, 0, "a Ready host carries a failure");

    /* A foreign handle is refused rather than misused. */
    CHECK_EQ_INT(strategy_native_working_len_v1(NULL), PF_NATIVE_E_HANDLE,
                 "NULL handle accepted");
    CHECK_EQ_INT(strategy_native_api_version(), PF_NATIVE_API_VERSION, "api version");

    strategy_native_host_free(host);
}

/* The spec extension replaces strategy_configure_native_v1 for a host that
 * needs the L2-L8 fields: the kernel configures a host exactly once. Every
 * refusal below must leave the handle usable, which is why the entry point
 * checks readiness itself instead of letting the kernel fail the host. */
static void check_spec_extension(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext;
    pf_native_callbacks_v1 table = blank_callbacks(NULL);
    pf_native_state_v1 state;
    pf_report_t report;
    pf_strategy_t host;
    const pf_bar_t* bars;
    int n = 0;

    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "extension host create failed");
    if (!host) return;

    /* Four bytes short of the current layout is no published layout: the
     * fourth one (PF_NATIVE_RUN_SPEC_EXT_V1_AUXILIARY_SIZE) is eight short. */
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext) - 4u;
    ext.version = PF_NATIVE_API_VERSION;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &spec, &ext), PF_NATIVE_E_STRUCT,
                 "mis-sized spec extension not refused");

    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_CALCULATION;
    ext.calculation = 7u;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &spec, &ext), PF_NATIVE_E_TAG,
                 "unknown calculation trigger not refused");

    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = 1u << 20;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &spec, &ext), PF_NATIVE_E_TAG,
                 "unknown extension block not refused");

    /* The risk block lives in the appended tail, so a caller sending the base
     * layout cannot declare it: the fields are not in its struct at all. */
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = PF_NATIVE_RUN_SPEC_EXT_V1_BASE_SIZE;
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_RISK;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &spec, &ext), PF_NATIVE_E_STRUCT,
                 "the risk block was accepted from a base-layout extension");

    /* The mask is bounded before the tail is: an unknown block is E_TAG even
     * when the risk bit is set without the tail to back it. */
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = PF_NATIVE_RUN_SPEC_EXT_V1_BASE_SIZE;
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_RISK | (1u << 20);
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &spec, &ext), PF_NATIVE_E_TAG,
                 "an unknown block is judged before the missing tail");

    /* expectation corrected: a capital of 0 accepted -> refused, here and at every
     * other door below, because a run says now whether it may start with no money.
     * Source: these rows in 1.16.0, and docs/pages/native-engine.md:
     * "`initial_capital`, `point_value`, `account_fx`: finite, strictly positive."
     * The refusal must leave the host free to configure. */
    {
        pf_native_run_spec_v1 invalid = spec;
        invalid.initial_capital = 0.0;
        memset(&ext, 0, sizeof(ext));
        ext.struct_size = (uint32_t)sizeof(ext);
        ext.version = PF_NATIVE_API_VERSION;
        CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &invalid, &ext),
                     PF_NATIVE_E_ARGUMENT, "a spec the kernel's validation rejects was not refused");
    }

    /* None of those refusals may have touched the handle. */
    memset(&state, 0, sizeof(state));
    state.struct_size = (uint32_t)sizeof(state);
    CHECK_EQ_INT(strategy_native_state_v1(host, &state), PF_NATIVE_OK, "extension state read");
    CHECK_EQ_INT(state.lifecycle, PF_NATIVE_LIFECYCLE_UNCONFIGURED,
                 "a refused extension configured or failed the host");

    /* A run that may start with no money can request the kernel-recorded report. */
    spec.optional_mask |= PF_NATIVE_SPEC_OPTIONAL_ZERO_CAPITAL;
    spec.initial_capital = 0.0;
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_REPORT | PF_NATIVE_SPEC_EXT_CALCULATION;
    ext.report_policy = 1u;   /* KernelRecorded */
    ext.calculation = 1u;     /* BarCloseAndFills */
    ext.max_recalculations_per_point = 4u;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &spec, &ext), PF_NATIVE_OK,
                 "the spec extension refused zero capital");

    /* Configured once: a second attempt is refused, and the handle survives. */
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &spec, &ext), PF_NATIVE_E_STATE,
                 "a second extension configure was not refused");
    CHECK_EQ_INT(strategy_native_state_v1(host, &state), PF_NATIVE_OK, "post-refusal state read");
    CHECK_EQ_INT(state.lifecycle, PF_NATIVE_LIFECYCLE_READY,
                 "the refused second configure failed the host");

    /* A kernel-recorded report carries the per-bar broker-state hash too: the
     * existing recording switch is all a C host needs, one row per script bar
     * and per curve point. */
    strategy_set_broker_state_hash_recording(host, 1);
    memset(&report, 0, sizeof(report));
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(host, bars, n, &report), PF_NATIVE_OK,
                 "the extended run did not complete");
    CHECK_EQ_INT(report.script_bars_processed, n, "each input is one complete script bar");
    CHECK(report.broker_state_hash != NULL, "a kernel-recorded C run recorded no hash row");
    CHECK(report.broker_state_hash_len == report.script_bars_processed,
          "broker_state_hash_len is not 1:1 with script_bars_processed");
    CHECK(report.broker_state_hash_len == report.equity_curve_len,
          "broker_state_hash_len is not 1:1 with the kernel-recorded curve");
    strategy_native_report_free_v1(&report);
    strategy_native_host_free(host);
}

/* replace / cancel / cancel_all / execute_current, all from inside a
 * callback, where the kernel's legality rule admits them. */
typedef struct lifecycle_state {
    pf_strategy_t host;
    int           calculations;
    int           done;
    int           failures;
    uint64_t      resting;
    uint64_t      successor;
} lifecycle_state;

/* Inside a callback there is no global CHECK context, so each row reports
 * its own line and counts into the callback's own tally. */
#define LCHECK(state, cond, msg)                                               \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, (msg));    \
            ++(state)->failures;                                               \
        }                                                                      \
    } while (0)

static void check_independent_host_sizing(pf_strategy_t host, uint64_t resting) {
    pf_native_request_v1 request = blank_request();
    request.intent = PF_NATIVE_INTENT_HOST_SIZED;
    request.owner = PF_NATIVE_OWNER_INDEPENDENT;
    request.trigger = PF_NATIVE_TRIGGER_MARKET;

    /* All three tags are declared. Host sizing can close a cohort or wait
     * for an opening, but cannot size an independent opening. Both commands
     * must report an unsupported combination, not an unknown tag. */
    CHECK_EQ_INT(strategy_native_submit_v1(host, &request, NULL, NULL),
                 PF_NATIVE_E_UNSUPPORTED, "independent host sizing on submit");
    CHECK_EQ_INT(strategy_native_replace_ext_v1(host, resting, &request, NULL, NULL),
                 PF_NATIVE_E_UNSUPPORTED, "independent host sizing on replace");
}

static int lifecycle_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    lifecycle_state* state = (lifecycle_state*)user;
    pf_native_request_v1 request;
    pf_native_working_v1 working;
    uint32_t refusal = 0xffffffffu;
    uint32_t replace_reject = 0xffffffffu;
    uint64_t replace_successor = 0xffffffffu;
    uint64_t immediate = 0;
    double units = 0.0;
    int rc;
    (void)bar;
    (void)at;
    ++state->calculations;
    if (state->calculations != 5 || state->done) return 0;
    state->done = 1;

    /* A resting limit far below the market: it never fills on its own. */
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = 1.0;
    request.trigger = PF_NATIVE_TRIGGER_LIMIT;
    request.p1 = 1.0;
    request.label = "resting";
    rc = strategy_native_submit_v1(state->host, &request, &state->resting, NULL);
    LCHECK(state, rc == PF_NATIVE_OK, "resting limit submit refused");
    if (rc != PF_NATIVE_OK) return 0;

    check_independent_host_sizing(state->host, state->resting);

    /* The working view sees exactly that request. */
    LCHECK(state, strategy_native_working_len_v1(state->host) == 1,
           "the working view does not hold one row");
    memset(&working, 0, sizeof(working));
    working.struct_size = (uint32_t)sizeof(working);
    rc = strategy_native_working_get_v1(state->host, 0, &working);
    LCHECK(state, rc == PF_NATIVE_OK, "working_get refused row 0");
    if (rc == PF_NATIVE_OK) {
        LCHECK(state, working.incarnation == state->resting, "working row names another request");
        LCHECK(state, working.intent == PF_NATIVE_INTENT_TRANSACT, "working intent differs");
        LCHECK(state, working.trigger == PF_NATIVE_TRIGGER_LIMIT, "working trigger differs");
        LCHECK(state, working.p1 == 1.0, "working trigger level differs");
        LCHECK(state, working.intent_value == 1.0, "working intent value differs");
        LCHECK(state, working.label != NULL && strcmp(working.label, "resting") == 0,
               "working label differs");
        LCHECK(state, working.remaining_kind == PF_NATIVE_REMAINING_UNITS
                      || working.remaining_kind == PF_NATIVE_REMAINING_UNBOUND,
               "working remaining kind is not a live projection");
    }
    memset(&working, 0, sizeof(working));
    working.struct_size = (uint32_t)sizeof(working);
    LCHECK(state, strategy_native_working_get_v1(state->host, 7, &working)
                  == PF_NATIVE_E_ARGUMENT,
           "an out-of-range working index was not refused");
    memset(&working, 0, sizeof(working));
    working.struct_size = (uint32_t)sizeof(working) + 4u;
    LCHECK(state, strategy_native_working_get_v1(state->host, 0, &working)
                  == PF_NATIVE_E_STRUCT,
           "a mis-sized working row was not refused");

    /* replace round-trip: a new level, a new incarnation, still one row. */
    request.p1 = 2.0;
    request.label = "replaced";
    rc = strategy_native_replace_v1(state->host, state->resting, &request, &state->successor);
    LCHECK(state, rc == PF_NATIVE_OK, "replace refused");
    LCHECK(state, state->successor != state->resting, "replace reused the incarnation");
    LCHECK(state, strategy_native_working_len_v1(state->host) == 1,
           "replace did not leave exactly one live request");
    LCHECK(state, strategy_native_replace_v1(state->host, state->resting, &request, NULL)
                  == PF_NATIVE_E_NOT_WORKING,
           "replacing the predecessor again was not refused");

    /* A REJECTED replace. strategy_native_replace_v1 answers
     * PF_NATIVE_E_REJECTED and stops there: its signature has nowhere to put
     * the RequestRejectReason that both the C++ replace and the C SUBMIT
     * surface, so a C host learns "rejected" and nothing else.
     * strategy_native_replace_ext_v1 is that same call with submit's own
     * `reject` out-parameter (R5 gap lane E18, lane E12 finding 6). */
    request.intent = PF_NATIVE_INTENT_REDUCE;
    request.reduce_size = PF_NATIVE_REDUCE_EXPLICIT_UNITS;
    request.intent_value = 0.0;
    request.label = "rejected-quantity";
    LCHECK(state, strategy_native_replace_v1(state->host, state->successor, &request, NULL)
                  == PF_NATIVE_E_REJECTED,
           "a reduce of zero units was not a rejected replace");
    replace_reject = 0xffffffffu;
    replace_successor = 0xffffffffu;
    LCHECK(state, strategy_native_replace_ext_v1(state->host, state->successor, &request,
                                                 &replace_successor, &replace_reject)
                  == PF_NATIVE_E_REJECTED,
           "the extended replace did not report the rejection");
    /* InvalidQuantity is 0, so the sentinel is what proves it was WRITTEN. */
    LCHECK(state, replace_reject == 0u, "the rejected replace named another reason");
    LCHECK(state, replace_successor == 0xffffffffu,
           "a rejected replace wrote a successor handle");

    /* A second reason, so the value is the reason and not a zeroing: a limit
     * that is no finite number is InvalidTrigger. */
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = 1.0;
    request.trigger = PF_NATIVE_TRIGGER_LIMIT;
    request.p1 = INFINITY;
    request.label = "rejected-trigger";
    replace_reject = 0xffffffffu;
    LCHECK(state, strategy_native_replace_ext_v1(state->host, state->successor, &request,
                                                 NULL, &replace_reject)
                  == PF_NATIVE_E_REJECTED,
           "a limit at infinity was not a rejected replace");
    LCHECK(state, replace_reject == 2u, "the rejected replace named another reason");

    /* Neither refusal touched the book: the named order is still working and
     * is still the successor the accepted replace issued. */
    LCHECK(state, strategy_native_working_len_v1(state->host) == 1,
           "a rejected replace changed the working book");
    memset(&working, 0, sizeof(working));
    working.struct_size = (uint32_t)sizeof(working);
    LCHECK(state, strategy_native_working_get_v1(state->host, 0, &working) == PF_NATIVE_OK
                  && working.incarnation == state->successor,
           "a rejected replace retired the request it named");

    /* The extended spelling answers every other verdict exactly as the v1 one
     * does, writes the successor on success, and leaves `reject` untouched. */
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = 1.0;
    request.trigger = PF_NATIVE_TRIGGER_LIMIT;
    request.p1 = 3.0;
    request.label = "replaced-ext";
    replace_reject = 0xffffffffu;
    replace_successor = 0;
    LCHECK(state, strategy_native_replace_ext_v1(state->host, state->successor, &request,
                                                 &replace_successor, &replace_reject)
                  == PF_NATIVE_OK,
           "the extended replace refused a good amendment");
    LCHECK(state, replace_reject == 0xffffffffu,
           "an accepted replace wrote a rejection reason");
    LCHECK(state, replace_successor != 0u && replace_successor != state->successor,
           "the extended replace did not issue a successor");
    state->successor = replace_successor;
    LCHECK(state, strategy_native_replace_ext_v1(state->host, state->resting, &request,
                                                 NULL, NULL)
                  == PF_NATIVE_E_NOT_WORKING,
           "the extended replace admitted a retired incarnation");
    LCHECK(state, strategy_native_replace_ext_v1(state->host, 0u, &request, NULL, NULL)
                  == PF_NATIVE_E_INVALID_TARGET,
           "the extended replace admitted a handle this run never issued");
    LCHECK(state, strategy_native_replace_ext_v1(NULL, state->successor, &request, NULL, NULL)
                  == PF_NATIVE_E_HANDLE,
           "the extended replace accepted a NULL host");
    LCHECK(state, strategy_native_replace_ext_v1(state->host, state->successor, NULL, NULL,
                                                 NULL)
                  == PF_NATIVE_E_ARGUMENT,
           "the extended replace accepted a NULL request");

    /* reprice: another level under the same incarnation, and nothing else. */
    replace_reject = 0xffffffffu;
    LCHECK(state, strategy_native_reprice_v1(state->host, state->successor, 4.0, &replace_reject)
                  == PF_NATIVE_OK,
           "the new price was refused");
    LCHECK(state, replace_reject == 0xffffffffu, "an accepted price wrote a rejection reason");
    LCHECK(state, strategy_native_reprice_v1(state->host, state->successor, INFINITY,
                                             &replace_reject)
                  == PF_NATIVE_E_REJECTED,
           "a price at infinity was not rejected");
    LCHECK(state, replace_reject == PF_NATIVE_REJECT_INVALID_TRIGGER,
           "the rejected price named another reason");
    LCHECK(state, strategy_native_reprice_v1(state->host, state->successor, INFINITY, NULL)
                  == PF_NATIVE_E_REJECTED,
           "a rejected price needs somewhere to write its reason");
    memset(&working, 0, sizeof(working));
    working.struct_size = (uint32_t)sizeof(working);
    LCHECK(state, strategy_native_working_len_v1(state->host) == 1
                  && strategy_native_working_get_v1(state->host, 0, &working) == PF_NATIVE_OK,
           "the new price did not leave exactly one live request");
    LCHECK(state, working.incarnation == state->successor && working.p1 == 4.0
                  && working.label != NULL && strcmp(working.label, "replaced-ext") == 0,
           "the request differs in more than its price");
    LCHECK(state, strategy_native_reprice_v1(state->host, state->resting, 4.0, NULL)
                  == PF_NATIVE_E_NOT_WORKING,
           "a retired incarnation got a new price");
    LCHECK(state, strategy_native_reprice_v1(state->host, 0u, 4.0, NULL)
                  == PF_NATIVE_E_INVALID_TARGET,
           "a handle this run never issued got a new price");
    LCHECK(state, strategy_native_reprice_v1(NULL, state->successor, 4.0, NULL)
                  == PF_NATIVE_E_HANDLE,
           "a new price was accepted for a NULL host");

    /* cancel round-trip. */
    LCHECK(state, strategy_native_cancel_v1(state->host, state->successor) == PF_NATIVE_OK,
           "cancel refused");
    LCHECK(state, strategy_native_cancel_v1(state->host, state->successor)
                  == PF_NATIVE_E_NOT_WORKING,
           "cancelling twice was not refused");
    LCHECK(state, strategy_native_working_len_v1(state->host) == 0,
           "the working view still holds a cancelled request");

    /* cancel_all: two fresh resting requests, both withdrawn. */
    request.label = "bulk-a";
    LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL) == PF_NATIVE_OK,
           "bulk-a submit refused");
    request.label = "bulk-b";
    LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL) == PF_NATIVE_OK,
           "bulk-b submit refused");
    LCHECK(state, strategy_native_working_len_v1(state->host) == 2,
           "the working view does not hold both bulk requests");
    LCHECK(state, strategy_native_cancel_all_v1(state->host) == 2,
           "cancel_all did not report two cancellations");
    LCHECK(state, strategy_native_working_len_v1(state->host) == 0,
           "cancel_all left a live request");

    /* execute_current: the two documented target refusals — a handle that is
     * not an issued one at all, and one this run never made live — then a
     * live market request that applies at this very point. */
    LCHECK(state, strategy_native_execute_current_v1(state->host, 0u,
                                                     PF_NATIVE_PRICE_AS_PRESENTED, &refusal)
                  == PF_NATIVE_E_REFUSED,
           "execute_current accepted the null handle");
    LCHECK(state, refusal == PF_NATIVE_REFUSAL_INVALID_HANDLE,
           "the null handle was not refused as InvalidHandle");
    refusal = 0xffffffffu;
    LCHECK(state, strategy_native_execute_current_v1(state->host, 999999u,
                                                     PF_NATIVE_PRICE_AS_PRESENTED, &refusal)
                  == PF_NATIVE_E_REFUSED,
           "execute_current accepted an unissued target");
    LCHECK(state, refusal == PF_NATIVE_REFUSAL_NOT_WORKING,
           "an unissued target was not refused as NotWorking");

    request = blank_request();
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = 1.0;
    request.label = "immediate";
    LCHECK(state, strategy_native_submit_v1(state->host, &request, &immediate, NULL)
                  == PF_NATIVE_OK,
           "immediate submit refused");
    LCHECK(state, strategy_native_execute_current_v1(state->host, immediate,
                                                     PF_NATIVE_PRICE_AS_PRESENTED, NULL)
                  == PF_NATIVE_EXECUTED_APPLIED,
           "execute_current did not apply");
    LCHECK(state, strategy_native_position_v1(state->host, &units, NULL, NULL) == PF_NATIVE_OK,
           "position read refused");
    LCHECK(state, units == 1.0, "execute_current did not open one unit");
    LCHECK(state, strategy_native_execute_current_v1(state->host, immediate, 77u, NULL)
                  == PF_NATIVE_E_TAG,
           "an unknown price rule was not refused");

    /* Flatten again so the run ends the way the other scenarios do. */
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_FLATTEN;
    request.label = "lifecycle-flat";
    LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL) == PF_NATIVE_OK,
           "lifecycle flatten refused");
    return 0;
}

static void check_lifecycle_round_trips(void) {
    lifecycle_state state;
    pf_native_callbacks_v1 table;
    pf_native_run_spec_v1 spec = twin_spec();
    const pf_bar_t* bars;
    int n = 0;

    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = lifecycle_on_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "lifecycle host create failed");
    if (!state.host) return;
    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0, "lifecycle configure");
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, NULL), PF_NATIVE_OK,
                 "lifecycle run did not complete");
    CHECK_EQ_INT(state.failures, 0, "lifecycle round-trips reported failures");
    CHECK(state.done == 1, "the lifecycle callback never ran");
    strategy_native_host_free(state.host);
}

/* A stop and a limit close everything in one cancel group. Moving the stop
 * keeps the limit in the book, as 1.16.0 did. Bar i opens at 100 + i and
 * reaches 2 above, so by bar 10 the limit at 110 has closed both units and
 * ended the stop, which waits far below. */
typedef struct moved_close_state {
    pf_strategy_t host;
    int           calculations;
    int           failures;
    uint64_t      stop;
} moved_close_state;

static int moved_close_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    moved_close_state* state = (moved_close_state*)user;
    pf_native_request_v1 request = blank_request();
    double units = -1.0;
    (void)bar;
    (void)at;
    ++state->calculations;
    if (state->calculations == 1) {
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = 2.0;
        LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL) == PF_NATIVE_OK,
               "the entry was refused");
        return 0;
    }
    request.intent = PF_NATIVE_INTENT_FLATTEN;
    request.trigger = PF_NATIVE_TRIGGER_STOP;
    request.group_kind = PF_NATIVE_GROUP_MEMBER;
    request.group_effect = PF_NATIVE_GROUP_CANCEL;
    request.group_id = 1u;
    request.group_cohort = 1;
    if (state->calculations == 2) {
        request.p1 = 50.0;
        LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->stop, NULL)
                      == PF_NATIVE_OK,
               "the stop was refused");
        request.trigger = PF_NATIVE_TRIGGER_LIMIT;
        request.p1 = 110.0;
        request.group_cohort = 2;
        LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL) == PF_NATIVE_OK,
               "the limit was refused");
    } else if (state->calculations == 3) {
        request.p1 = 60.0;
        LCHECK(state, strategy_native_replace_v1(state->host, state->stop, &request, NULL)
                      == PF_NATIVE_OK,
               "the stop was not moved");
        LCHECK(state, strategy_native_working_len_v1(state->host) == 2,
               "moving the stop ended the limit");
    } else if (state->calculations == 11) {
        LCHECK(state, strategy_native_position_v1(state->host, &units, NULL, NULL) == PF_NATIVE_OK
                      && units == 0.0,
               "the limit did not close both units");
        LCHECK(state, strategy_native_working_len_v1(state->host) == 0,
               "the limit's fill left the stop in the book");
    }
    return 0;
}

static void check_moved_full_close(void) {
    moved_close_state state;
    pf_native_callbacks_v1 table;
    pf_native_run_spec_v1 spec = twin_spec();
    const pf_bar_t* bars;
    int n = 0;

    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = moved_close_on_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "moved close host create failed");
    if (!state.host) return;
    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0, "moved close configure");
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, NULL), PF_NATIVE_OK,
                 "moved close run did not complete");
    CHECK_EQ_INT(state.failures, 0, "a moved full close lost its group");
    CHECK_EQ_INT(state.calculations, n, "moved close calculations");
    strategy_native_host_free(state.host);
}

/* A callback that returns non-zero latches CallbackException and ends the run
 * Failed with the documented code. */
static int refusing_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    int* calls = (int*)user;
    (void)bar;
    (void)at;
    ++*calls;
    return (*calls == 3) ? 7 : 0;
}

static void check_callback_failure_latch(void) {
    pf_native_callbacks_v1 table;
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_state_v1 state;
    pf_strategy_t host;
    const pf_bar_t* bars;
    int calls = 0;
    int n = 0;

    table = blank_callbacks(&calls);
    table.on_bar = refusing_on_bar;
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "refusing host create failed");
    if (!host) return;
    CHECK_EQ_INT(strategy_configure_native_v1(host, &spec), 0, "refusing configure");
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(host, bars, n, NULL), PF_NATIVE_E_RUN_FAILED,
                 "a refusing callback did not fail the run");

    memset(&state, 0, sizeof(state));
    state.struct_size = (uint32_t)sizeof(state);
    CHECK_EQ_INT(strategy_native_state_v1(host, &state), PF_NATIVE_OK, "failed-state read");
    CHECK_EQ_INT(state.lifecycle, PF_NATIVE_LIFECYCLE_FAILED, "lifecycle is not Failed");
    CHECK_EQ_INT(state.failure_code, PF_NATIVE_FAILURE_CALLBACK,
                 "failure is not CallbackException");
    CHECK_EQ_INT(calls, 3, "the run continued past the refusing callback");
    CHECK(strategy_get_last_error(host) && strategy_get_last_error(host)[0] != '\0',
          "the failed run has no presentation error to clear");
    CHECK_EQ_INT(strategy_native_state_v1(host, NULL), PF_NATIVE_E_ARGUMENT,
                 "a NULL state output was not refused");
    CHECK(strategy_get_last_error(host) && strategy_get_last_error(host)[0] == '\0',
          "a C-layer state refusal kept the previous run's last_error");
    strategy_native_host_free(host);

    /* The older configure symbol is implemented in c_abi.cpp rather than
     * native_c_host.cpp. Its own argument refusal must clear that same stale
     * presentation text without moving the durable Failed state. */
    calls = 0;
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "second refusing host create failed");
    if (!host) return;
    CHECK_EQ_INT(strategy_configure_native_v1(host, &spec), 0, "second refusing configure");
    CHECK_EQ_INT(strategy_native_run_v1(host, bars, n, NULL), PF_NATIVE_E_RUN_FAILED,
                 "second refusing callback did not fail the run");
    CHECK(strategy_get_last_error(host) && strategy_get_last_error(host)[0] != '\0',
          "the second failed run has no presentation error to clear");
    CHECK_EQ_INT(strategy_configure_native_v1(host, NULL), -1,
                 "a NULL native spec was not refused");
    CHECK(strategy_get_last_error(host) && strategy_get_last_error(host)[0] == '\0',
          "a C-layer configure refusal kept the previous run's last_error");
    memset(&state, 0, sizeof(state));
    state.struct_size = (uint32_t)sizeof(state);
    CHECK_EQ_INT(strategy_native_state_v1(host, &state), PF_NATIVE_OK,
                 "durable failure was not readable after C-layer refusal");
    CHECK_EQ_INT(state.lifecycle, PF_NATIVE_LIFECYCLE_FAILED,
                 "the C-layer refusal changed durable Failed state");
    strategy_native_host_free(host);
}

/* Event polling: the history is append-only, so the same cursor always
 * answers the same prefix and advancing by the last ordinal never repeats or
 * skips a row. */
static void check_event_polling(void) {
    pf_twin_result result;
    pf_strategy_t host;
    twin_state state;
    pf_native_callbacks_v1 table;
    pf_native_run_spec_v1 spec = twin_spec();
    static pf_native_event_v1 first[PF_TWIN_MAX_EVENTS];
    static pf_native_event_v1 again[PF_TWIN_MAX_EVENTS];
    static pf_native_event_v1 page[8];
    const pf_bar_t* bars;
    int n = 0;
    int a, b, i, seen;
    uint64_t cursor;

    memset(&result, 0, sizeof(result));
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = twin_on_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "polling host create failed");
    if (!state.host) return;
    host = state.host;
    CHECK_EQ_INT(strategy_configure_native_v1(host, &spec), 0, "polling configure");
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(host, bars, n, NULL), PF_NATIVE_OK, "polling run");

    memset(first, 0, sizeof(first));
    memset(again, 0, sizeof(again));
    a = strategy_native_events_v1(host, 0, first, PF_TWIN_MAX_EVENTS);
    b = strategy_native_events_v1(host, 0, again, PF_TWIN_MAX_EVENTS);
    CHECK(a > 0, "the run recorded no events");
    CHECK_EQ_INT(a, b, "the same cursor answered a different length");
    for (i = 0; i < a && i < b; ++i) {
        CHECK(first[i].ordinal == again[i].ordinal, "event ordinal moved between calls");
        CHECK(first[i].kind == again[i].kind, "event kind moved between calls");
        /* Non-decreasing, not strictly increasing: an applied execution and
         * its account observation share one ordinal. */
        if (i > 0) CHECK(first[i].ordinal >= first[i - 1].ordinal, "events are not ordered");
    }

    /* Walking the history in pages of 8 visits exactly the same rows. */
    cursor = 0;
    seen = 0;
    for (;;) {
        int written;
        memset(page, 0, sizeof(page));
        written = strategy_native_events_v1(host, cursor, page, 8);
        CHECK(written >= 0, "paged polling failed");
        if (written <= 0) break;
        for (i = 0; i < written; ++i) {
            if (seen < a) {
                CHECK(page[i].ordinal == first[seen].ordinal, "paged ordinal differs");
                CHECK(page[i].kind == first[seen].kind, "paged kind differs");
            }
            ++seen;
        }
        cursor = page[written - 1].ordinal;
    }
    CHECK_EQ_INT(seen, a, "paged polling visited a different number of events");
    CHECK_EQ_INT(strategy_native_events_v1(host, first[a - 1].ordinal, page, 8), 0,
                 "polling past the last ordinal returned rows");
    strategy_native_host_free(host);
}

/* ── V19-B: the event retention and the acknowledgement, from C ─────
 *
 * The retention word travels in pf_native_run_spec_ext_v1's fifth layout,
 * under PF_NATIVE_SPEC_EXT_EVENT_RETENTION. A caller that does not send it --
 * strategy_configure_native_v1, an earlier layout, a clear bit -- keeps FULL,
 * the record its layout was published with. */
typedef struct retention_run {
    int configure;          /* strategy_configure_native_ext_v1's status */
    int rows;
    int commands;
    int drivers;
    int accounts;
    uint64_t first;         /* the first returned ordinal (0 when none) */
    uint64_t window;        /* strategy_native_event_window_v1 */
    /* strategy_native_events_dropped_v1, per kind */
    uint64_t dropped_commands;
    uint64_t dropped_drivers;
    uint64_t dropped_accounts;
    int below_window_margin; /* strategy_native_margin_call_v1 at window - 1 */
} retention_run;

static int retention_poll_begin(void* user) {
    twin_state* state = (twin_state*)user;
    return strategy_native_acknowledge_events_v1(state->host, 0) == PF_NATIVE_OK ? 0 : 1;
}

/* The calculation at which a mid-run host first acknowledges: after the
 * entry (PF_TWIN_ENTRY_BAR) and before the exit (PF_TWIN_EXIT_BAR). */
#define RETENTION_MID_ACK_CALCULATION 20

/* The twin arm, plus "nothing read yet" acknowledged once, in the middle of
 * the run. */
static int retention_mid_ack_bar(void* user, const pf_bar_t* bar,
                                 const pf_native_decision_v1* at) {
    twin_state* state = (twin_state*)user;
    const int rc = twin_on_bar(user, bar, at);
    if (state->calculations == RETENTION_MID_ACK_CALCULATION) {
        CHECK_EQ_INT(strategy_native_acknowledge_events_v1(state->host, 0), PF_NATIVE_OK,
                     "the mid-run acknowledgement was refused");
    }
    return rc;
}

/* size 0 = strategy_configure_native_v1 alone. poll: 0 = never acknowledges,
 * 1 = acknowledges at its run begin, 2 = first acknowledges in mid-run. */
static retention_run retention_case(uint32_t size, uint32_t mask, uint32_t word,
                                    uint32_t reserved2, int poll) {
    static pf_native_event_v1 rows[PF_TWIN_MAX_EVENTS];
    retention_run out;
    twin_state state;
    pf_native_callbacks_v1 table;
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext;
    const pf_bar_t* bars;
    int n = 0;
    int i;

    memset(&out, 0, sizeof(out));
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = twin_on_bar;
    if (poll == 1) table.on_run_begin = retention_poll_begin;
    if (poll == 2) table.on_bar = retention_mid_ack_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "retention host create failed");
    if (!state.host) {
        out.configure = -100;
        return out;
    }
    if (size == 0u) {
        out.configure = strategy_configure_native_v1(state.host, &spec);
    } else {
        memset(&ext, 0, sizeof(ext));
        ext.struct_size = size;
        ext.version = PF_NATIVE_API_VERSION;
        ext.present_mask = mask;
        ext.event_retention = word;
        ext.reserved2 = reserved2;
        out.configure = strategy_configure_native_ext_v1(state.host, &spec, &ext);
    }
    if (out.configure == PF_NATIVE_OK) {
        bars = pf_twin_bars(&n);
        CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, NULL), PF_NATIVE_OK,
                     "retention run");
        memset(rows, 0, sizeof(rows));
        out.rows = strategy_native_events_v1(state.host, 0, rows, PF_TWIN_MAX_EVENTS);
        for (i = 0; i < out.rows; ++i) {
            if (i == 0) out.first = rows[i].ordinal;
            if (rows[i].kind == PF_NATIVE_EVENT_DRIVER_POINT) {
                ++out.drivers;
            } else if (rows[i].kind == PF_NATIVE_EVENT_ACCOUNT) {
                ++out.accounts;
            } else {
                ++out.commands;
            }
        }
        CHECK_EQ_INT(strategy_native_event_window_v1(state.host, &out.window), PF_NATIVE_OK,
                     "retention window read");
        CHECK_EQ_INT(strategy_native_events_dropped_v1(state.host, PF_NATIVE_EVENT_ACCEPTED,
                                                       &out.dropped_commands),
                     PF_NATIVE_OK, "dropped command count read");
        CHECK_EQ_INT(strategy_native_events_dropped_v1(state.host, PF_NATIVE_EVENT_DRIVER_POINT,
                                                       &out.dropped_drivers),
                     PF_NATIVE_OK, "dropped driver count read");
        CHECK_EQ_INT(strategy_native_events_dropped_v1(state.host, PF_NATIVE_EVENT_ACCOUNT,
                                                       &out.dropped_accounts),
                     PF_NATIVE_OK, "dropped account count read");
        out.below_window_margin = PF_NATIVE_ABSENT;
        if (out.window > 1u) {
            pf_native_margin_call_v1 call;
            memset(&call, 0, sizeof(call));
            call.struct_size = (uint32_t)sizeof(call);
            out.below_window_margin =
                strategy_native_margin_call_v1(state.host, out.window - 1u, &call);
        }
    }
    strategy_native_host_free(state.host);
    return out;
}

static void check_event_retention(void) {
    const uint32_t current = (uint32_t)sizeof(pf_native_run_spec_ext_v1);
    const uint32_t bit = PF_NATIVE_SPEC_EXT_EVENT_RETENTION;
    retention_run v1, clear, older, full, commands, window, polled, bad_word, bad_reserved,
        older_bit, fifth, mid;

    v1 = retention_case(0u, 0u, 0u, 0u, 0);
    clear = retention_case(current, 0u, PF_NATIVE_EVENT_RETENTION_WINDOW, 0u, 0);
    older = retention_case(PF_NATIVE_RUN_SPEC_EXT_V1_AUXILIARY_SIZE, 0u, 0u, 0u, 0);
    full = retention_case(current, bit, PF_NATIVE_EVENT_RETENTION_FULL, 0u, 0);
    commands = retention_case(current, bit, PF_NATIVE_EVENT_RETENTION_COMMANDS, 0u, 0);
    window = retention_case(current, bit, PF_NATIVE_EVENT_RETENTION_WINDOW, 0u, 0);
    polled = retention_case(current, bit, PF_NATIVE_EVENT_RETENTION_WINDOW, 0u, 1);
    mid = retention_case(current, bit, PF_NATIVE_EVENT_RETENTION_WINDOW, 0u, 2);
    bad_word = retention_case(current, bit, 7u, 0u, 0);
    bad_reserved = retention_case(current, bit, PF_NATIVE_EVENT_RETENTION_FULL, 1u, 0);
    older_bit = retention_case(PF_NATIVE_RUN_SPEC_EXT_V1_AUXILIARY_SIZE, bit,
                               PF_NATIVE_EVENT_RETENTION_WINDOW, 0u, 0);
    /* K-ULP4 appended a sixth layout; the fifth still carries the word. */
    fifth = retention_case(PF_NATIVE_RUN_SPEC_EXT_V1_RETENTION_SIZE, bit,
                           PF_NATIVE_EVENT_RETENTION_COMMANDS, 0u, 0);

    /* A caller that does not send the word keeps everything. */
    CHECK_EQ_INT(v1.configure, PF_NATIVE_OK, "the v1 spec was refused");
    CHECK(v1.drivers > 0 && v1.accounts > 0 && v1.commands > 0,
          "a v1 caller lost part of its record");
    CHECK(v1.window == 1u, "a v1 caller's window moved");
    CHECK_EQ_INT(clear.configure, PF_NATIVE_OK, "a clear retention bit was refused");
    CHECK(clear.rows == v1.rows && clear.window == 1u,
          "a clear retention bit did not keep FULL");
    CHECK_EQ_INT(older.configure, PF_NATIVE_OK, "the fourth layout was refused");
    CHECK(older.rows == v1.rows && older.window == 1u, "the fourth layout did not keep FULL");
    CHECK_EQ_INT(full.configure, PF_NATIVE_OK, "FULL was refused");
    CHECK(full.rows == v1.rows && full.window == 1u, "FULL is not the v1 record");
    /* COMMANDS: every command and account row, no driver point. */
    CHECK_EQ_INT(commands.configure, PF_NATIVE_OK, "COMMANDS was refused");
    CHECK(commands.drivers == 0, "COMMANDS kept a driver point");
    CHECK(commands.commands == v1.commands && commands.accounts == v1.accounts,
          "COMMANDS dropped a command or an account row");
    CHECK(commands.window == 1u, "COMMANDS retired a command");
    /* WINDOW, a host that never acknowledges: served by its callbacks, its
     * window closes at every script bar; no driver point, no account row. */
    CHECK_EQ_INT(window.configure, PF_NATIVE_OK, "WINDOW was refused");
    CHECK(window.drivers == 0 && window.accounts == 0, "WINDOW kept a driver or account row");
    CHECK(window.window > 1u, "WINDOW retired nothing");
    CHECK(window.rows == 0 || window.first >= window.window,
          "WINDOW returned a row below its window");
    /* WINDOW, a host that acknowledged "nothing read yet" at its begin: it
     * keeps every command. */
    CHECK_EQ_INT(polled.configure, PF_NATIVE_OK, "a polling WINDOW host was refused");
    CHECK(polled.commands == v1.commands && polled.drivers == 0 && polled.accounts == 0,
          "a polling WINDOW host lost an unread command");
    CHECK(polled.window == 1u, "a polling WINDOW host's unread commands were retired");
    /* Refusals: a word outside the enumeration, a nonzero reserved word, and
     * the bit from a layout that has no field for it. */
    CHECK_EQ_INT(bad_word.configure, PF_NATIVE_E_TAG, "an unknown retention word was accepted");
    CHECK_EQ_INT(bad_reserved.configure, PF_NATIVE_E_TAG, "a nonzero reserved2 was accepted");
    CHECK_EQ_INT(older_bit.configure, PF_NATIVE_E_STRUCT,
                 "the retention bit was accepted from the fourth layout");
    CHECK_EQ_INT(fifth.configure, PF_NATIVE_OK, "the fifth layout's retention word was refused");
    CHECK(fifth.drivers == 0 && fifth.commands == v1.commands,
          "the fifth layout did not read COMMANDS");
    /* No silent loss: every event a retention let go unread is counted, per
     * kind, exactly. FULL drops nothing; COMMANDS drops every driver point;
     * WINDOW drops every driver point and account row, and, for a host that
     * never acknowledged, every command its window retired -- exactly the
     * commands FULL holds that it no longer does. A host that acknowledged at
     * its begin drops no command. */
    CHECK(v1.dropped_commands == 0u && v1.dropped_drivers == 0u && v1.dropped_accounts == 0u,
          "FULL counted a dropped event");
    CHECK(commands.dropped_commands == 0u && commands.dropped_accounts == 0u
              && commands.dropped_drivers == (uint64_t)v1.drivers,
          "COMMANDS did not count exactly its driver points");
    CHECK(window.dropped_drivers == (uint64_t)v1.drivers
              && window.dropped_accounts == (uint64_t)v1.accounts,
          "WINDOW did not count exactly its driver points and account rows");
    CHECK(window.dropped_commands == (uint64_t)(v1.commands - window.commands)
              && window.dropped_commands > 0u,
          "WINDOW did not count exactly the commands a non-acknowledging host missed");
    CHECK(polled.dropped_commands == 0u && polled.dropped_drivers == (uint64_t)v1.drivers
              && polled.dropped_accounts == (uint64_t)v1.accounts,
          "an acknowledging WINDOW host was counted a dropped command");
    /* WINDOW, a host that first acknowledges in the middle of the run
     * (calculation 20, between the entry at 10 and the exit at 30), through
     * ordinal 0. Until then retire_journal retires through every ordinal and
     * counts each retired command dropped (never acknowledged); from then on
     * it retires only through the acknowledged ordinal 0, which is none, and
     * counts nothing. So the entry's commands, retired before calculation 20,
     * are dropped and counted; the exit's commands, recorded after it, are
     * all kept; and dropped plus kept is every command the run recorded
     * (the same decisions as v1: retention changes no decision). */
    CHECK_EQ_INT(mid.configure, PF_NATIVE_OK, "a mid-run acknowledging WINDOW host was refused");
    CHECK(mid.dropped_commands > 0u && mid.commands > 0,
          "a mid-run acknowledgement did not split its commands into dropped and kept");
    CHECK(mid.dropped_commands + (uint64_t)mid.commands == (uint64_t)v1.commands,
          "a mid-run acknowledging host did not count exactly the commands it missed");
    CHECK(mid.dropped_commands <= window.dropped_commands && mid.window > 1u
              && (mid.rows == 0 || mid.first >= mid.window),
          "a mid-run acknowledging host's window is not the one its acknowledgement froze");
    CHECK(mid.dropped_drivers == (uint64_t)v1.drivers
              && mid.dropped_accounts == (uint64_t)v1.accounts,
          "a mid-run acknowledgement changed the driver or account drop count");
    /* The margin-call read answers PF_NATIVE_ABSENT for an ordinal below the
     * window; "dropped" is reported only by strategy_native_events_dropped_v1
     * above. */
    CHECK_EQ_INT(window.below_window_margin, PF_NATIVE_ABSENT,
                 "a retired ordinal changed the v1 margin-call answer");
    {
        uint64_t count = 7u;
        CHECK_EQ_INT(strategy_native_events_dropped_v1(NULL, PF_NATIVE_EVENT_ACCOUNT, &count),
                     PF_NATIVE_E_HANDLE, "a NULL handle's dropped count was accepted");
        CHECK(count == 7u, "a refused dropped count wrote its output");
    }
    /* The two symbols refuse what they cannot read. */
    CHECK_EQ_INT(strategy_native_acknowledge_events_v1(NULL, 0u), PF_NATIVE_E_HANDLE,
                 "a NULL handle's acknowledgement was accepted");
    CHECK_EQ_INT(strategy_native_event_window_v1(NULL, NULL), PF_NATIVE_E_HANDLE,
                 "a NULL handle's window read was accepted");
}

/* ── K-ULP4: whole lots and the tolerance tail, from C ─
 *
 * The first lot has 150,000,000 - 130,000,000 steps left. Selling
 * 20,000,000 steps takes none of the second lot, with or without tolerance. */
typedef struct kulp4_state {
    pf_strategy_t host;
    int bar;
    int error;
    uint64_t last;
} kulp4_state;

static int kulp4_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    static const double units[4] = {1.5, 1.3, 2.9, 0.2};
    static const int reduces[4] = {0, 1, 0, 1};
    kulp4_state* state = (kulp4_state*)user;
    const int b = state->bar++;
    pf_native_request_v1 request;
    uint64_t incarnation = 0;
    uint32_t reject = 0;
    (void)bar;
    (void)at;
    if (b % 2 != 0 || b / 2 >= 4) return 0;
    request = blank_request();
    request.trigger = PF_NATIVE_TRIGGER_MARKET;
    request.label = "k-ulp4";
    request.comment = "";
    if (reduces[b / 2]) {
        request.intent = PF_NATIVE_INTENT_REDUCE;
        request.reduce_size = PF_NATIVE_REDUCE_EXPLICIT_UNITS;
    } else {
        request.intent = PF_NATIVE_INTENT_TRANSACT;
    }
    request.intent_value = units[b / 2];
    if (strategy_native_submit_v1(state->host, &request, &incarnation, &reject) != PF_NATIVE_OK
        && state->error == 0) {
        state->error = 1;
    }
    state->last = incarnation;
    return 0;
}

/* size 0 = strategy_configure_native_v1 alone; otherwise the extension at
 * that size, carrying the tolerance bit when `tolerance` is not 0. Answers the
 * configure status, the last request's MATCH_REJECTED reason (-1 when it has
 * none), the book's lot count and the lifecycle. */
static int kulp4_case(uint32_t size, double tolerance, uint32_t* error, uint32_t* field,
                      int* reason, int* lots, uint32_t* lifecycle) {
    static pf_native_event_v1 rows[256];
    kulp4_state state;
    pf_native_callbacks_v1 table;
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext;
    pf_native_state_v1 run_state;
    pf_bar_t bars[12];
    int configure;
    int got;
    int fills = 0;
    int i;

    *reason = -1;
    *lots = -1;
    *lifecycle = 0;
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = kulp4_on_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "K-ULP4 host create failed");
    if (!state.host) return -100;
    spec.session_key = "native-c-api-k-ulp4";
    spec.initial_capital = 1e9;
    spec.fee_kind = PF_NATIVE_FEE_CASH_PER_EXECUTION;
    if (size == 0u) {
        configure = strategy_configure_native_v1(state.host, &spec);
    } else {
        memset(&ext, 0, sizeof(ext));
        ext.struct_size = size;
        ext.version = PF_NATIVE_API_VERSION;
        ext.present_mask = PF_NATIVE_SPEC_EXT_EVENT_RETENTION;
        ext.event_retention = PF_NATIVE_EVENT_RETENTION_FULL;
        if (tolerance != 0.0) {
            ext.present_mask |= PF_NATIVE_SPEC_EXT_QUANTITY_TOLERANCE;
            ext.quantity_tolerance = tolerance;
        }
        configure = strategy_configure_native_ext_result_v1(state.host, &spec, &ext, error,
                                                             field);
    }
    if (configure == PF_NATIVE_OK) {
        for (i = 0; i < 12; ++i) {
            bars[i].open = bars[i].high = bars[i].low = bars[i].close = 100.0;
            bars[i].volume = 5.0;
            bars[i].timestamp = (int64_t)i * 300000;
        }
        CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, 12, NULL), PF_NATIVE_OK,
                     "K-ULP4 run");
        CHECK_EQ_INT(state.error, 0, "a K-ULP4 submit was refused");
        memset(&run_state, 0, sizeof(run_state));
        run_state.struct_size = (uint32_t)sizeof(run_state);
        run_state.version = PF_NATIVE_API_VERSION;
        CHECK_EQ_INT(strategy_native_state_v1(state.host, &run_state), PF_NATIVE_OK,
                     "K-ULP4 state read");
        *lifecycle = run_state.lifecycle;
        memset(rows, 0, sizeof(rows));
        for (i = 0; i < 256; ++i) {
            rows[i].struct_size = (uint32_t)sizeof(rows[i]);
            rows[i].version = PF_NATIVE_API_VERSION;
        }
        got = strategy_native_events_v1(state.host, 0, rows, 256);
        for (i = 0; i < got; ++i) {
            if (rows[i].kind == PF_NATIVE_EVENT_APPLIED && rows[i].incarnation == state.last) {
                CHECK(rows[i].closed_units == 0.2, "the last sale did not take exactly 0.2");
                ++fills;
            }
            if (rows[i].kind == PF_NATIVE_EVENT_MATCH_REJECTED
                && rows[i].incarnation == state.last) {
                *reason = (int)rows[i].reason;
            }
        }
        CHECK_EQ_INT(fills, 1, "expected one fill for the last sale");
        *lots = strategy_native_open_lot_count_v1(state.host, NAN);
    }
    strategy_native_host_free(state.host);
    return configure;
}

static void check_unrepresentable_quantity(void) {
    uint32_t error = 0;
    uint32_t field = 0;
    uint32_t lifecycle = 0;
    int reason = 0;
    int lots = 0;
    const uint32_t current = (uint32_t)sizeof(pf_native_run_spec_ext_v1);

    CHECK_EQ_INT(PF_NATIVE_MATCH_REJECT_UNREPRESENTABLE_QUANTITY, 10,
                 "the typed quantity refusal's word moved");
    CHECK_EQ_INT(PF_NATIVE_SPEC_FIELD_QUANTITY_TOLERANCE, 65,
                 "the tolerance's field word moved");
    CHECK_EQ_INT(PF_NATIVE_SPEC_EXT_QUANTITY_TOLERANCE, 1u << 11,
                 "the tolerance's mask bit moved");
    /* expectation corrected: refusal and 2 lots -> fill and 1 lot, because
     * the first lot has exactly 0.2 left when counted in steps of 1e-8. */
    CHECK_EQ_INT(kulp4_case(0u, 0.0, &error, &field, &reason, &lots, &lifecycle), PF_NATIVE_OK,
                 "the K-ULP4 v1 spec was refused");
    CHECK_EQ_INT(reason, -1, "the whole-lot sale was refused");
    CHECK_EQ_INT(lifecycle, PF_NATIVE_LIFECYCLE_COMPLETED, "the exact run did not complete");
    CHECK_EQ_INT(lots, 1, "only the second lot should remain");
    /* The tolerance tail: the close ends at the first lot, whole. */
    CHECK_EQ_INT(kulp4_case(current, 1e-10, &error, &field, &reason, &lots, &lifecycle),
                 PF_NATIVE_OK, "the tolerance tail was refused");
    CHECK_EQ_INT(reason, -1, "a close within the tolerance was refused");
    CHECK_EQ_INT(lifecycle, PF_NATIVE_LIFECYCLE_COMPLETED, "the tolerant run did not complete");
    CHECK_EQ_INT(lots, 1, "the close within the tolerance did not end at the lot");
    /* The bit from the fifth layout, which has no field for it, and a bad
     * value, named by its field. */
    CHECK_EQ_INT(kulp4_case(PF_NATIVE_RUN_SPEC_EXT_V1_RETENTION_SIZE, 1e-10, &error, &field,
                            &reason, &lots, &lifecycle),
                 PF_NATIVE_E_STRUCT, "the tolerance bit was accepted from the fifth layout");
    error = 0;
    field = 0;
    CHECK(kulp4_case(current, -1.0, &error, &field, &reason, &lots, &lifecycle) != PF_NATIVE_OK,
          "a negative tolerance was accepted");
    CHECK_EQ_INT(error, PF_NATIVE_SPEC_ERROR_NOT_FINITE_POSITIVE,
                 "a negative tolerance named another error");
    CHECK_EQ_INT(field, PF_NATIVE_SPEC_FIELD_QUANTITY_TOLERANCE,
                 "a negative tolerance named another field");
}

/* ── The unfilled-order cap tail ─────────────────────────────────────
 *
 * The extension at `size`, carrying PF_NATIVE_SPEC_EXT_MAX_UNFILLED_ORDERS
 * with `cap` when `with_bit` is set. Answers the configure status and, for a
 * completed twin run, its continuation hash. Both runs stay below the cap,
 * so only the setting distinguishes their continuation hashes. */
static int unfilled_cap_case(uint32_t size, int with_bit, uint64_t cap, uint64_t* hash) {
    twin_state state;
    pf_native_callbacks_v1 table;
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext;
    const pf_bar_t* bars;
    int n = 0;
    int configure;

    *hash = 0u;
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = twin_on_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "unfilled-order cap host create failed");
    if (!state.host) return -100;
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = size;
    ext.version = PF_NATIVE_API_VERSION;
    if (with_bit) {
        ext.present_mask = PF_NATIVE_SPEC_EXT_MAX_UNFILLED_ORDERS;
        ext.max_unfilled_orders = cap;
    }
    configure = strategy_configure_native_ext_v1(state.host, &spec, &ext);
    if (configure == PF_NATIVE_OK) {
        bars = pf_twin_bars(&n);
        CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, NULL), PF_NATIVE_OK,
                     "unfilled-order cap run");
        CHECK_EQ_INT(strategy_native_continuation_hash_v1(state.host, hash), PF_NATIVE_OK,
                     "unfilled-order cap continuation hash refused");
    }
    strategy_native_host_free(state.host);
    return configure;
}

static void check_unfilled_order_cap_tail(void) {
    const uint32_t current = (uint32_t)sizeof(pf_native_run_spec_ext_v1);
    uint64_t without = 0u;
    uint64_t seven = 0u;
    uint64_t refused = 0u;

    CHECK_EQ_INT(PF_NATIVE_SPEC_EXT_MAX_UNFILLED_ORDERS, 1u << 12,
                 "the unfilled-order cap's mask bit moved");
    CHECK_EQ_INT(unfilled_cap_case(current, 0, 0u, &without), PF_NATIVE_OK,
                 "the full layout without the cap bit was refused");
    CHECK_EQ_INT(unfilled_cap_case(current, 1, 7u, &seven), PF_NATIVE_OK,
                 "the full layout with the cap bit was refused");
    CHECK(without != 0u && seven != 0u, "a completed cap run reported a zero continuation hash");
    CHECK(seven != without, "a cap of 7 did not reach the run spec");
    CHECK_EQ_INT(unfilled_cap_case(PF_NATIVE_RUN_SPEC_EXT_V1_TOLERANCE_SIZE, 1, 7u, &refused),
                 PF_NATIVE_E_STRUCT, "the cap bit was accepted from the sixth layout");
}

/* The quiet-interval word. Bars 0 to 3 warm the run up, then only the time
 * moves, from the end of bar 3 to the opening of bar 6: two periods without a
 * print. Answers the configure status and the calculations of the run. */
static int quiet_interval_case(uint32_t size, uint32_t mask, uint32_t word, int* calculations) {
    twin_state state = {0};
    pf_native_callbacks_v1 table = blank_callbacks(&state);
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext = {0};
    const pf_bar_t* bars = pf_twin_bars(NULL);
    int configure;

    table.on_bar = twin_on_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "quiet-interval host create failed");
    if (!state.host) return -100;
    ext.struct_size = size;
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = mask;
    ext.quiet_interval_bars = word;
    configure = strategy_configure_native_ext_v1(state.host, &spec, &ext);
    if (configure == PF_NATIVE_OK) {
        CHECK_EQ_INT(strategy_stream_begin(state.host, bars, 4, "5", "5"), 0,
                     "the quiet-interval warmup did not begin");
        CHECK_EQ_INT(strategy_stream_advance_time(state.host, bars[6].timestamp), 0,
                     "the time did not move");
        CHECK_EQ_INT(strategy_stream_end(state.host, 0), 0, "the quiet stream did not end");
    }
    *calculations = state.calculations;
    strategy_native_host_free(state.host);
    return configure;
}

static void check_quiet_interval_word(void) {
    const uint32_t current = (uint32_t)sizeof(pf_native_run_spec_ext_v1);
    const uint32_t bit = PF_NATIVE_SPEC_EXT_QUIET_INTERVAL_BARS;
    int calculations = 0;

    CHECK_EQ_INT(quiet_interval_case(current, 0u, 0u, &calculations), PF_NATIVE_OK,
                 "the full layout without the quiet-interval bit was refused");
    CHECK_EQ_INT(calculations, 4 + 2, "a period without a print is no bar without the bit");
    CHECK_EQ_INT(quiet_interval_case(current, bit, 1u, &calculations), PF_NATIVE_OK,
                 "a quiet-interval word of 1 was refused");
    CHECK_EQ_INT(calculations, 4 + 2, "a period without a print is no bar with 1");
    CHECK_EQ_INT(quiet_interval_case(current, bit, 0u, &calculations), PF_NATIVE_OK,
                 "a quiet-interval word of 0 was refused");
    CHECK_EQ_INT(calculations, 4, "a period without a print is a bar with 0");
    CHECK_EQ_INT(quiet_interval_case(current, bit, 2u, &calculations), PF_NATIVE_E_TAG,
                 "a quiet-interval word of 2 was accepted");
    CHECK_EQ_INT(quiet_interval_case(PF_NATIVE_RUN_SPEC_EXT_V1_TOLERANCE_SIZE, bit, 0u,
                                     &calculations),
                 PF_NATIVE_E_STRUCT, "the quiet-interval bit was accepted from the sixth layout");
}

static int capped_bids(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    twin_state* state = (twin_state*)user;
    pf_native_request_v1 bid = blank_request();
    (void)bar;
    (void)at;
    bid.intent = PF_NATIVE_INTENT_TRANSACT;
    bid.intent_value = 1;
    bid.trigger = PF_NATIVE_TRIGGER_LIMIT;
    bid.p1 = 90;
    CHECK_EQ_INT(strategy_native_submit_v1(state->host, &bid, NULL, NULL), PF_NATIVE_OK,
                 "the first bid should fit");
    bid.p1 = 89;
    state->command_error = strategy_native_submit_v1(state->host, &bid, NULL, NULL);
    return 0;
}

static void check_unfilled_order_cap_enforced(void) {
    twin_state state = {0};
    pf_native_callbacks_v1 table = blank_callbacks(&state);
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext = {0};
    pf_bar_t bar = *pf_twin_bars(NULL);
    bar.open = bar.high = bar.low = bar.close = 100;
    spec.initial_capital = 1000;
    spec.price_tick = 1;
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_MAX_UNFILLED_ORDERS;
    ext.max_unfilled_orders = 1;
    table.on_bar = capped_bids;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "capped host create failed");
    if (!state.host) return;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext), PF_NATIVE_OK,
                 "a cap of one should configure");
    CHECK_EQ_INT(strategy_native_run_v1(state.host, &bar, 1, NULL), PF_NATIVE_E_RUN_FAILED,
                 "the second bid should stop the run even when the callback returns success");
    CHECK_EQ_INT(state.command_error, PF_NATIVE_E_STATE, "the second bid should fail");
    CHECK(strcmp(strategy_get_last_error_code(state.host), "max_unfilled_orders_exceeded") == 0,
          "missing unfilled order failure code");
    CHECK(strcmp(strategy_get_last_error_args(state.host), "{\"count\":2,\"limit\":1}") == 0,
          "wrong attempted count or limit");
    strategy_native_host_free(state.host);
}

/* A market order in a reduce group through the C surface: its fill lowers the
 * others. A sub-step host close fails at match; 2^60 overflows at submit. */
typedef struct kulp5_state {
    pf_strategy_t host;
    int bar;
    int error;
    int pending_case;
    uint64_t open1000;
    int64_t cycle;
    uint64_t resting;
    uint64_t target;
    uint64_t cohort;
    uint64_t child;
} kulp5_state;

static uint64_t kulp5_submit(kulp5_state* state, const pf_native_request_v1* request) {
    uint64_t incarnation = 0;
    uint32_t reject = 0;
    if (strategy_native_submit_v1(state->host, request, &incarnation, &reject) != PF_NATIVE_OK
        && state->error == 0) {
        state->error = 1;
    }
    return incarnation;
}

static pf_native_request_v1 kulp5_request(uint32_t intent, uint32_t reduce_size, double value,
                                          int64_t cohort) {
    pf_native_request_v1 request = blank_request();
    request.intent = intent;
    request.reduce_size = reduce_size;
    request.intent_value = value;
    if (cohort != 0) {
        request.group_kind = PF_NATIVE_GROUP_MEMBER;
        request.group_effect = PF_NATIVE_GROUP_REDUCE;
        request.group_id = 9;
        request.group_cohort = cohort;
    }
    request.label = "k-ulp5";
    request.comment = "";
    return request;
}

static int kulp5_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    kulp5_state* state = (kulp5_state*)user;
    const int b = state->bar++;
    pf_native_request_v1 request;
    (void)bar;
    (void)at;
    if (state->pending_case) {
        if (b == 0) {
            uint64_t owner;
            request = kulp5_request(PF_NATIVE_INTENT_TRANSACT, 0u, 1.0, 0);
            request.trigger = PF_NATIVE_TRIGGER_STOP;
            request.p1 = 200.0;
            owner = kulp5_submit(state, &request);
            request = kulp5_request(PF_NATIVE_INTENT_REDUCE, PF_NATIVE_REDUCE_OWNER_OPENED, 0.0, 2);
            request.owner = PF_NATIVE_OWNER_WAIT_FOR_APPLIED;
            request.owner_n = 1u;
            request.owner_incarnations = &owner;
            state->child = kulp5_submit(state, &request);
            /* expectation corrected: 2^60 units -> 2^64, and cash of 1e13 -> 1e22
             * below, because the unit of the book grows with an order and only
             * 2^63 whole units are too many for it (docs/pages/native-engine.md,
             * "What a host gets from a quantity"). */
            request = kulp5_request(PF_NATIVE_INTENT_TRANSACT, 0u, 0x1p64, 1);
            uint64_t incarnation = 0;
            uint32_t reject = UINT32_MAX;
            CHECK_EQ_INT(strategy_native_submit_v1(state->host, &request, &incarnation, &reject),
                         PF_NATIVE_E_REJECTED, "oversized submit");
            CHECK_EQ_INT(reject, PF_NATIVE_REJECT_INVALID_QUANTITY, "oversized submit reason");
            CHECK(incarnation == 0, "the oversized order received an incarnation");
            reject = UINT32_MAX;
            CHECK_EQ_INT(strategy_native_replace_ext_v1(state->host, owner, &request,
                                                        &incarnation, &reject),
                         PF_NATIVE_E_REJECTED, "oversized replacement");
            CHECK_EQ_INT(reject, PF_NATIVE_REJECT_INVALID_QUANTITY, "oversized replace reason");
            CHECK(incarnation == 0, "oversized replacement received a successor");
            CHECK_EQ_INT(strategy_native_working_len_v1(state->host), 2, "lost owner or child");
            request = kulp5_request(PF_NATIVE_INTENT_TRANSACT, 0u, 1.0, 0);
            state->resting = kulp5_submit(state, &request);
            CHECK(state->resting == state->child + 1, "refusal consumed an incarnation");
            request = kulp5_request(PF_NATIVE_INTENT_SIZED, 0u, 1e22, 0);
            request.side = PF_NATIVE_SIDE_LONG;
            request.size_basis = PF_NATIVE_SIZE_BASIS_CASH;
            request.size_time = PF_NATIVE_SIZE_AT_MATCH;
            state->target = kulp5_submit(state, &request);
            CHECK_EQ_INT(strategy_native_execute_current_v1(state->host, state->target,
                                                            PF_NATIVE_PRICE_AS_PRESENTED, NULL),
                         PF_NATIVE_EXECUTED_MATCH_REJECTED, "oversized current execution");
        }
        return 0;
    }
    if (b == 0) {
        uint64_t first;
        CHECK_EQ_INT(strategy_native_cohort_open_v1(state->host, &state->cohort),
                     PF_NATIVE_OK, "cohort_open was refused");
        request = kulp5_request(PF_NATIVE_INTENT_TRANSACT, 0u, 0.5, 0);
        first = kulp5_submit(state, &request);
        CHECK_EQ_INT(strategy_native_cohort_add_v1(state->host, state->cohort, first),
                     PF_NATIVE_OK, "cohort_add of A was refused");
    } else if (b == 2) {
        request = kulp5_request(PF_NATIVE_INTENT_TRANSACT, 0u, 1000.1, 0);
        state->open1000 = kulp5_submit(state, &request);
        CHECK_EQ_INT(strategy_native_cohort_add_v1(state->host, state->cohort, state->open1000),
                     PF_NATIVE_OK, "cohort_add of B was refused");
    } else if (b == 4) {
        request = kulp5_request(PF_NATIVE_INTENT_REDUCE, PF_NATIVE_REDUCE_EXPLICIT_UNITS, 1000.0, 0);
        request.owner = PF_NATIVE_OWNER_BIND_OPENING;
        request.owner_n = 1u;
        request.owner_incarnations = &state->open1000;
        request.owner_cycle = state->cycle;
        (void)kulp5_submit(state, &request);
    } else if (b == 6) {
        request = kulp5_request(PF_NATIVE_INTENT_REDUCE, PF_NATIVE_REDUCE_EXPLICIT_UNITS, 1000.0, 3);
        request.trigger = PF_NATIVE_TRIGGER_LIMIT;
        request.p1 = 150.0;
        state->resting = kulp5_submit(state, &request);
        request = kulp5_request(PF_NATIVE_INTENT_REDUCE, PF_NATIVE_REDUCE_EXPLICIT_UNITS, 0.3, 1);
        (void)kulp5_submit(state, &request);
    }
    return 0;
}

static int kulp5_fraction(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    kulp5_state* state = (kulp5_state*)user;
    kulp5_on_bar(user, bar, at);
    if (state->bar == 7) {
        pf_native_request_v1 request = kulp5_request(
            PF_NATIVE_INTENT_REDUCE, PF_NATIVE_REDUCE_SCOPE_FRACTION, 1.0, 2);
        state->target = kulp5_submit(state, &request);
    }
    return 0;
}

static int kulp5_substep(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    kulp5_state* state = (kulp5_state*)user;
    kulp5_on_bar(user, bar, at);
    if (state->bar == 7) {
        /* In no group: the other close's 0.3 would take all of it first. */
        pf_native_request_v1 request = kulp5_request(PF_NATIVE_INTENT_HOST_SIZED, 0u, 0.0, 0);
        request.owner = PF_NATIVE_OWNER_BIND_COHORT;
        request.cohort = state->cohort;
        state->target = kulp5_submit(state, &request);
    }
    return 0;
}

static int kulp5_close_units(void* user, const pf_native_close_view_v1* view, double* units) {
    (void)user;
    /* Less than any step, whatever the two lots add up to. */
    CHECK(view->scope_exposure_units > 0x1p-54, "the cohort holds nothing");
    *units = 0x1p-54;
    return PF_NATIVE_ANSWER_PROVIDED;
}

static int kulp5_on_applied(void* user, const pf_native_applied_v1* applied,
                            const pf_native_decision_v1* at) {
    kulp5_state* state = (kulp5_state*)user;
    (void)at;
    if (applied->incarnation == state->open1000) state->cycle = applied->cycle_after;
    return 0;
}

/* Runs one case; answers the lifecycle and the rows. */
static uint32_t kulp5_run(kulp5_state* state, int pending_case,
                          int (*on_bar)(void*, const pf_bar_t*, const pf_native_decision_v1*),
                          pf_native_event_v1* rows, int capacity, int* got) {
    pf_native_callbacks_v1 table;
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext;
    pf_native_state_v1 run_state;
    pf_bar_t bars[12];
    int i;

    memset(state, 0, sizeof(*state));
    state->pending_case = pending_case;
    table = blank_callbacks(state);
    table.on_bar = on_bar;
    table.on_applied = kulp5_on_applied;
    table.on_close_units = kulp5_close_units;
    state->host = strategy_native_host_create_v1(&table);
    CHECK(state->host != NULL, "K-ULP5 host create failed");
    *got = 0;
    if (!state->host) return 0u;
    spec.session_key = pending_case ? "native-c-api-k-ulp5-pending" : "native-c-api-k-ulp5-p5b";
    spec.initial_capital = 1e9;
    spec.fee_kind = PF_NATIVE_FEE_CASH_PER_EXECUTION;
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_EVENT_RETENTION;
    ext.event_retention = PF_NATIVE_EVENT_RETENTION_FULL;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(state->host, &spec, &ext), PF_NATIVE_OK,
                 "the K-ULP5 spec was refused");
    for (i = 0; i < 12; ++i) {
        bars[i].open = bars[i].high = bars[i].low = bars[i].close = 100.0;
        bars[i].volume = 5.0;
        bars[i].timestamp = (int64_t)i * 300000;
    }
    CHECK_EQ_INT(strategy_native_run_v1(state->host, bars, 12, NULL),
                 PF_NATIVE_OK, "K-ULP5 run result");
    CHECK_EQ_INT(state->error, 0, "a K-ULP5 submit was refused");
    memset(&run_state, 0, sizeof(run_state));
    run_state.struct_size = (uint32_t)sizeof(run_state);
    run_state.version = PF_NATIVE_API_VERSION;
    CHECK_EQ_INT(strategy_native_state_v1(state->host, &run_state), PF_NATIVE_OK,
                 "K-ULP5 state read");
    memset(rows, 0, sizeof(*rows) * (size_t)capacity);
    for (i = 0; i < capacity; ++i) {
        rows[i].struct_size = (uint32_t)sizeof(rows[i]);
        rows[i].version = PF_NATIVE_API_VERSION;
    }
    *got = strategy_native_events_v1(state->host, 0, rows, capacity);
    return run_state.lifecycle;
}

/* `deferrals`: 1 for a target of the group, 0 for one that is in no group. */
static void kulp5_check_resting(kulp5_state state, const pf_native_event_v1* rows, int got,
                                int deferrals) {
    pf_native_working_v1 working;
    const double resting_units = 1000.0 - 0.3;
    int i, n;
    int reduced = 0, deferred = 0, found = 0;
    for (i = 0; i < got; ++i) {
        if (rows[i].kind == PF_NATIVE_EVENT_RESERVATION_REDUCED
            && rows[i].incarnation == state.resting) {
            CHECK(rows[i].closed_units == 0.3, "the 0.3 fill was not deducted");
            ++reduced;
        }
        if (rows[i].kind == PF_NATIVE_EVENT_DEFERRED_GROUP && rows[i].incarnation == state.target) {
            CHECK(rows[i].closed_units == 0.3, "the target deferred another deduction");
            ++deferred;
        }
    }
    /* expectation corrected: no reduction and no deferral -> one of each, and
     * 1000 -> 999.7 units left, because "a market order is a member of its
     * group like any other order" (include/pineforge/native_order.hpp, Member). */
    CHECK_EQ_INT(reduced, 1, "the resting member saw another number of reductions");
    CHECK_EQ_INT(deferred, deferrals, "the target saw another number of deferred deductions");
    n = strategy_native_working_len_v1(state.host);
    for (i = 0; i < n; ++i) {
        memset(&working, 0, sizeof(working));
        working.struct_size = (uint32_t)sizeof(working);
        working.version = PF_NATIVE_API_VERSION;
        if (strategy_native_working_get_v1(state.host, i, &working) != PF_NATIVE_OK) continue;
        if (working.incarnation != state.resting) continue;
        CHECK_EQ_INT(working.remaining_kind, PF_NATIVE_REMAINING_UNITS,
                     "the resting member lost its units");
        CHECK(working.remaining_units == resting_units,
              "the resting member has another number of units left");
        ++found;
    }
    /* expectation corrected: 0 working -> 1 after the fraction, because the
     * position stays open. */
    CHECK_EQ_INT(found, 1, "the resting member is no longer working");
}

static void check_reservation_absorbed(void) {
    static pf_native_event_v1 rows[256];
    kulp5_state state;
    pf_native_open_lot_v1 lot = {0};
    int got, i, applied, refused;
    uint32_t lifecycle = kulp5_run(&state, 0, kulp5_fraction, rows, 256, &got);
    CHECK_EQ_INT(lifecycle, PF_NATIVE_LIFECYCLE_COMPLETED, "the absorbed deduction stopped the run");
    CHECK(got >= 0, "the fraction event read failed");
    kulp5_check_resting(state, rows, got, 1);
    /* 20,000,000 and 10,000,000 steps remain after the first market cut: 0.3,
     * less the 0.3 of that fill, is nothing.
     * expectation corrected: one fill of 0.3 -> none, and 0 lots -> 2, because
     * "when its group has taken all of it, the request ends with
     * CancelReason::Group" (docs/pages/native-engine.md). */
    applied = 0;
    refused = 0;
    for (i = 0; i < got; ++i) {
        if (rows[i].incarnation != state.target) continue;
        if (rows[i].kind == PF_NATIVE_EVENT_APPLIED) ++applied;
        if (rows[i].kind == PF_NATIVE_EVENT_CANCELLED) {
            CHECK_EQ_INT(rows[i].reason, PF_NATIVE_CANCEL_GROUP, "the fraction ended for another reason");
            ++refused;
        }
    }
    CHECK_EQ_INT(applied, 0, "the fraction closed what its group had taken");
    CHECK_EQ_INT(refused, 1, "the fraction did not end by its group");
    CHECK_EQ_INT(strategy_native_open_lot_count_v1(state.host, NAN), 2,
                 "the book holds another number of lots");
    strategy_native_host_free(state.host);

    lifecycle = kulp5_run(&state, 0, kulp5_substep, rows, 256, &got);
    CHECK_EQ_INT(lifecycle, PF_NATIVE_LIFECYCLE_COMPLETED, "the sub-step refusal stopped the run");
    CHECK(got >= 0, "the sub-step event read failed");
    kulp5_check_resting(state, rows, got, 0);
    refused = 0;
    for (i = 0; i < got; ++i) {
        CHECK(rows[i].incarnation != state.target || rows[i].kind != PF_NATIVE_EVENT_APPLIED,
              "the refused sub-step close filled");
        if (rows[i].kind == PF_NATIVE_EVENT_MATCH_REJECTED && rows[i].incarnation == state.target) {
            CHECK_EQ_INT(rows[i].interval_index, 7, "sub-step close refusal bar");
            CHECK_EQ_INT(rows[i].reason, PF_NATIVE_MATCH_REJECT_UNREPRESENTABLE_QUANTITY,
                         "sub-step close reason");
            ++refused;
        }
    }
    CHECK_EQ_INT(refused, 1, "missing sub-step refusal");
    CHECK_EQ_INT(strategy_native_open_lot_count_v1(state.host, NAN), 2,
                 "the sub-step close spent a lot");
    lot.struct_size = (uint32_t)sizeof(lot);
    lot.version = PF_NATIVE_API_VERSION;
    CHECK_EQ_INT(strategy_native_open_lot_get_v1(state.host, 0, &lot), PF_NATIVE_OK,
                 "the head lot could not be read");
    CHECK(lot.signed_units == 0.2, "the refused close moved the head lot");
    CHECK_EQ_INT(strategy_native_open_lot_get_v1(state.host, 1, &lot), PF_NATIVE_OK,
                 "the second lot could not be read");
    CHECK(lot.signed_units == 0.1, "the refused close moved the second lot");
    strategy_native_host_free(state.host);

    lifecycle = kulp5_run(&state, 1, kulp5_on_bar, rows, 256, &got);
    /* expectation corrected: failed after one bar -> completed, because only the order is refused. */
    CHECK_EQ_INT(lifecycle, PF_NATIVE_LIFECYCLE_COMPLETED, "the step overflow stopped the run");
    CHECK_EQ_INT(state.bar, 12, "missing bars after the overflow");
    CHECK(got >= 0, "the event read failed");
    applied = 0;
    refused = 0;
    for (i = 0; i < got; ++i) {
        CHECK(rows[i].kind != PF_NATIVE_EVENT_DEFERRED_GROUP, "overflow deferred a deduction");
        if (rows[i].kind == PF_NATIVE_EVENT_MATCH_REJECTED && rows[i].incarnation == state.target) {
            CHECK_EQ_INT(rows[i].reason, PF_NATIVE_MATCH_REJECT_UNREPRESENTABLE_QUANTITY,
                         "oversized current execution reason");
            ++refused;
        }
        if (rows[i].kind == PF_NATIVE_EVENT_APPLIED) {
            CHECK(rows[i].incarnation == state.resting && rows[i].opened_units == 1.0,
                  "unexpected fill after refusal");
            ++applied;
        }
    }
    CHECK_EQ_INT(applied, 1, "missing fill after refusal");
    CHECK_EQ_INT(refused, 1, "missing match refusal");
    strategy_native_host_free(state.host);
}

/* ── L9's risk limits, read back through the C event history ────── */

/* One opening per calculation, with a limit of one applied fill per day: the
 * first fill reaches the limit, the kernel appends a NativeRiskEvent, and
 * every later opening of that day is refused. All forty twin bars are five
 * minutes apart from epoch 0, so they are one session day and the block never
 * lifts inside the run. */
typedef struct risk_state {
    pf_strategy_t host;
    int           calculations;
    int           submit_error;
} risk_state;

static int risk_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    risk_state* state = (risk_state*)user;
    pf_native_request_v1 request;
    int rc;
    (void)bar;
    (void)at;
    ++state->calculations;
    if (state->calculations != 1 && state->calculations != 5 && state->calculations != 9) {
        return 0;
    }
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = 1.0;
    request.label = state->calculations == 1 ? "risk-enter" : "risk-probe";
    rc = strategy_native_submit_v1(state->host, &request, NULL, NULL);
    /* The kernel accepts every one of them: a risk block refuses the MATCH,
     * not the command. */
    if (rc != PF_NATIVE_OK && state->submit_error == 0) state->submit_error = rc;
    return 0;
}

static void check_risk_event(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext;
    pf_native_callbacks_v1 table;
    risk_state state;
    static pf_native_event_v1 events[PF_TWIN_MAX_EVENTS];
    const pf_bar_t* bars;
    int n = 0;
    int written, i;
    int risk_events = 0;
    int applied = 0;
    int first_risk = -1;

    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = risk_on_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "risk host create failed");
    if (!state.host) return;

    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_RISK;
    ext.risk_has_max_fills_per_day = 1u;
    ext.risk_max_fills_per_day = 1u;
    ext.risk_day_basis = PF_NATIVE_RISK_DAY_SESSION;
    ext.risk_action = PF_NATIVE_RISK_BLOCK_OPENINGS;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext), PF_NATIVE_OK,
                 "the risk extension was refused");

    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, NULL), PF_NATIVE_OK,
                 "the risk run did not complete");
    /* expectation corrected: rejected -> OK, because the block of a risk limit is asked at the
     * match alone (docs/pages/native-engine.md, "Risk limits"). */
    CHECK_EQ_INT(state.submit_error, PF_NATIVE_OK, "a command was refused during the risk run");

    memset(events, 0, sizeof(events));
    written = strategy_native_events_v1(state.host, 0, events, PF_TWIN_MAX_EVENTS);
    CHECK(written > 0, "the risk run recorded no events");
    for (i = 0; i < written; ++i) {
        if (events[i].kind == PF_NATIVE_EVENT_RISK && first_risk < 0) first_risk = i;
        if (events[i].kind == PF_NATIVE_EVENT_RISK) ++risk_events;
        if (events[i].kind == PF_NATIVE_EVENT_APPLIED) ++applied;
    }
    CHECK_EQ_INT(risk_events, 1, "the breach delivered a different number of risk events");
    CHECK_EQ_INT(applied, 1, "the risk block did not stop the later openings");
    if (first_risk >= 0) {
        const pf_native_event_v1* row = &events[first_risk];
        CHECK_EQ_INT(row->reason, PF_NATIVE_RISK_MAX_FILLS_PER_DAY,
                     "the risk event named another limit");
        CHECK(row->price == 1.0, "the risk event reported another observed value");
        CHECK(row->raw_price == 1.0, "the risk event reported another limit");
        CHECK(row->incarnation == 0u, "the risk event named a request");
        CHECK(row->successor != 0u, "the risk event carried no matching point");
        CHECK(row->effective_time_ms > 0, "the risk event carried no cursor");
        CHECK_EQ_INT(row->struct_size, (int)sizeof(pf_native_event_v1),
                     "the risk event is a different struct");
        CHECK_EQ_INT(row->version, PF_NATIVE_API_VERSION, "the risk event is another version");
        /* Epoch day 0 on a 24x7 session: the day key is the session day the
         * breach was measured in, and every twin bar is in it. */
        CHECK_EQ_INT(row->cycle_before, 0, "the risk event named another risk day");
    }
    strategy_native_host_free(state.host);
}

/* ── The read-only accessors the C++ host has answered all along ──
 *
 * Eight of them are optionals in C++; PF_NATIVE_ABSENT is the C spelling of
 * that empty, and these two scenarios execute BOTH sides of every one that
 * has two. */

typedef struct probe_state {
    pf_strategy_t host;
    int           calculations;
    int           applied;
    int           failures;
    int           absent_partial_at_close;
    int           present_partial_at_applied;
    int           absent_series_before_delivery;
    int           present_series_after_delivery;
    int           absent_liquidation_when_flat;
    double        liquidation_price;
    double        position_units;
    double        position_avg;
    double        marked_equity_probe;
    double        marked_equity_mark;
    uint64_t      trail;
    int           trail_unarmed_seen;
    int           trail_armed_seen;
    double        trail_best;
    double        trail_level;
    uint64_t      risk_fills_today;
    uint32_t      risk_blocked;
} probe_state;

static int plain_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    probe_state* state = (probe_state*)user;
    pf_bar_t partial;
    pf_native_trail_state_v1 trail;
    pf_native_risk_state_v1 risk;
    double price = 0.0;
    (void)bar;
    (void)at;
    ++state->calculations;
    if (state->calculations != 3) return 0;

    /* The bar's own close calculation is outside the path walk. */
    memset(&partial, 0, sizeof(partial));
    if (strategy_native_partial_bar_v1(state->host, &partial) == PF_NATIVE_ABSENT) {
        state->absent_partial_at_close = 1;
    }
    /* A run that declared no subscription has no series at any index. */
    if (strategy_native_series_bar_v1(state->host, 0u, &partial) == PF_NATIVE_ABSENT) {
        state->absent_series_before_delivery = 1;
    }
    /* No margin model and a flat book: no level to solve. */
    price = 1.0;
    if (strategy_native_liquidation_price_v1(state->host, &price) == PF_NATIVE_ABSENT
        && price != price) {
        state->absent_liquidation_when_flat = 1;
    }
    /* An incarnation this run never issued is not a live trail. */
    memset(&trail, 0, sizeof(trail));
    trail.struct_size = (uint32_t)sizeof(trail);
    LCHECK(state, strategy_native_trail_state_v1(state->host, 4242u, &trail)
                      == PF_NATIVE_ABSENT,
           "an unissued incarnation answered a trail state");
    /* A run with no risk block reports the zero ledger, not a refusal. */
    memset(&risk, 0, sizeof(risk));
    risk.struct_size = (uint32_t)sizeof(risk);
    LCHECK(state, strategy_native_risk_state_v1(state->host, &risk) == PF_NATIVE_OK,
           "the zero risk ledger was refused");
    LCHECK(state, risk.blocked == 0u && risk.has_reason == 0u && risk.fills_today == 0u
                      && risk.consecutive_loss_days == 0u && risk.peak_equity == 0.0
                      && risk.day_open_equity == 0.0,
           "a run without a risk block reported a nonzero ledger");
    return 0;
}

static void check_absent_accessors(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    pf_native_trail_state_v1 trail;
    pf_native_risk_state_v1 risk;
    probe_state state;
    const pf_bar_t* bars;
    pf_bar_t bar;
    uint64_t driven = 0xffffffffu;
    uint64_t skipped = 0xffffffffu;
    uint64_t first_hash = 0;
    uint64_t second_hash = 0;
    double value = 0.0;
    int n = 0;

    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = plain_on_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "absent-accessor host create failed");
    if (!state.host) return;

    /* Every accessor refuses a NULL output before it reads the kernel. */
    CHECK_EQ_INT(strategy_native_partial_bar_v1(state.host, NULL), PF_NATIVE_E_ARGUMENT,
                 "partial_bar accepted a NULL output");
    CHECK_EQ_INT(strategy_native_series_bar_v1(state.host, 0u, NULL), PF_NATIVE_E_ARGUMENT,
                 "series_bar accepted a NULL output");
    CHECK_EQ_INT(strategy_native_liquidation_price_v1(state.host, NULL), PF_NATIVE_E_ARGUMENT,
                 "liquidation_price accepted a NULL output");
    CHECK_EQ_INT(strategy_native_marked_equity_v1(state.host, 100.0, NULL),
                 PF_NATIVE_E_ARGUMENT, "marked_equity accepted a NULL output");
    CHECK_EQ_INT(strategy_native_continuation_hash_v1(state.host, NULL), PF_NATIVE_E_ARGUMENT,
                 "continuation_hash accepted a NULL output");
    CHECK_EQ_INT(strategy_native_risk_state_v1(state.host, NULL), PF_NATIVE_E_ARGUMENT,
                 "risk_state accepted a NULL output");
    CHECK_EQ_INT(strategy_native_trail_state_v1(state.host, 1u, NULL), PF_NATIVE_E_ARGUMENT,
                 "trail_state accepted a NULL output");
    /* Both counters are optional; asking for neither is still legal. */
    CHECK_EQ_INT(strategy_native_recalculations_v1(state.host, NULL, NULL), PF_NATIVE_OK,
                 "recalculations refused two NULL counters");

    /* The two size-prefixed outputs enforce their prefix. */
    memset(&trail, 0, sizeof(trail));
    trail.struct_size = (uint32_t)sizeof(trail) - 4u;
    CHECK_EQ_INT(strategy_native_trail_state_v1(state.host, 1u, &trail), PF_NATIVE_E_STRUCT,
                 "a mis-sized trail state was not refused");
    memset(&risk, 0, sizeof(risk));
    risk.struct_size = (uint32_t)sizeof(risk) - 4u;
    CHECK_EQ_INT(strategy_native_risk_state_v1(state.host, &risk), PF_NATIVE_E_STRUCT,
                 "a mis-sized risk state was not refused");

    /* A handle this API did not create is refused by every accessor. */
    CHECK_EQ_INT(strategy_native_partial_bar_v1(NULL, &bar), PF_NATIVE_E_HANDLE,
                 "partial_bar accepted a NULL handle");
    CHECK_EQ_INT(strategy_native_continuation_hash_v1(NULL, &first_hash), PF_NATIVE_E_HANDLE,
                 "continuation_hash accepted a NULL handle");

    /* Before configure there is no run identity for a handle to name. */
    memset(&trail, 0, sizeof(trail));
    trail.struct_size = (uint32_t)sizeof(trail);
    CHECK_EQ_INT(strategy_native_trail_state_v1(state.host, 1u, &trail), PF_NATIVE_E_STATE,
                 "trail_state answered before the run had an identity");

    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0, "absent-accessor configure");
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, NULL), PF_NATIVE_OK,
                 "the absent-accessor run did not complete");
    CHECK_EQ_INT(state.failures, 0, "in-callback absent-accessor rows failed");
    CHECK(state.absent_partial_at_close,
          "current_partial_bar answered inside the bar's own close calculation");
    CHECK(state.absent_series_before_delivery,
          "an undeclared subscription index answered a series bar");
    CHECK(state.absent_liquidation_when_flat,
          "a flat book with no margin model answered a liquidation price");

    /* The counters measure RE-calculations: the script bar's own close
     * calculation is not one, so a BarClose run drives none and suppresses
     * none however many bars it calculated. check_live_accessors() is the
     * other side of this, under BarCloseAndFills. */
    CHECK(state.calculations == n, "the plain run did not calculate every bar");
    CHECK_EQ_INT(strategy_native_recalculations_v1(state.host, &driven, &skipped),
                 PF_NATIVE_OK, "recalculation counters refused");
    CHECK_EQ_INT((int)driven, 0, "a BarClose run drove a recalculation");
    CHECK_EQ_INT((int)skipped, 0, "an unbudgeted BarClose run suppressed a calculation");

    CHECK_EQ_INT(strategy_native_continuation_hash_v1(state.host, &first_hash), PF_NATIVE_OK,
                 "continuation hash refused");
    CHECK(first_hash != 0u, "a completed run reported a zero continuation hash");

    /* Marked equity is answerable after the run: a flat book marks at the
     * capital the run started with, whatever the mark. */
    CHECK_EQ_INT(strategy_native_marked_equity_v1(state.host, 1000.0, &value), PF_NATIVE_OK,
                 "marked_equity refused");
    CHECK(value == spec.initial_capital,
          "a flat book did not mark at the initial capital");
    strategy_native_host_free(state.host);

    /* The identity is a function of the declarations and the inputs, so the
     * same run answers the same hash. */
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = plain_on_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "second absent-accessor host create failed");
    if (!state.host) return;
    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0, "second configure");
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, NULL), PF_NATIVE_OK,
                 "the second run did not complete");
    CHECK_EQ_INT(strategy_native_continuation_hash_v1(state.host, &second_hash), PF_NATIVE_OK,
                 "second continuation hash refused");
    CHECK(first_hash == second_hash,
          "two identical runs answered different continuation hashes");
    strategy_native_host_free(state.host);
}

/* The present side: a run that declares a margin model, a risk limit, a
 * higher-timeframe series and the fill-cascade trigger, so every accessor
 * that can answer does. */

#define PROBE_ENTRY_BAR 3
#define PROBE_TRAIL_BAR 6
#define PROBE_READ_BAR  12
#define PROBE_CAPITAL   100.0
#define PROBE_UNITS     2.0
#define PROBE_MAINTENANCE 0.25
#define PROBE_TRAIL_OFFSET 5.0

static int probe_on_applied(void* user, const pf_native_applied_v1* applied,
                            const pf_native_decision_v1* at) {
    probe_state* state = (probe_state*)user;
    pf_bar_t partial;
    (void)applied;
    (void)at;
    ++state->applied;
    if (state->applied != 1) return 0;
    /* An applied fill sits inside the script bar's path walk, which is
     * exactly where the bar so far exists. */
    memset(&partial, 0, sizeof(partial));
    if (strategy_native_partial_bar_v1(state->host, &partial) == PF_NATIVE_OK) {
        state->present_partial_at_applied =
            (partial.high >= partial.close && partial.low <= partial.close) ? 1 : 0;
    }
    return 0;
}

static int probe_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    probe_state* state = (probe_state*)user;
    pf_native_request_v1 request;
    pf_native_trail_state_v1 trail;
    pf_native_risk_state_v1 risk;
    pf_bar_t series;
    double price = 0.0;
    uint64_t incarnation = 0;
    (void)bar;
    (void)at;
    ++state->calculations;

    if (state->calculations == PROBE_ENTRY_BAR) {
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = PROBE_UNITS;
        request.label = "probe-entry";
        LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL)
                          == PF_NATIVE_OK, "the probe entry was refused");
        return 0;
    }
    if (state->calculations == PROBE_TRAIL_BAR) {
        /* A protective sell trail on the long, armed just above the entry.
         * The feed only rises, so it arms and tracks without ever firing. */
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_REDUCE;
        request.reduce_size = PF_NATIVE_REDUCE_EXPLICIT_UNITS;
        request.intent_value = PROBE_UNITS;
        request.trigger = PF_NATIVE_TRIGGER_TRAIL;
        request.p1 = PROBE_TRAIL_OFFSET;
        request.trail_has_arm_price = 1;
        request.p2 = bar->close + 1.0;
        request.label = "probe-trail";
        LCHECK(state, strategy_native_submit_v1(state->host, &request, &incarnation, NULL)
                          == PF_NATIVE_OK, "the probe trail was refused");
        state->trail = incarnation;
        memset(&trail, 0, sizeof(trail));
        trail.struct_size = (uint32_t)sizeof(trail);
        LCHECK(state, strategy_native_trail_state_v1(state->host, state->trail, &trail)
                          == PF_NATIVE_OK, "a live trail answered no state");
        state->trail_unarmed_seen = (trail.activated == 0u && trail.best_price == 0.0
                                     && trail.current_level == 0.0
                                     && trail.activation_ordinal == 0u) ? 1 : 0;
        return 0;
    }
    if (state->calculations != PROBE_READ_BAR) return 0;

    /* The trail has long since armed and is riding the running best. */
    memset(&trail, 0, sizeof(trail));
    trail.struct_size = (uint32_t)sizeof(trail);
    LCHECK(state, strategy_native_trail_state_v1(state->host, state->trail, &trail)
                      == PF_NATIVE_OK, "the armed trail answered no state");
    state->trail_armed_seen = (trail.activated != 0u && trail.activation_ordinal != 0u) ? 1 : 0;
    state->trail_best = trail.best_price;
    state->trail_level = trail.current_level;

    /* The "15" series over a "5" input has delivered completed buckets. */
    memset(&series, 0, sizeof(series));
    if (strategy_native_series_bar_v1(state->host, 0u, &series) == PF_NATIVE_OK) {
        state->present_series_after_delivery =
            (series.high >= series.low && series.timestamp >= 0) ? 1 : 0;
    }
    /* An index past the declared list stays absent. */
    LCHECK(state, strategy_native_series_bar_v1(state->host, 4u, &series) == PF_NATIVE_ABSENT,
           "an undeclared subscription index answered");

    /* A carried long under a maintenance-only model has a solvable level. */
    LCHECK(state, strategy_native_position_v1(state->host, &state->position_units,
                                              &state->position_avg, NULL) == PF_NATIVE_OK,
           "the probe position was refused");
    price = 0.0;
    if (strategy_native_liquidation_price_v1(state->host, &price) == PF_NATIVE_OK) {
        state->liquidation_price = price;
    }
    state->marked_equity_mark = state->position_avg + 10.0;
    LCHECK(state, strategy_native_marked_equity_v1(state->host, state->marked_equity_mark,
                                                   &state->marked_equity_probe)
                      == PF_NATIVE_OK, "marked equity was refused mid-run");

    memset(&risk, 0, sizeof(risk));
    risk.struct_size = (uint32_t)sizeof(risk);
    LCHECK(state, strategy_native_risk_state_v1(state->host, &risk) == PF_NATIVE_OK,
           "the live risk ledger was refused");
    state->risk_fills_today = risk.fills_today;
    state->risk_blocked = risk.blocked;
    LCHECK(state, risk.has_day != 0u, "a live risk ledger reported no day");
    LCHECK(state, risk.peak_equity > 0.0, "a live risk ledger reported no equity peak");
    return 0;
}

static void check_live_accessors(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext;
    pf_native_subscription_v1 series;
    pf_native_callbacks_v1 table;
    probe_state state;
    const pf_bar_t* bars;
    uint64_t driven = 0;
    uint64_t skipped = 0;
    double expected = 0.0;
    int n = 0;

    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = probe_on_bar;
    table.on_applied = probe_on_applied;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "live-accessor host create failed");
    if (!state.host) return;

    spec.initial_capital = PROBE_CAPITAL;

    memset(&series, 0, sizeof(series));
    series.struct_size = (uint32_t)sizeof(series);
    series.tf = "15";

    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_MARGIN | PF_NATIVE_SPEC_EXT_RISK
                     | PF_NATIVE_SPEC_EXT_SUBSCRIPTIONS | PF_NATIVE_SPEC_EXT_CALCULATION;
    /* Maintenance-only: no kernel opening requirement, so the host owns
     * admission and the leveraged probe position is legal. */
    ext.margin_initial_long = 0.0;
    ext.margin_initial_short = 0.0;
    ext.margin_has_maintenance_long = 1u;
    ext.margin_maintenance_long = PROBE_MAINTENANCE;
    ext.margin_has_maintenance_short = 1u;
    ext.margin_maintenance_short = PROBE_MAINTENANCE;
    /* Every field of a PRESENT block is read, so the multiple carries the
     * kernel's own 1.0. */
    ext.margin_call_multiple = 1.0;
    ext.risk_has_max_fills_per_day = 1u;
    ext.risk_max_fills_per_day = 1u;
    ext.risk_day_basis = 0u;  /* SessionDay */
    ext.risk_action = 0u;     /* BlockOpenings */
    ext.subscriptions = &series;
    ext.subscriptions_n = 1u;
    ext.calculation = 1u;     /* BarCloseAndFills */
    ext.max_recalculations_per_point = 4u;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext), PF_NATIVE_OK,
                 "the live-accessor extension was refused");

    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, NULL), PF_NATIVE_OK,
                 "the live-accessor run did not complete");
    CHECK_EQ_INT(state.failures, 0, "in-callback live-accessor rows failed");

    CHECK(state.present_partial_at_applied,
          "current_partial_bar answered nothing at an applied fill");
    CHECK(state.present_series_after_delivery,
          "a delivered 15m series answered no bar");
    CHECK(state.trail_unarmed_seen,
          "a trail before its arm did not report the zero projection");
    CHECK(state.trail_armed_seen, "an armed trail did not report activation");
    CHECK(state.trail_best > 0.0 && state.trail_level > 0.0,
          "an armed trail reported no best or level");
    /* The level rides exactly the declared offset behind the running best. */
    CHECK(fabs((state.trail_best - state.trail_level) - PROBE_TRAIL_OFFSET) < 1e-9,
          "the trail level is not the offset behind the best");

    /* equity(P) = capital + units * (P - avg); the level is where it meets
     * maintenance * units * P. Both are re-derived from what the run booked,
     * so this pins the accessor, not a hard-coded price. */
    CHECK(state.position_units == PROBE_UNITS, "the probe did not carry its units");
    expected = (PROBE_UNITS * state.position_avg - PROBE_CAPITAL)
             / (PROBE_UNITS * (1.0 - PROBE_MAINTENANCE));
    CHECK(state.liquidation_price > 0.0, "a carried long answered no liquidation price");
    CHECK(fabs(state.liquidation_price - expected) < 1e-9,
          "the liquidation price is not the maintenance solve of what was booked");

    expected = PROBE_CAPITAL + PROBE_UNITS * (state.marked_equity_mark - state.position_avg);
    CHECK(fabs(state.marked_equity_probe - expected) < 1e-9,
          "marked equity is not the capital plus the open profit at the mark");

    /* One fill was budgeted and one was taken, so the ledger is at its cap
     * and openings are blocked for the rest of the risk day. */
    CHECK_EQ_INT((int)state.risk_fills_today, 1, "the risk ledger miscounted the fills");
    CHECK_EQ_INT((int)state.risk_blocked, 1, "the fills-per-day cap did not block");

    /* BarCloseAndFills adds one calculation at the applied cursor. */
    CHECK_EQ_INT(strategy_native_recalculations_v1(state.host, &driven, &skipped),
                 PF_NATIVE_OK, "live recalculation counters refused");
    CHECK(driven >= 1u, "BarCloseAndFills drove no recalculation");
    strategy_native_host_free(state.host);
}

/* ── cancel_where and the begin-time subscription declaration ───── */

typedef struct command_state {
    pf_strategy_t host;
    int           calculations;
    int           failures;
    int           cancelled_fade;
    int           cancelled_unmatched;
    int           cancelled_blank;
    int           working_after_fade;
    int           working_after_blank;
    int           declared_in_begin;
    int           declared_refused_in_bar;
    int           declared_refused_finer;
    int           series_after_declaration;
} command_state;

static int resting_limit(command_state* state, const char* label, const char* comment,
                         double price) {
    pf_native_request_v1 request = blank_request();
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = 1.0;
    request.trigger = PF_NATIVE_TRIGGER_LIMIT;
    request.p1 = price;
    request.label = label;
    request.comment = comment;
    return strategy_native_submit_v1(state->host, &request, NULL, NULL);
}

static int command_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    command_state* state = (command_state*)user;
    pf_native_subscription_v1 row;
    (void)at;
    ++state->calculations;

    if (state->calculations == 2) {
        /* Three resting buys far below the feed: they never match, so the
         * only thing that takes them off the book is a cancellation. */
        LCHECK(state, resting_limit(state, "fade-a", "fade", bar->low - 40.0) == PF_NATIVE_OK,
               "fade-a refused");
        LCHECK(state, resting_limit(state, "fade-b", "fade", bar->low - 41.0) == PF_NATIVE_OK,
               "fade-b refused");
        LCHECK(state, resting_limit(state, "hold-a", "hold", bar->low - 42.0) == PF_NATIVE_OK,
               "hold-a refused");
        /* One with no comment at all, to pin what NULL means. */
        LCHECK(state, resting_limit(state, "bare-a", NULL, bar->low - 43.0) == PF_NATIVE_OK,
               "bare-a refused");
        LCHECK(state, strategy_native_working_len_v1(state->host) == 4,
               "the four resting requests are not all working");

        /* A comment no live request carries cancels nothing and is not an
         * error. */
        state->cancelled_unmatched = strategy_native_cancel_where_v1(
            state->host, "no-such-comment", PF_NATIVE_FIELD_COMMENT);
        /* The two that share the comment leave; the other two stay. */
        state->cancelled_fade =
            strategy_native_cancel_where_v1(state->host, "fade", PF_NATIVE_FIELD_COMMENT);
        state->working_after_fade = strategy_native_working_len_v1(state->host);
        /* "" is the text a comment-less request carries: it takes that one and
         * leaves "hold" alone. */
        state->cancelled_blank =
            strategy_native_cancel_where_v1(state->host, "", PF_NATIVE_FIELD_COMMENT);
        state->working_after_blank = strategy_native_working_len_v1(state->host);
        return 0;
    }
    if (state->calculations == 3) {
        /* Legal only inside on_run_begin. */
        memset(&row, 0, sizeof(row));
        row.struct_size = (uint32_t)sizeof(row);
        row.tf = "15";
        state->declared_refused_in_bar =
            strategy_native_declare_subscriptions_v1(state->host, &row, 1);
        return 0;
    }
    if (state->calculations == 20) {
        pf_bar_t series;
        memset(&series, 0, sizeof(series));
        state->series_after_declaration =
            (strategy_native_series_bar_v1(state->host, 0u, &series) == PF_NATIVE_OK
             && series.high >= series.low) ? 1 : 0;
    }
    return 0;
}

static int command_on_run_begin(void* user) {
    command_state* state = (command_state*)user;
    pf_native_subscription_v1 row;

    /* A series strictly finer than the input is a different contract: the
     * same validation configure applies, so the kernel refuses and stages
     * nothing. */
    memset(&row, 0, sizeof(row));
    row.struct_size = (uint32_t)sizeof(row);
    row.tf = "1";
    state->declared_refused_finer =
        strategy_native_declare_subscriptions_v1(state->host, &row, 1);

    memset(&row, 0, sizeof(row));
    row.struct_size = (uint32_t)sizeof(row);
    row.tf = "15";
    state->declared_in_begin = strategy_native_declare_subscriptions_v1(state->host, &row, 1);
    return 0;
}

static void check_command_spellings(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    pf_native_subscription_v1 row;
    command_state state;
    const pf_bar_t* bars;
    int n = 0;

    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = command_on_bar;
    table.on_run_begin = command_on_run_begin;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "command host create failed");
    if (!state.host) return;

    CHECK_EQ_INT(strategy_native_cancel_where_v1(NULL, "x", PF_NATIVE_FIELD_COMMENT),
                 PF_NATIVE_E_HANDLE, "cancel_where accepted a NULL handle");
    CHECK_EQ_INT(strategy_native_declare_subscriptions_v1(NULL, NULL, 0), PF_NATIVE_E_HANDLE,
                 "declare_subscriptions accepted a NULL handle");
    CHECK_EQ_INT(strategy_native_declare_subscriptions_v1(state.host, NULL, 2),
                 PF_NATIVE_E_ARGUMENT, "declare_subscriptions accepted a NULL row array");
    CHECK_EQ_INT(strategy_native_declare_subscriptions_v1(state.host, NULL, -1),
                 PF_NATIVE_E_ARGUMENT, "declare_subscriptions accepted a negative count");
    memset(&row, 0, sizeof(row));
    row.struct_size = (uint32_t)sizeof(row) - 4u;
    row.tf = "15";
    CHECK_EQ_INT(strategy_native_declare_subscriptions_v1(state.host, &row, 1),
                 PF_NATIVE_E_STRUCT, "declare_subscriptions accepted a mis-sized row");
    memset(&row, 0, sizeof(row));
    row.struct_size = (uint32_t)sizeof(row);
    row.tf = "15";
    row.lookahead = 2u;
    CHECK_EQ_INT(strategy_native_declare_subscriptions_v1(state.host, &row, 1),
                 PF_NATIVE_E_TAG, "declare_subscriptions accepted an unknown lookahead");

    /* Outside on_run_begin the kernel refuses; before a run there is no
     * callback at all. */
    memset(&row, 0, sizeof(row));
    row.struct_size = (uint32_t)sizeof(row);
    row.tf = "15";
    CHECK_EQ_INT(strategy_native_declare_subscriptions_v1(state.host, &row, 1),
                 PF_NATIVE_E_STATE, "declare_subscriptions was legal before the run");

    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0, "command configure");
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, NULL), PF_NATIVE_OK,
                 "the command run did not complete");
    CHECK_EQ_INT(state.failures, 0, "in-callback command rows failed");

    CHECK_EQ_INT(state.cancelled_unmatched, 0, "cancel_where cancelled an unmatched comment");
    CHECK_EQ_INT(state.cancelled_fade, 2, "cancel_where did not cancel both fades");
    CHECK_EQ_INT(state.working_after_fade, 2, "cancel_where took the wrong requests");
    CHECK_EQ_INT(state.cancelled_blank, 1,
                 "the empty comment did not cancel exactly the comment-less request");
    CHECK_EQ_INT(state.working_after_blank, 1, "the empty comment cancelled too much");

    /* The spec staged no subscription; the run's series came from the
     * begin-time declaration alone. */
    CHECK_EQ_INT(state.declared_in_begin, PF_NATIVE_OK,
                 "the begin-time subscription declaration was refused");
    CHECK_EQ_INT(state.declared_refused_finer, PF_NATIVE_E_STATE,
                 "a finer-than-input series was staged");
    CHECK_EQ_INT(state.declared_refused_in_bar, PF_NATIVE_E_STATE,
                 "declare_subscriptions was legal outside on_run_begin");
    CHECK(state.series_after_declaration,
          "the declared series delivered no bucket");
    strategy_native_host_free(state.host);
}

/* ── The additive hook tail ──────────────────────────────────────
 *
 * Six slots past PF_NATIVE_CALLBACKS_V1_BASE_SIZE: two observation hooks and
 * the four answering hooks, whose return value selects whose answer the
 * kernel uses rather than reporting success. */

typedef struct hook_state {
    pf_strategy_t host;
    int      calculations;
    int      failures;
    int      bar_calls;
    int      recalc_bar_close;
    int      recalc_order_fill;
    int      recalc_cause_null_at_close;
    double   recalc_cause_price;
    double   applied_price;
    int      forced;
    int      excursion_calls;
    int      excursion_facts_ok;
    double   excursion_entry_commission;
    uint32_t excursion_struct_size;
} hook_state;

/* --- the recalculation hook --- */

static int hook_on_bar_never(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    hook_state* state = (hook_state*)user;
    (void)bar;
    (void)at;
    ++state->bar_calls;
    return 0;
}

static int hook_on_applied_price(void* user, const pf_native_applied_v1* applied,
                                 const pf_native_decision_v1* at) {
    hook_state* state = (hook_state*)user;
    (void)at;
    if (state->applied_price == 0.0) state->applied_price = applied->resolved_price;
    return 0;
}

static int hook_on_recalculate(void* user, const pf_bar_t* bar,
                               const pf_native_decision_v1* at, uint32_t reason,
                               const pf_native_applied_v1* cause) {
    hook_state* state = (hook_state*)user;
    pf_native_request_v1 request;
    (void)bar;
    (void)at;
    if (reason == PF_NATIVE_CALC_BAR_CLOSE) {
        ++state->recalc_bar_close;
        if (cause == NULL) ++state->recalc_cause_null_at_close;
        ++state->calculations;
        if (state->calculations == 4) {
            request = blank_request();
            request.intent = PF_NATIVE_INTENT_TRANSACT;
            request.intent_value = 1.0;
            request.label = "recalc-entry";
            LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL)
                              == PF_NATIVE_OK, "the recalculation entry was refused");
        }
    } else if (reason == PF_NATIVE_CALC_ORDER_FILL) {
        ++state->recalc_order_fill;
        if (cause != NULL && state->recalc_cause_price == 0.0) {
            state->recalc_cause_price = cause->resolved_price;
        }
    }
    return 0;
}

static void check_recalculation_hook(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext;
    pf_native_callbacks_v1 table;
    hook_state state;
    const pf_bar_t* bars;
    int n = 0;

    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = hook_on_bar_never;
    table.on_recalculate = hook_on_recalculate;
    table.on_applied = hook_on_applied_price;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "recalculation host create failed");
    if (!state.host) return;

    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_CALCULATION;
    ext.calculation = 1u;   /* BarCloseAndFills */
    ext.max_recalculations_per_point = 4u;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext), PF_NATIVE_OK,
                 "the recalculation extension was refused");
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, NULL), PF_NATIVE_OK,
                 "the recalculation run did not complete");
    CHECK_EQ_INT(state.failures, 0, "in-callback recalculation rows failed");

    /* Installing on_recalculate REPLACES on_bar, exactly as overriding
     * on_native_recalculate replaces the C++ default forwarding. */
    CHECK_EQ_INT(state.bar_calls, 0, "on_bar still fired beside on_recalculate");
    CHECK_EQ_INT(state.recalc_bar_close, n,
                 "the close calculation did not reach on_recalculate once per bar");
    CHECK_EQ_INT(state.recalc_cause_null_at_close, n,
                 "a BAR_CLOSE recalculation carried a cause");
    CHECK(state.recalc_order_fill >= 1, "BarCloseAndFills drove no ORDER_FILL recalculation");
    CHECK(state.applied_price > 0.0, "the entry never applied");
    CHECK(state.recalc_cause_price == state.applied_price,
          "the ORDER_FILL cause is not the applied execution it is about");
    strategy_native_host_free(state.host);
}

/* --- the excursion hook --- */

#define HOOK_FAVORABLE 7.5
#define HOOK_ADVERSE   2.5

static int excursion_on_lot(void* user, const pf_native_lot_excursion_v1* facts,
                            double* favorable, double* adverse) {
    hook_state* state = (hook_state*)user;
    ++state->excursion_calls;
    if (facts->struct_size == (uint32_t)sizeof(*facts)
        && facts->version == PF_NATIVE_API_VERSION
        && facts->is_long == 1u && facts->lot_qty == 1.0 && facts->closed_qty == 1.0
        && facts->entry_price > 0.0 && facts->fill_price > 0.0
        && facts->entry_incarnation != 0u && facts->entry_bar_index >= 0
        && facts->exit_bar_index > facts->entry_bar_index) {
        state->excursion_facts_ok = 1;
    }
    state->excursion_entry_commission = facts->entry_commission;
    state->excursion_struct_size = facts->struct_size;
    if (state->forced) return PF_NATIVE_ANSWER_DEFAULT;
    *favorable = HOOK_FAVORABLE;
    *adverse = HOOK_ADVERSE;
    return PF_NATIVE_ANSWER_PROVIDED;
}

static int excursion_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    hook_state* state = (hook_state*)user;
    pf_native_request_v1 request;
    (void)bar;
    (void)at;
    ++state->calculations;
    if (state->calculations == PROBE_ENTRY_BAR) {
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = 1.0;
        request.label = "excursion-entry";
        LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL)
                          == PF_NATIVE_OK, "the excursion entry was refused");
    } else if (state->calculations == PROBE_READ_BAR) {
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_FLATTEN;
        request.label = "excursion-exit";
        LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL)
                          == PF_NATIVE_OK, "the excursion exit was refused");
    }
    return 0;
}

/* `table_size` is the callback-table length the caller publishes: the
 * current sizeof, or an earlier layout that still installs the hook. */
static void run_excursion_sized(int decline, uint32_t table_size, hook_state* state,
                                pf_report_t* report) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    const pf_bar_t* bars;
    int n = 0;

    memset(state, 0, sizeof(*state));
    state->forced = decline;   /* reused as "answer DEFAULT" */
    spec.fee_kind = PF_NATIVE_FEE_CASH_PER_EXECUTION;
    spec.fee_value = 1.0;
    table = blank_callbacks(state);
    table.struct_size = table_size;
    table.on_bar = excursion_on_bar;
    table.on_lot_excursion = excursion_on_lot;
    state->host = strategy_native_host_create_v1(&table);
    CHECK(state->host != NULL, "excursion host create failed");
    if (!state->host) return;
    CHECK_EQ_INT(strategy_configure_native_v1(state->host, &spec), 0, "excursion configure");
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state->host, bars, n, report), PF_NATIVE_OK,
                 "the excursion run did not complete");
    CHECK_EQ_INT(state->failures, 0, "in-callback excursion rows failed");
}

static void run_excursion(int decline, hook_state* state, pf_report_t* report) {
    run_excursion_sized(decline, (uint32_t)sizeof(pf_native_callbacks_v1), state, report);
}

static void check_excursion_hook(void) {
    hook_state state;
    pf_report_t report;
    int answered_runup = 0;
    int answered_drawdown = 0;
    int declined_zero = 0;
    int i;

    /* Installing the hook IS owns_lot_excursions(): the closing row takes
     * both magnitudes from it. */
    memset(&report, 0, sizeof(report));
    run_excursion(0, &state, &report);
    if (!state.host) return;
    /* The kernel consults the hook per closing evaluation, not per closed
     * row, so the count is a floor: what is pinned is that it was consulted
     * and that the row kept the answer. */
    CHECK(state.excursion_calls >= 1, "the excursion hook was never consulted");
    CHECK(state.excursion_facts_ok, "the excursion facts did not describe the closing lot");
    CHECK(fabs(state.excursion_entry_commission - 1.0) < 1e-12,
          "the C excursion facts did not carry the entry commission");
    CHECK(report.trades_len == 1, "the excursion run booked another number of trades");
    for (i = 0; i < report.trades_len; ++i) {
        if (report.trades[i].max_runup == HOOK_FAVORABLE) ++answered_runup;
        if (report.trades[i].max_drawdown == HOOK_ADVERSE) ++answered_drawdown;
    }
    CHECK_EQ_INT(answered_runup, report.trades_len, "the closing row kept another run-up");
    CHECK_EQ_INT(answered_drawdown, report.trades_len,
                 "the closing row kept another drawdown");
    strategy_native_report_free_v1(&report);
    strategy_native_host_free(state.host);

    /* Ownership is declared for the whole run, so a lot the hook declines
     * gets zero magnitudes: the consumer has stopped sampling. On this rising
     * feed an unowned run would have booked a nonzero run-up. */
    memset(&report, 0, sizeof(report));
    run_excursion(1, &state, &report);
    if (!state.host) return;
    CHECK(report.trades_len == 1, "the declining excursion run booked another trade count");
    for (i = 0; i < report.trades_len; ++i) {
        if (report.trades[i].max_runup == 0.0 && report.trades[i].max_drawdown == 0.0) {
            ++declined_zero;
        }
    }
    CHECK_EQ_INT(declined_zero, report.trades_len,
                 "a declined lot did not take the kernel's zero magnitudes");
    strategy_native_report_free_v1(&report);
    strategy_native_host_free(state.host);

    /* A table published at the F4 policy layout predates the fee tail: its
     * hook still answers, and it is handed the first published length of the
     * facts, with no entry commission behind it. */
    memset(&report, 0, sizeof(report));
    run_excursion_sized(0, PF_NATIVE_CALLBACKS_V1_POLICY_SIZE, &state, &report);
    if (!state.host) return;
    CHECK(state.excursion_calls >= 1, "the policy-layout excursion hook was never consulted");
    CHECK_EQ_INT(state.excursion_struct_size, PF_NATIVE_LOT_EXCURSION_V1_BASE_SIZE,
                 "a policy-layout table was not handed the base facts length");
    CHECK(state.excursion_entry_commission == 0.0,
          "a policy-layout table was handed the entry-commission tail");
    CHECK(report.trades_len == 1 && report.trades[0].max_runup == HOOK_FAVORABLE
              && report.trades[0].max_drawdown == HOOK_ADVERSE,
          "the policy-layout hook's answer was not kept");
    strategy_native_report_free_v1(&report);
    strategy_native_host_free(state.host);
}

/* --- the entry-bar mask, declared from C ---
 *
 * strategy_native_declare_opened_lot_entry_bar_mask_v1 is the C spelling of
 * BacktestEngine::declare_opened_lot_entry_bar_mask: the owner of a lot's
 * excursion says where the lot's opening fill sat on its entry bar, and the
 * kernel derives which end of that bar the path had already reached. The
 * numbers are those of the C++ witness of the same seam,
 * tests/test_e6_entry_bar_mask_declaration.cpp: two units entered at the
 * close of a high-first bar (O 100 H 101 L 90 C 95: the path is O->H->L->C
 * and the fill at 95 is reached after the high, before the low) and at the
 * close of a low-first one (O 100 H 110 L 99 C 105: O->L->H->C), here as the
 * two lots of ONE run, and an owner whose magnitudes skip the masked end of
 * each lot's entry bar. Every row of that witness is one lot below, and so
 * are its forced-order rows (R5 lane E15): a run that declares
 * pf_native_run_spec_ext_v1::path_order walks both bars in that order, and
 * the masks are derived from that same walk. */

#define MASK_BARS    6
#define MASK_QTY     2.0
#define MASK_NOTHING (-1)
/* 1-based calculations: lot A enters at the close of bar 1, lot B at the
 * close of bar 2, and both are flattened at the close of bar 4. */
#define MASK_ENTRY_A 2
#define MASK_ENTRY_B 3
#define MASK_EXIT    5

static pf_bar_t mask_bars[MASK_BARS];

static void mask_fill(void) {
    static const double ohlc[MASK_BARS][4] = {
        {100.0, 100.0, 100.0, 100.0},
        {100.0, 101.0, 90.0, 95.0},   /* high-first: |H - O| = 1 < |O - L| = 10 */
        {100.0, 110.0, 99.0, 105.0},  /* low-first: |H - O| = 10, |O - L| = 1 */
        {105.0, 105.0, 105.0, 105.0},
        {105.0, 105.0, 105.0, 105.0},
        {105.0, 105.0, 105.0, 105.0},
    };
    int i;
    for (i = 0; i < MASK_BARS; ++i) {
        mask_bars[i].open = ohlc[i][0];
        mask_bars[i].high = ohlc[i][1];
        mask_bars[i].low = ohlc[i][2];
        mask_bars[i].close = ohlc[i][3];
        mask_bars[i].volume = 5.0;
        mask_bars[i].timestamp = (int64_t)i * 300000;
    }
}

/* What the host declares for lot A (high-first bar) and lot B (low-first
 * bar), and what each lot's closing facts and closed row must then carry. */
typedef struct mask_case {
    const char* tag;
    int         declare[2];        /* MASK_NOTHING or a pf_native_opened_lot_fill_point_e */
    int         other_incarnation; /* declare for an incarnation that opened no lot */
    int         want_high_masked[2];
    int         want_low_masked[2];
    double      want_favorable[2];
    double      want_adverse[2];
    uint32_t    path_order;        /* pf_native_path_order_e; AUTO keeps the plain spec */
} mask_case;

typedef struct mask_lot {
    uint64_t incarnation;
    double   bar_high;     /* the owner's own record of the entry bar */
    double   bar_low;
    int      facts;        /* closing facts the owner received */
    int      high_masked;
    int      low_masked;
    double   entry_price;
    double   closed_qty;
} mask_lot;

typedef struct mask_state {
    pf_strategy_t    host;
    const mask_case* spec;
    pf_bar_t         current;   /* the bar under calculation: a close fill's entry bar */
    int              calculations;
    int              opened;
    int              failures;
    int              hook_calls;
    int              late_refusals;
    mask_lot         lot[2];
} mask_state;

static int mask_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    mask_state* state = (mask_state*)user;
    pf_native_request_v1 request;
    (void)at;
    ++state->calculations;
    state->current = *bar;
    /* Commands are legal here; the declaration is legal inside on_applied
     * alone. The target is a live lot once one exists, so a refusal that
     * leaked would also move that lot's mask. */
    LCHECK(state, strategy_native_declare_opened_lot_entry_bar_mask_v1(
                      state->host, state->opened > 0 ? state->lot[0].incarnation : 1u, bar,
                      PF_NATIVE_OPENED_LOT_FILL_POINT_AFTER_PATH) == PF_NATIVE_E_STATE,
           "a declaration from on_bar was not refused");
    if (state->calculations != MASK_ENTRY_A && state->calculations != MASK_ENTRY_B
        && state->calculations != MASK_EXIT) {
        return 0;
    }
    request = blank_request();
    if (state->calculations == MASK_EXIT) {
        request.intent = PF_NATIVE_INTENT_FLATTEN;
        request.label = "mask-exit";
    } else {
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = MASK_QTY;
        request.label = state->calculations == MASK_ENTRY_A ? "mask-a" : "mask-b";
    }
    LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL) == PF_NATIVE_OK,
           "a mask-run command was refused");
    return 0;
}

static int mask_on_applied(void* user, const pf_native_applied_v1* applied,
                           const pf_native_decision_v1* at) {
    mask_state* state = (mask_state*)user;
    mask_lot* lot;
    int point;
    (void)at;
    if (applied->opened_lot_incarnation == 0u) return 0;   /* the flatten opens nothing */
    if (state->opened >= 2) {
        LCHECK(state, 0, "the mask run opened a third lot");
        return 0;
    }
    point = state->spec->declare[state->opened];
    lot = &state->lot[state->opened++];
    lot->incarnation = applied->opened_lot_incarnation;
    lot->bar_high = state->current.high;
    lot->bar_low = state->current.low;
    /* The documented refusals, here where the call is legal: each changes
     * nothing, which the "nothing" case's clear masks then show. */
    LCHECK(state, strategy_native_declare_opened_lot_entry_bar_mask_v1(
                      state->host, lot->incarnation, NULL,
                      PF_NATIVE_OPENED_LOT_FILL_POINT_AFTER_PATH) == PF_NATIVE_E_ARGUMENT,
           "a NULL entry bar was not refused");
    LCHECK(state, strategy_native_declare_opened_lot_entry_bar_mask_v1(
                      state->host, lot->incarnation, &state->current, 2u) == PF_NATIVE_E_TAG,
           "a fill point outside the enumeration was not refused");
    LCHECK(state, strategy_native_declare_opened_lot_entry_bar_mask_v1(
                      NULL, lot->incarnation, &state->current,
                      PF_NATIVE_OPENED_LOT_FILL_POINT_AFTER_PATH) == PF_NATIVE_E_HANDLE,
           "a NULL handle was not refused");
    if (point == MASK_NOTHING) return 0;
    LCHECK(state, strategy_native_declare_opened_lot_entry_bar_mask_v1(
                      state->host,
                      state->spec->other_incarnation ? lot->incarnation + 1000u
                                                     : lot->incarnation,
                      &state->current, (uint32_t)point) == PF_NATIVE_OK,
           "a declaration from on_applied was refused");
    return 0;
}

static int mask_on_lot(void* user, const pf_native_lot_excursion_v1* facts,
                       double* favorable, double* adverse) {
    mask_state* state = (mask_state*)user;
    mask_lot* lot = NULL;
    double high;
    double low;
    int i;
    ++state->hook_calls;
    /* Too late to declare here: these facts already carry the mask. */
    if (strategy_native_declare_opened_lot_entry_bar_mask_v1(
            state->host, facts->entry_incarnation, &state->current,
            PF_NATIVE_OPENED_LOT_FILL_POINT_AFTER_PATH) == PF_NATIVE_E_STATE) {
        ++state->late_refusals;
    }
    for (i = 0; i < state->opened; ++i) {
        if (state->lot[i].incarnation == facts->entry_incarnation) lot = &state->lot[i];
    }
    if (!lot) {
        LCHECK(state, 0, "the owner was handed a lot it never opened");
        return PF_NATIVE_ANSWER_DEFAULT;
    }
    LCHECK(state, lot->facts == 0 || (lot->high_masked == facts->entry_bar_high_masked
                                      && lot->low_masked == facts->entry_bar_low_masked),
           "one lot's closing facts carried two different masks");
    ++lot->facts;
    lot->high_masked = facts->entry_bar_high_masked;
    lot->low_masked = facts->entry_bar_low_masked;
    lot->entry_price = facts->entry_price;
    lot->closed_qty = facts->closed_qty;
    /* The C++ witness's owner: a masked end of the entry bar is not the
     * lot's, so it counts from the entry price. */
    high = facts->entry_bar_high_masked ? facts->entry_price : lot->bar_high;
    low = facts->entry_bar_low_masked ? facts->entry_price : lot->bar_low;
    *favorable = (high - facts->entry_price) * facts->closed_qty;
    *adverse = (facts->entry_price - low) * facts->closed_qty;
    return PF_NATIVE_ANSWER_PROVIDED;
}

static void run_mask_case(const mask_case* mc, mask_state* state, pf_report_t* report) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext;
    pf_native_callbacks_v1 table;

    memset(state, 0, sizeof(*state));
    state->spec = mc;
    table = blank_callbacks(state);
    table.on_bar = mask_on_bar;
    table.on_applied = mask_on_applied;
    table.on_lot_excursion = mask_on_lot;
    state->host = strategy_native_host_create_v1(&table);
    CHECK(state->host != NULL, "mask host create failed");
    if (!state->host) return;
    spec.session_key = "native-c-api-entry-bar-mask";
    spec.close_execution = 1;   /* AfterCalculation: each entry fills at its own bar's close */
    if (mc->path_order == PF_NATIVE_PATH_ORDER_AUTO) {
        CHECK_EQ_INT(strategy_configure_native_v1(state->host, &spec), 0, "mask configure");
    } else {
        /* The run's leg order is declared once, in the feed-policy block; its
         * three other fields keep the kernel's defaults. */
        memset(&ext, 0, sizeof(ext));
        ext.struct_size = (uint32_t)sizeof(ext);
        ext.version = PF_NATIVE_API_VERSION;
        ext.present_mask = PF_NATIVE_SPEC_EXT_FEED_POLICY;
        ext.slot_label_policy = PF_NATIVE_SLOT_LABEL_CANONICAL;
        ext.feed_tolerance = PF_NATIVE_FEED_TOLERANCE_NONE;
        ext.path_order = mc->path_order;
        ext.abort_reporting = PF_NATIVE_ABORT_ERROR;
        CHECK_EQ_INT(strategy_configure_native_ext_v1(state->host, &spec, &ext), PF_NATIVE_OK,
                     "forced-order mask configure");
    }
    CHECK_EQ_INT(strategy_native_declare_opened_lot_entry_bar_mask_v1(
                     state->host, 1u, &mask_bars[1], PF_NATIVE_OPENED_LOT_FILL_POINT_ON_PATH),
                 PF_NATIVE_E_STATE, "a declaration before the run was not refused");
    CHECK_EQ_INT(strategy_native_run_v1(state->host, mask_bars, MASK_BARS, report), PF_NATIVE_OK,
                 "the mask run did not complete");
    CHECK_EQ_INT(state->failures, 0, "in-callback mask rows failed");
}

static void check_entry_bar_mask_declaration(void) {
    /* Lot A: (101 - 95) and (95 - 90) per unit of its whole entry bar; lot
     * B: (110 - 105) and (105 - 99). A masked end counts zero. */
    static const mask_case cases[] = {
        {"nothing", {MASK_NOTHING, MASK_NOTHING}, 0, {0, 0}, {0, 0},
         {(101.0 - 95.0) * MASK_QTY, (110.0 - 105.0) * MASK_QTY},
         {(95.0 - 90.0) * MASK_QTY, (105.0 - 99.0) * MASK_QTY}},
        {"onpath-high-first, afterpath-low-first",
         {PF_NATIVE_OPENED_LOT_FILL_POINT_ON_PATH, PF_NATIVE_OPENED_LOT_FILL_POINT_AFTER_PATH}, 0,
         {1, 1}, {0, 1}, {0.0, 0.0}, {(95.0 - 90.0) * MASK_QTY, 0.0}},
        {"afterpath-high-first, onpath-low-first",
         {PF_NATIVE_OPENED_LOT_FILL_POINT_AFTER_PATH, PF_NATIVE_OPENED_LOT_FILL_POINT_ON_PATH}, 0,
         {1, 0}, {1, 1}, {0.0, (110.0 - 105.0) * MASK_QTY}, {0.0, 0.0}},
        {"other-incarnation",
         {PF_NATIVE_OPENED_LOT_FILL_POINT_AFTER_PATH, PF_NATIVE_OPENED_LOT_FILL_POINT_AFTER_PATH},
         1, {0, 0}, {0, 0},
         {(101.0 - 95.0) * MASK_QTY, (110.0 - 105.0) * MASK_QTY},
         {(95.0 - 90.0) * MASK_QTY, (105.0 - 99.0) * MASK_QTY}},
        /* Forced HIGH_FIRST: lot A's bar keeps its own answer (the high), lot
         * B's path is O->H->L->C, so its fill at 105 is touched on the O->H
         * leg before either end and masks nothing. */
        {"forced-high-first, onpath both",
         {PF_NATIVE_OPENED_LOT_FILL_POINT_ON_PATH, PF_NATIVE_OPENED_LOT_FILL_POINT_ON_PATH}, 0,
         {1, 0}, {0, 0}, {0.0, (110.0 - 105.0) * MASK_QTY},
         {(95.0 - 90.0) * MASK_QTY, (105.0 - 99.0) * MASK_QTY}, PF_NATIVE_PATH_ORDER_HIGH_FIRST},
        {"forced-high-first, afterpath-high-first, onpath-low-first",
         {PF_NATIVE_OPENED_LOT_FILL_POINT_AFTER_PATH, PF_NATIVE_OPENED_LOT_FILL_POINT_ON_PATH}, 0,
         {1, 0}, {1, 0}, {0.0, (110.0 - 105.0) * MASK_QTY},
         {0.0, (105.0 - 99.0) * MASK_QTY}, PF_NATIVE_PATH_ORDER_HIGH_FIRST},
        /* Forced LOW_FIRST: lot A's path is O->L->H->C, so its fill at 95 is
         * touched on the O->L leg before either end; lot B keeps its own
         * answer (the low). */
        {"forced-low-first, onpath both",
         {PF_NATIVE_OPENED_LOT_FILL_POINT_ON_PATH, PF_NATIVE_OPENED_LOT_FILL_POINT_ON_PATH}, 0,
         {0, 0}, {0, 1}, {(101.0 - 95.0) * MASK_QTY, (110.0 - 105.0) * MASK_QTY},
         {(95.0 - 90.0) * MASK_QTY, 0.0}, PF_NATIVE_PATH_ORDER_LOW_FIRST},
        {"forced-low-first, onpath-high-first, afterpath-low-first",
         {PF_NATIVE_OPENED_LOT_FILL_POINT_ON_PATH, PF_NATIVE_OPENED_LOT_FILL_POINT_AFTER_PATH}, 0,
         {0, 1}, {0, 1}, {(101.0 - 95.0) * MASK_QTY, 0.0},
         {(95.0 - 90.0) * MASK_QTY, 0.0}, PF_NATIVE_PATH_ORDER_LOW_FIRST},
    };
    static const double entry[2] = {95.0, 105.0};
    size_t c;

    mask_fill();
    for (c = 0; c < sizeof(cases) / sizeof(cases[0]); ++c) {
        const mask_case* mc = &cases[c];
        const int before = failures;
        mask_state state;
        pf_report_t report;
        int i;
        int row;

        memset(&report, 0, sizeof(report));
        run_mask_case(mc, &state, &report);
        if (!state.host) continue;
        CHECK_EQ_INT(state.opened, 2, "the mask run opened another number of lots");
        CHECK_EQ_INT(report.trades_len, 2, "the mask run booked another number of rows");
        CHECK(state.hook_calls >= 2, "the owner was not handed both lots");
        CHECK_EQ_INT(state.late_refusals, state.hook_calls,
                     "a declaration from the excursion hook was not refused");
        for (i = 0; i < 2; ++i) {
            const mask_lot* lot = &state.lot[i];
            int matched = 0;
            CHECK(lot->facts >= 1, "a lot closed without its owner's facts");
            CHECK(lot->entry_price == entry[i], "a lot's facts carried another entry price");
            CHECK(lot->closed_qty == MASK_QTY, "a lot's facts closed another quantity");
            CHECK_EQ_INT(lot->high_masked, mc->want_high_masked[i],
                         "a lot's facts carried another entry-bar high mask");
            CHECK_EQ_INT(lot->low_masked, mc->want_low_masked[i],
                         "a lot's facts carried another entry-bar low mask");
            for (row = 0; row < report.trades_len; ++row) {
                if (report.trades[row].entry_price != entry[i]) continue;
                ++matched;
                CHECK_EQ_INT(report.trades[row].is_long, 1, "a mask row closed another side");
                CHECK(report.trades[row].qty == MASK_QTY, "a mask row closed another quantity");
                CHECK(fabs(report.trades[row].max_runup - mc->want_favorable[i]) < 1e-9,
                      "a mask row kept another run-up");
                CHECK(fabs(report.trades[row].max_drawdown - mc->want_adverse[i]) < 1e-9,
                      "a mask row kept another drawdown");
            }
            CHECK_EQ_INT(matched, 1, "a lot has no closed row of its own");
        }
        /* Outside every callback, after the run, it is refused as well. */
        CHECK_EQ_INT(strategy_native_declare_opened_lot_entry_bar_mask_v1(
                         state.host, state.lot[0].incarnation, &mask_bars[1],
                         PF_NATIVE_OPENED_LOT_FILL_POINT_AFTER_PATH),
                     PF_NATIVE_E_STATE, "a declaration after the run was not refused");
        if (failures != before) fprintf(stderr, "  in the entry-bar mask case \"%s\"\n", mc->tag);
        strategy_native_report_free_v1(&report);
        strategy_native_host_free(state.host);
    }
}

static void check_callback_tail_layouts(void) {
    pf_native_callbacks_v1 table;
    pf_strategy_t host;

    /* The base layout the lane first shipped is still accepted, and its
     * six-hook tail is simply absent. */
    memset(&table, 0, sizeof(table));
    table.struct_size = PF_NATIVE_CALLBACKS_V1_BASE_SIZE;
    table.version = PF_NATIVE_API_VERSION;
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "a base-layout callback table was refused");
    strategy_native_host_free(host);

    CHECK(PF_NATIVE_CALLBACKS_V1_BASE_SIZE < (uint32_t)sizeof(pf_native_callbacks_v1),
          "the callback tail is not past the base layout");

    /* The ABI 8 policy layout can omit the lot-facts marker. */
    CHECK(PF_NATIVE_CALLBACKS_V1_POLICY_SIZE < (uint32_t)sizeof(pf_native_callbacks_v1),
          "the lot-facts layout marker is not an additive tail");
    memset(&table, 0, sizeof(table));
    table.struct_size = PF_NATIVE_CALLBACKS_V1_POLICY_SIZE;
    table.version = PF_NATIVE_API_VERSION;
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "the policy-layout callback table was refused");
    strategy_native_host_free(host);

    /* Any other length is a caller this runtime cannot read. */
    memset(&table, 0, sizeof(table));
    table.struct_size = PF_NATIVE_CALLBACKS_V1_BASE_SIZE + 4u;
    table.version = PF_NATIVE_API_VERSION;
    CHECK(strategy_native_host_create_v1(&table) == NULL,
          "a third callback-table length was accepted");
}

/* ── The two additive spec / request tails ───────────────────────
 *
 * pf_native_request_v1 gains L3b's sizing detail and pf_native_run_spec_ext_v1
 * gains the intrabar path, the four feed-shape policies and the margin
 * model's remaining knobs. Both are third published layouts. */

/* A falling feed, so a resting limit fills at a price the signal is not. */
#define FALL_BARS 24
static pf_bar_t fall_bars[FALL_BARS];
static int fall_ready = 0;

static const pf_bar_t* falling_feed(int* n) {
    if (!fall_ready) {
        int i;
        for (i = 0; i < FALL_BARS; ++i) {
            const double open = 200.0 - (double)i;
            fall_bars[i].open = open;
            fall_bars[i].high = open + 1.0;
            fall_bars[i].low = open - 2.0;
            fall_bars[i].close = open - 1.0;
            fall_bars[i].volume = 5.0;
            fall_bars[i].timestamp = (int64_t)i * 300000;
        }
        fall_ready = 1;
    }
    if (n) *n = FALL_BARS;
    return fall_bars;
}

#define SIZED_CASH        900.0
#define SIZED_SUBMIT_BAR  4
#define SIZED_SLIPPAGE    10u
#define SIZED_TICK        0.01

typedef struct tail_state {
    pf_strategy_t host;
    int      calculations;
    int      failures;
    uint32_t size_price;
    double   signal_reference;
    double   filled_units;
    int      sub_bars;
    int      sub_bar_partial_ok;
} tail_state;

static int sized_on_applied(void* user, const pf_native_applied_v1* applied,
                            const pf_native_decision_v1* at) {
    tail_state* state = (tail_state*)user;
    (void)at;
    if (state->filled_units == 0.0) state->filled_units = applied->opened_units;
    return 0;
}

static int sized_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    tail_state* state = (tail_state*)user;
    pf_native_request_v1 request;
    (void)at;
    ++state->calculations;
    if (state->calculations != SIZED_SUBMIT_BAR) return 0;
    /* The decision price the Signal rule freezes, carried to the expected
     * market fill by the side's own tick slippage. */
    state->signal_reference = bar->close + (double)SIZED_SLIPPAGE * SIZED_TICK;
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_SIZED;
    request.side = PF_NATIVE_SIDE_LONG;
    request.size_basis = PF_NATIVE_SIZE_BASIS_CASH;
    request.intent_value = SIZED_CASH;
    request.size_time = PF_NATIVE_SIZE_AT_MATCH;
    request.size_price = state->size_price;   /* the arm under test */
    request.trigger = PF_NATIVE_TRIGGER_LIMIT;
    request.p1 = bar->close - 20.0;   /* reached several bars down the fall */
    request.label = "sized-entry";
    LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL) == PF_NATIVE_OK,
           "the sized entry was refused");
    return 0;
}

static void run_sized_price(uint32_t size_price, tail_state* state) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    const pf_bar_t* bars;
    int n = 0;

    memset(state, 0, sizeof(*state));
    state->size_price = size_price;
    table = blank_callbacks(state);
    table.on_bar = sized_on_bar;
    table.on_applied = sized_on_applied;
    state->host = strategy_native_host_create_v1(&table);
    CHECK(state->host != NULL, "sized-price host create failed");
    if (!state->host) return;
    spec.initial_capital = 100000.0;
    spec.slippage_ticks = SIZED_SLIPPAGE;
    spec.price_tick = SIZED_TICK;
    CHECK_EQ_INT(strategy_configure_native_v1(state->host, &spec), 0, "sized-price configure");
    bars = falling_feed(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state->host, bars, n, NULL), PF_NATIVE_OK,
                 "the sized-price run did not complete");
    CHECK_EQ_INT(state->failures, 0, "in-callback sized-price rows failed");
}

static void print_request_sizes(void) {
    /* Keep the 1.16.0 member order, including capacity_units, so the C
     * compiler supplies the offsets and padding for this target. */
    struct request_v1160 {
        uint32_t struct_size;
        uint32_t version;
        uint32_t intent;
        uint32_t reduce_size;
        uint32_t reduce_claim;
        uint32_t side;
        uint32_t size_basis;
        uint32_t size_time;
        uint32_t grid_policy;
        uint32_t reserve_percent_fee;
        double intent_value;
        uint32_t trigger;
        uint32_t anchor;
        double p1;
        double p2;
        double anchor_offset;
        uint8_t fill_through;
        uint8_t trail_offset_in_ticks;
        uint8_t trail_has_arm_price;
        uint8_t anchor_offset_in_ticks;
        uint32_t capacity;
        double capacity_units;
        uint32_t owner;
        uint32_t owner_n;
        const uint64_t* owner_incarnations;
        int64_t owner_cycle;
        uint64_t cohort;
        uint32_t group_kind;
        uint32_t group_effect;
        uint64_t group_id;
        int64_t group_cohort;
        const char* label;
        const char* comment;
        uint32_t anchor_rounding;
        uint32_t visibility;
        uint32_t size_price;
        uint32_t reduce_basis;
        double trail_best_seed;
        uint8_t trail_has_best_seed;
        uint8_t reserved2[7];
        uint32_t arm_first_match;
        uint32_t arm_scope;
    };

    printf("pf_native_request_v1 current: BASE=%zu ANCHOR=%zu SIZING=%zu SEED=%zu ARM=%zu sizeof=%zu\n",
           (size_t)PF_NATIVE_REQUEST_V1_BASE_SIZE, (size_t)PF_NATIVE_REQUEST_V1_ANCHOR_SIZE,
           (size_t)PF_NATIVE_REQUEST_V1_SIZING_SIZE, (size_t)PF_NATIVE_REQUEST_V1_SEED_SIZE,
           (size_t)PF_NATIVE_REQUEST_V1_ARM_SIZE, sizeof(pf_native_request_v1));
    printf("pf_native_request_v1 1.16.0: BASE=%zu ANCHOR=%zu SIZING=%zu SEED=%zu sizeof=%zu\n",
           offsetof(struct request_v1160, anchor_rounding), offsetof(struct request_v1160, size_price),
           offsetof(struct request_v1160, trail_best_seed), offsetof(struct request_v1160, arm_first_match),
           sizeof(struct request_v1160));
}

static void check_request_sizing_tail(void) {
    pf_native_request_v1 request;
    pf_native_callbacks_v1 table;
    pf_native_run_spec_v1 spec = twin_spec();
    pf_strategy_t host;
    tail_state resolved;
    tail_state signal;

    print_request_sizes();
    CHECK(PF_NATIVE_REQUEST_V1_BASE_SIZE < PF_NATIVE_REQUEST_V1_ANCHOR_SIZE,
          "the anchored-leg tail is not past the base layout");
    CHECK(PF_NATIVE_REQUEST_V1_ANCHOR_SIZE < PF_NATIVE_REQUEST_V1_SIZING_SIZE,
          "the sizing tail is not past the anchored-leg layout");
    CHECK(PF_NATIVE_REQUEST_V1_SIZING_SIZE < (uint32_t)sizeof(pf_native_request_v1),
          "the trail-seed tail is not past the sizing layout");

    table = blank_callbacks(NULL);
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "sizing-tail host create failed");
    if (!host) return;
    CHECK_EQ_INT(strategy_configure_native_v1(host, &spec), 0, "sizing-tail configure");

    /* An unknown sizing-detail tag is refused, and only from a caller whose
     * struct carries the tail. */
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_SIZED;
    request.intent_value = 100.0;
    request.size_price = 9u;
    CHECK_EQ_INT(strategy_native_submit_v1(host, &request, NULL, NULL), PF_NATIVE_E_TAG,
                 "an unknown size_price was accepted");
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_REDUCE;
    request.reduce_size = PF_NATIVE_REDUCE_SCOPE_FRACTION;
    request.intent_value = 0.5;
    request.reduce_basis = 9u;
    CHECK_EQ_INT(strategy_native_submit_v1(host, &request, NULL, NULL), PF_NATIVE_E_TAG,
                 "an unknown reduce_basis was accepted");
    request = blank_request();
    request.capacity = 1u;
    CHECK_EQ_INT(strategy_native_submit_v1(host, &request, NULL, NULL), PF_NATIVE_E_TAG,
                 "a non-immediate capacity was accepted");
    /* The anchored-leg layout has no such fields, so the same bytes are not
     * even looked at: the request is refused for its own reason, never for a
     * tail its caller does not have. */
    request = blank_request();
    request.struct_size = PF_NATIVE_REQUEST_V1_ANCHOR_SIZE;
    request.intent = PF_NATIVE_INTENT_SIZED;
    request.intent_value = 100.0;
    request.size_price = 9u;
    CHECK_EQ_INT(strategy_native_submit_v1(host, &request, NULL, NULL), PF_NATIVE_E_STATE,
                 "an anchored-layout caller was judged on a tail it does not carry");
    strategy_native_host_free(host);

    /* The two sizing prices resolve different unit counts on a falling feed,
     * where the signal the request was born on is not the price it fills at. */
    run_sized_price(PF_NATIVE_SIZE_PRICE_RESOLVED, &resolved);
    run_sized_price(PF_NATIVE_SIZE_PRICE_SIGNAL, &signal);
    if (!resolved.host || !signal.host) return;
    CHECK(resolved.filled_units > 0.0, "the RESOLVED arm never filled");
    CHECK(signal.filled_units > 0.0, "the SIGNAL arm never filled");
    CHECK(resolved.filled_units != signal.filled_units,
          "size_price did not change what the basis converted at");
    /* expectation corrected: 4.58949515553 -> 4.58949515, because a size without
     * a declared step is cut down to whole 1e-8 units. 900 / 196.1 buys 458949515. */
    CHECK(fabs(signal.filled_units
               - floor(SIZED_CASH * 1e8 / signal.signal_reference) * 1e-8) < 1e-9,
          "the SIGNAL arm did not size against the frozen decision price");
    strategy_native_host_free(resolved.host);
    strategy_native_host_free(signal.host);
}

/* --- the trail seed (E14): where a trail's running best starts --- */

/* Five bars. The lot opens on the first, the host's own level 101.00 is
 * reached on the second, and the trail is submitted on the third already
 * armed -- so the kernel's own start is the fourth bar's open, 100.60. With a
 * 0.50 offset that is a stop at 100.20 and the shallow fifth bar, whose low is
 * 100.45, never reaches it. Seeded at 101.00 the stop is 100.50 and the
 * shallow bar books it. */
static pf_bar_t seed_bars_storage[5];
static int seed_bars_ready = 0;

static const pf_bar_t* seed_feed(int* n) {
    if (!seed_bars_ready) {
        static const double rows[5][4] = {
            {100.00, 100.00, 100.00, 100.00},
            {100.20, 101.00, 100.10, 100.60},
            {100.60, 100.70, 100.55, 100.60},
            {100.60, 100.60, 100.45, 100.50},
            {100.50, 100.50, 100.50, 100.50},
        };
        int i;
        for (i = 0; i < 5; ++i) {
            seed_bars_storage[i].open = rows[i][0];
            seed_bars_storage[i].high = rows[i][1];
            seed_bars_storage[i].low = rows[i][2];
            seed_bars_storage[i].close = rows[i][3];
            seed_bars_storage[i].volume = 1.0;
            seed_bars_storage[i].timestamp = (int64_t)i * 300000;
        }
        seed_bars_ready = 1;
    }
    if (n) *n = 5;
    return seed_bars_storage;
}

typedef struct seed_state {
    pf_strategy_t host;
    int      calculations;
    int      failures;
    int      has_seed;        /* 0 no seed, 1 seeded, 2 seeded past an old layout */
    double   final_units;
} seed_state;

static int seed_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    seed_state* state = (seed_state*)user;
    pf_native_request_v1 request;
    (void)bar;
    (void)at;
    ++state->calculations;
    if (state->calculations == 1) {
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = 1.0;
        request.label = "seed-entry";
        LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL)
                          == PF_NATIVE_OK, "the seed entry was refused");
        return 0;
    }
    if (state->calculations != 2) return 0;
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_REDUCE;
    request.reduce_size = PF_NATIVE_REDUCE_EXPLICIT_UNITS;
    request.intent_value = 1.0;
    request.trigger = PF_NATIVE_TRIGGER_TRAIL;
    request.p1 = 0.5;
    request.label = "seed-trail";
    if (state->has_seed != 0) {
        request.trail_best_seed = 101.0;
        request.trail_has_best_seed = 1;
    }
    if (state->has_seed == 2) {
        /* A caller compiled before the seed existed sends the third layout.
         * The bytes are in this struct, but the runtime must not read a tail
         * its caller does not carry. */
        request.struct_size = PF_NATIVE_REQUEST_V1_SIZING_SIZE;
    }
    LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL) == PF_NATIVE_OK,
           "the seed trail was refused");
    return 0;
}

static void run_seeded_trail(int has_seed, seed_state* state) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    const pf_bar_t* bars;
    int n = 0;

    memset(state, 0, sizeof(*state));
    state->has_seed = has_seed;
    table = blank_callbacks(state);
    table.on_bar = seed_on_bar;
    state->host = strategy_native_host_create_v1(&table);
    CHECK(state->host != NULL, "trail-seed host create failed");
    if (!state->host) return;
    CHECK_EQ_INT(strategy_configure_native_v1(state->host, &spec), 0, "trail-seed configure");
    bars = seed_feed(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state->host, bars, n, NULL), PF_NATIVE_OK,
                 "the trail-seed run did not complete");
    CHECK_EQ_INT(state->failures, 0, "in-callback trail-seed rows failed");
    CHECK_EQ_INT(strategy_native_position_v1(state->host, &state->final_units, NULL, NULL),
                 PF_NATIVE_OK, "the trail-seed position was refused");
}

static void check_trail_best_seed_tail(void) {
    pf_native_request_v1 request;
    pf_native_callbacks_v1 table;
    pf_native_run_spec_v1 spec = twin_spec();
    pf_strategy_t host;
    seed_state without;
    seed_state with;
    seed_state old_layout;

    /* An out-of-range flag is a tag error, and a seed that is not a price
     * level is the kernel's own rejection. */
    table = blank_callbacks(NULL);
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "trail-seed tag host create failed");
    if (!host) return;
    CHECK_EQ_INT(strategy_configure_native_v1(host, &spec), 0, "trail-seed tag configure");
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_REDUCE;
    request.reduce_size = PF_NATIVE_REDUCE_EXPLICIT_UNITS;
    request.intent_value = 1.0;
    request.trigger = PF_NATIVE_TRIGGER_TRAIL;
    request.p1 = 0.5;
    request.trail_has_best_seed = 2;
    CHECK_EQ_INT(strategy_native_submit_v1(host, &request, NULL, NULL), PF_NATIVE_E_TAG,
                 "an out-of-range trail_has_best_seed was accepted");
    request.trail_has_best_seed = 1;
    request.trail_best_seed = NAN;
    CHECK_EQ_INT(strategy_native_submit_v1(host, &request, NULL, NULL), PF_NATIVE_E_STATE,
                 "a trail seed that is no number was judged before the command legality rule");
    strategy_native_host_free(host);

    run_seeded_trail(0, &without);
    run_seeded_trail(1, &with);
    run_seeded_trail(2, &old_layout);
    if (!without.host || !with.host || !old_layout.host) return;
    /* Without a seed the ride restarts at the next print and the shallow bar
     * never reaches the stop: the lot is still open at the end. */
    CHECK(fabs(without.final_units - 1.0) < 1e-9,
          "the unseeded trail closed the lot after all");
    CHECK(fabs(with.final_units) < 1e-9, "the seeded trail did not close the lot");
    /* The third layout is the whole append-only claim: identical bytes above
     * the tail, the tail unread, the unseeded outcome. */
    CHECK(fabs(old_layout.final_units - without.final_units) < 1e-9,
          "an older-layout caller was given a tail it does not carry");
    strategy_native_host_free(without.host);
    strategy_native_host_free(with.host);
    strategy_native_host_free(old_layout.host);
}

/* --- the frozen scope basis --- */

typedef struct scope_state {
    pf_strategy_t host;
    int      calculations;
    int      failures;
    uint32_t basis;
    uint64_t entry;
    int64_t  cycle;
    double   final_units;
} scope_state;

static int scope_on_applied(void* user, const pf_native_applied_v1* applied,
                            const pf_native_decision_v1* at) {
    scope_state* state = (scope_state*)user;
    (void)at;
    if (applied->opened_units > 0.0) state->cycle = applied->cycle_after;
    return 0;
}

static int scope_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    scope_state* state = (scope_state*)user;
    pf_native_request_v1 request;
    uint64_t owner[1];
    (void)bar;
    (void)at;
    ++state->calculations;
    if (state->calculations == 3) {
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = 10.0;
        request.label = "scope-entry";
        LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->entry, NULL)
                          == PF_NATIVE_OK, "the scope entry was refused");
        return 0;
    }
    if (state->calculations != 6) return 0;
    owner[0] = state->entry;
    /* Two siblings, both half the bound scope, accepted together and matched
     * in order at the next point. */
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_REDUCE;
    request.reduce_size = PF_NATIVE_REDUCE_SCOPE_FRACTION;
    request.reduce_claim = PF_NATIVE_SCOPE_GROSS;
    request.reduce_basis = state->basis;
    request.intent_value = 0.5;
    request.owner = PF_NATIVE_OWNER_BIND_OPENING;
    request.owner_incarnations = owner;
    request.owner_n = 1u;
    request.owner_cycle = state->cycle;
    request.label = "scope-a";
    LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL) == PF_NATIVE_OK,
           "scope-a was refused");
    request.label = "scope-b";
    LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL) == PF_NATIVE_OK,
           "scope-b was refused");
    return 0;
}

static void run_scope_basis(uint32_t basis, scope_state* state) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    const pf_bar_t* bars;
    int n = 0;

    memset(state, 0, sizeof(*state));
    state->basis = basis;
    table = blank_callbacks(state);
    table.on_bar = scope_on_bar;
    table.on_applied = scope_on_applied;
    state->host = strategy_native_host_create_v1(&table);
    CHECK(state->host != NULL, "scope host create failed");
    if (!state->host) return;
    CHECK_EQ_INT(strategy_configure_native_v1(state->host, &spec), 0, "scope configure");
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state->host, bars, n, NULL), PF_NATIVE_OK,
                 "the scope run did not complete");
    CHECK_EQ_INT(state->failures, 0, "in-callback scope rows failed");
    CHECK_EQ_INT(strategy_native_position_v1(state->host, &state->final_units, NULL, NULL),
                 PF_NATIVE_OK, "the scope position was refused");
}

static void check_scope_basis_tail(void) {
    scope_state at_match;
    scope_state at_acceptance;

    run_scope_basis(PF_NATIVE_SCOPE_BASIS_AT_MATCH, &at_match);
    run_scope_basis(PF_NATIVE_SCOPE_BASIS_AT_ACCEPTANCE, &at_acceptance);
    if (!at_match.host || !at_acceptance.host) return;
    /* AT_MATCH reads the scope as it stands: 5 then half of what is left.
     * AT_ACCEPTANCE froze it at 10, so both siblings claim 5. */
    CHECK(fabs(at_match.final_units - 2.5) < 1e-9,
          "AT_MATCH did not re-read the scope at the second candidate");
    CHECK(fabs(at_acceptance.final_units - 0.0) < 1e-9,
          "AT_ACCEPTANCE did not freeze the scope at acceptance");
    strategy_native_host_free(at_match.host);
    strategy_native_host_free(at_acceptance.host);
}

/* --- the intrabar path, and with it the sub-bar hook --- */

#define SUB_PER_BAR 5
static pf_bar_t lower_bars[TWIN_BARS * SUB_PER_BAR];
static int lower_ready = 0;

/* Five 1m bars that aggregate EXACTLY to each 5m twin bar: same open, same
 * high, same low, same close, same total volume. */
static const pf_bar_t* lower_feed(int* n) {
    if (!lower_ready) {
        int i;
        for (i = 0; i < TWIN_BARS; ++i) {
            const double open = 100.0 + (double)i;
            const double high = open + 2.0;
            const double low = open - 1.0;
            const double close = open + 1.0;
            const double points[SUB_PER_BAR + 1] = {open, open, high, high, low, close};
            int j;
            for (j = 0; j < SUB_PER_BAR; ++j) {
                pf_bar_t* row = &lower_bars[i * SUB_PER_BAR + j];
                const double a = points[j];
                const double b = points[j + 1];
                row->open = a;
                row->close = b;
                row->high = a > b ? a : b;
                row->low = a < b ? a : b;
                row->volume = 1.0;
                row->timestamp = (int64_t)i * 300000 + (int64_t)j * 60000;
            }
        }
        lower_ready = 1;
    }
    if (n) *n = TWIN_BARS * SUB_PER_BAR;
    return lower_bars;
}

static int intrabar_on_sub_bar(void* user, const pf_bar_t* sub,
                               const pf_native_decision_v1* at) {
    tail_state* state = (tail_state*)user;
    pf_bar_t partial;
    (void)at;
    ++state->sub_bars;
    if (sub->high < sub->low) LCHECK(state, 0, "a sub-bar arrived inverted");
    /* A sub-bar is inside the script bar's path walk, so the bar so far
     * exists there too. */
    memset(&partial, 0, sizeof(partial));
    if (strategy_native_partial_bar_v1(state->host, &partial) == PF_NATIVE_OK) {
        state->sub_bar_partial_ok = 1;
    }
    return 0;
}

static int intrabar_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    tail_state* state = (tail_state*)user;
    (void)bar;
    (void)at;
    ++state->calculations;
    return 0;
}

static void check_intrabar_and_policies(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext;
    pf_native_callbacks_v1 table;
    tail_state state;
    pf_strategy_t probe;
    const pf_bar_t* bars;
    const pf_bar_t* lower;
    int n = 0;
    int lower_n = 0;

    /* Three published extension layouts. */
    CHECK(PF_NATIVE_RUN_SPEC_EXT_V1_BASE_SIZE < PF_NATIVE_RUN_SPEC_EXT_V1_RISK_SIZE,
          "the risk tail is not past the base extension layout");
    CHECK(PF_NATIVE_RUN_SPEC_EXT_V1_RISK_SIZE < (uint32_t)sizeof(pf_native_run_spec_ext_v1),
          "the intrabar/policy tail is not past the risk layout");

    /* The two new blocks need the tail their fields live in. */
    table = blank_callbacks(NULL);
    probe = strategy_native_host_create_v1(&table);
    CHECK(probe != NULL, "intrabar probe host create failed");
    if (!probe) return;
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = PF_NATIVE_RUN_SPEC_EXT_V1_RISK_SIZE;
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_INTRABAR;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(probe, &spec, &ext), PF_NATIVE_E_STRUCT,
                 "the intrabar block was accepted from a risk-layout extension");
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = PF_NATIVE_RUN_SPEC_EXT_V1_BASE_SIZE;
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_FEED_POLICY;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(probe, &spec, &ext), PF_NATIVE_E_STRUCT,
                 "the feed-policy block was accepted from a base-layout extension");
    /* Unknown enumerators in either block. */
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_INTRABAR;
    ext.intrabar_kind = 7u;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(probe, &spec, &ext), PF_NATIVE_E_TAG,
                 "an unknown intrabar kind was accepted");
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_FEED_POLICY;
    ext.feed_tolerance = 1u << 5;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(probe, &spec, &ext), PF_NATIVE_E_TAG,
                 "an unpublished feed-tolerance bit was accepted");
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_INTRABAR;
    ext.intrabar_kind = PF_NATIVE_INTRABAR_LOWER_TF;
    ext.intrabar_tf = NULL;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(probe, &spec, &ext), PF_NATIVE_E_ARGUMENT,
                 "a lower-timeframe path without a timeframe was accepted");
    /* None of those refusals touched the handle. */
    CHECK_EQ_INT(strategy_native_partial_bar_v1(probe, &lower_bars[0]), PF_NATIVE_ABSENT,
                 "a refused extension started a run");
    strategy_native_host_free(probe);

    /* A real retained lower feed: five 1m bars per 5m script bar, so every
     * script bar has sub-bars of its own and on_sub_bar is delivered. */
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = intrabar_on_bar;
    table.on_sub_bar = intrabar_on_sub_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "intrabar host create failed");
    if (!state.host) return;

    lower = lower_feed(&lower_n);
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_INTRABAR | PF_NATIVE_SPEC_EXT_FEED_POLICY;
    ext.intrabar_kind = PF_NATIVE_INTRABAR_LOWER_TF;
    ext.intrabar_tf = "1";
    ext.intrabar_bars = lower;
    ext.intrabar_n = lower_n;
    ext.intrabar_samples = 4;
    ext.intrabar_distribution = PF_MAGNIFIER_ENDPOINTS;
    ext.intrabar_volume_weighted = 0u;
    ext.intrabar_volume_weighted_min_samples = 2;
    ext.intrabar_volume_weighted_max_samples = 64;
    ext.intrabar_sample_eligibility = PF_NATIVE_SAMPLE_CONTINUOUS_SEGMENTS;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext), PF_NATIVE_OK,
                 "the intrabar block was refused");

    bars = pf_twin_bars(&n);
    {
        pf_report_t report;
        memset(&report, 0, sizeof(report));
        CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, &report), PF_NATIVE_OK,
                 "the intrabar run did not complete");
        CHECK(report.bar_magnifier_enabled == 1
                  && report.magnifier_sub_bars_total > 0
                  && report.magnifier_sample_ticks_total > 0,
              "the kernel did not publish bare-host magnifier counters");
        strategy_native_report_free_v1(&report);
    }
    CHECK_EQ_INT(state.failures, 0, "in-callback intrabar rows failed");
    CHECK_EQ_INT(state.calculations, n, "the intrabar run did not calculate every bar");
    CHECK(state.sub_bars > 0, "a retained lower feed delivered no sub-bar");
    CHECK(state.sub_bar_partial_ok, "the bar so far was absent inside a sub-bar");
    strategy_native_host_free(state.host);

    /* A synthesized path retains no feed of its own, so it has no sub-bars
     * to deliver — the C spelling of the same C++ contract. */
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = intrabar_on_bar;
    table.on_sub_bar = intrabar_on_sub_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "synthesized host create failed");
    if (!state.host) return;
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_INTRABAR;
    ext.intrabar_kind = PF_NATIVE_INTRABAR_SYNTHESIZED;
    ext.intrabar_samples = 4;
    ext.intrabar_distribution = PF_MAGNIFIER_ENDPOINTS;
    ext.intrabar_volume_weighted_min_samples = 2;
    ext.intrabar_volume_weighted_max_samples = 64;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext), PF_NATIVE_OK,
                 "the synthesized intrabar path was refused");
    {
        pf_report_t report;
        memset(&report, 0, sizeof(report));
        CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, &report), PF_NATIVE_OK,
                     "the synthesized run did not complete");
        CHECK(report.bar_magnifier_enabled == 1
                  && report.magnifier_sub_bars_total > 0
                  && report.magnifier_sample_ticks_total > 0,
              "the synthesized kernel did not publish magnifier counters");
        strategy_native_report_free_v1(&report);
    }
    CHECK_EQ_INT(state.sub_bars, 0, "a synthesized path delivered a sub-bar");
    strategy_native_host_free(state.host);
}

/* Two of the five smaller bars of each chart bar stand at one price, and here
 * they traded nothing. Each is one point, or four with the base spec's bit. The
 * other three always have four: 3 * 4 + 2 * 1 = 14 points, or 5 * 4 = 20. */
static void check_walk_still_sub_bars_bit(void) {
    pf_bar_t still[TWIN_BARS * SUB_PER_BAR];
    const pf_bar_t* bars;
    int n = 0;
    int lower_n = 0;
    int i;
    int with_bit;

    bars = pf_twin_bars(&n);
    memcpy(still, lower_feed(&lower_n), sizeof(still));
    for (i = 0; i < lower_n; ++i) {
        if (still[i].high == still[i].low) still[i].volume = 0.0;
    }
    for (with_bit = 0; with_bit < 2; ++with_bit) {
        pf_native_run_spec_v1 spec = twin_spec();
        pf_native_run_spec_ext_v1 ext;
        pf_native_callbacks_v1 table;
        pf_report_t report;
        tail_state state;

        memset(&state, 0, sizeof(state));
        table = blank_callbacks(&state);
        table.on_bar = intrabar_on_bar;
        state.host = strategy_native_host_create_v1(&table);
        CHECK(state.host != NULL, "still sub-bar host create failed");
        if (!state.host) return;
        if (with_bit) spec.optional_mask |= PF_NATIVE_SPEC_OPTIONAL_WALK_STILL_SUB_BARS;
        memset(&ext, 0, sizeof(ext));
        ext.struct_size = (uint32_t)sizeof(ext);
        ext.version = PF_NATIVE_API_VERSION;
        ext.present_mask = PF_NATIVE_SPEC_EXT_INTRABAR;
        ext.intrabar_kind = PF_NATIVE_INTRABAR_LOWER_TF;
        ext.intrabar_tf = "1";
        ext.intrabar_bars = still;
        ext.intrabar_n = lower_n;
        ext.intrabar_samples = 4;
        ext.intrabar_distribution = PF_MAGNIFIER_ENDPOINTS;
        ext.intrabar_volume_weighted_min_samples = 2;
        ext.intrabar_volume_weighted_max_samples = 64;
        CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext), PF_NATIVE_OK,
                     "a path with still sub-bars was refused");
        memset(&report, 0, sizeof(report));
        CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, &report), PF_NATIVE_OK,
                     "the run with still sub-bars did not complete");
        CHECK_EQ_INT(report.magnifier_sample_ticks_total, (int64_t)n * (with_bit ? 20 : 14),
                     with_bit ? "with the bit a still sub-bar does not have four points"
                              : "without the bit a still sub-bar is not one point");
        strategy_native_report_free_v1(&report);
        strategy_native_host_free(state.host);
    }
}

typedef struct period_state {
    pf_strategy_t host;
    int     calculations;
    double  volume; /* of the hour that opens at 01:00 */
    int64_t delivered_at_ms;
} period_state;

static int period_on_run_begin(void* user) {
    period_state* state = (period_state*)user;
    pf_native_subscription_v1 row;
    memset(&row, 0, sizeof(row));
    row.struct_size = (uint32_t)sizeof(row);
    row.tf = "60";
    CHECK_EQ_INT(strategy_native_declare_subscriptions_v1(state->host, &row, 1), PF_NATIVE_OK,
                 "the hourly series was refused");
    return 0;
}

static int period_on_timeframe_bar(void* user, const pf_bar_t* bar, uint32_t subscription,
                                   uint32_t completion, int64_t delivered_at_ms) {
    period_state* state = (period_state*)user;
    (void)subscription;
    (void)completion;
    if (bar->timestamp == 3600000) {
        state->volume = bar->volume;
        state->delivered_at_ms = delivered_at_ms;
    }
    return 0;
}

static int period_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    (void)bar;
    (void)at;
    ++((period_state*)user)->calculations;
    return 0;
}

/* The two bits on the bounds of a period, through both ways to configure.
 * Hours that end at 01:30 cut the hour of 01:00 to six bars of five minutes
 * (5 each), or with the bit it has all twelve and comes with the last of them.
 * The 40 bars are 13 quarters of an hour and one bar more: 13 calculations, or
 * with the bit 14. */
static void check_period_bits(void) {
    int extended;
    int with_bit;

    for (extended = 0; extended < 2; ++extended) {
        for (with_bit = 0; with_bit < 2; ++with_bit) {
            int quarters;
            for (quarters = 0; quarters < 2; ++quarters) {
                pf_native_run_spec_v1 spec = twin_spec();
                pf_native_run_spec_ext_v1 ext;
                pf_native_callbacks_v1 table;
                period_state state;
                const pf_bar_t* bars;
                int n = 0;

                memset(&state, 0, sizeof(state));
                table = blank_callbacks(&state);
                table.on_bar = period_on_bar;
                if (!quarters) table.on_run_begin = period_on_run_begin;
                if (!quarters) table.on_timeframe_bar = period_on_timeframe_bar;
                state.host = strategy_native_host_create_v1(&table);
                CHECK(state.host != NULL, "period host create failed");
                if (!state.host) return;
                if (quarters) spec.script_tf = "15";
                else spec.session = "0000-0130";
                if (with_bit) {
                    spec.optional_mask |= quarters
                        ? PF_NATIVE_SPEC_OPTIONAL_CALCULATE_UNFINISHED_PERIOD
                        : PF_NATIVE_SPEC_OPTIONAL_SERIES_ON_CHART_GRID;
                }
                memset(&ext, 0, sizeof(ext));
                ext.struct_size = (uint32_t)sizeof(ext);
                ext.version = PF_NATIVE_API_VERSION;
                CHECK_EQ_INT(extended ? strategy_configure_native_ext_v1(state.host, &spec, &ext)
                                      : strategy_configure_native_v1(state.host, &spec),
                             0, "a run spec with a period bit was refused");
                bars = pf_twin_bars(&n);
                CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, NULL), PF_NATIVE_OK,
                             "the run with a period bit did not complete");
                if (quarters) {
                    CHECK_EQ_INT(state.calculations, with_bit ? 14 : 13,
                                 "the bit on an unfinished period was not read");
                } else {
                    CHECK(state.volume == (with_bit ? 60.0 : 30.0),
                          "the bit on the grid of a series was not read");
                    CHECK_EQ_INT(state.delivered_at_ms, with_bit ? 6900000 : 5100000,
                                 "the hour of 01:00 came with another bar");
                }
                strategy_native_host_free(state.host);
            }
        }
    }
}

typedef struct corner_state {
    pf_strategy_t host;
    int    calculations;
    int    fills;
    double price[2];
} corner_state;

static void corner_buy(corner_state* state) {
    pf_native_request_v1 request = blank_request();
    uint64_t order = 0;
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = 1.0;
    CHECK_EQ_INT(strategy_native_submit_v1(state->host, &request, &order, NULL), PF_NATIVE_OK,
                 "a market order was refused");
}

static int corner_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    corner_state* state = (corner_state*)user;
    (void)bar;
    (void)at;
    if (++state->calculations == 1) corner_buy(state);
    return 0;
}

static int corner_on_applied(void* user, const pf_native_applied_v1* applied,
                             const pf_native_decision_v1* at) {
    corner_state* state = (corner_state*)user;
    (void)at;
    if (state->fills < 2) state->price[state->fills] = applied->raw_price;
    if (++state->fills == 1) corner_buy(state);
    return 0;
}

/* The bit on market orders inside a bar, through both ways to configure. The
 * second bar opens at 100, where the first order trades, and goes to 95 before
 * 110, because 95 is nearer. The order that is sent at that fill trades "at the
 * next of a bar's four prices" (docs/order-machine.md) with the bit: 95. Without
 * it, it waits for the next opening (docs/pages/native-engine.md): 104. */
static void check_exact_waypoint_bit(void) {
    static const pf_bar_t bars[3] = {
        {100.0, 100.0, 100.0, 100.0, 1.0, 0},
        {100.0, 110.0, 95.0, 105.0, 1.0, 300000},
        {104.0, 104.0, 104.0, 104.0, 1.0, 600000},
    };
    int extended;
    int with_bit;

    for (extended = 0; extended < 2; ++extended) {
        for (with_bit = 0; with_bit < 2; ++with_bit) {
            pf_native_run_spec_v1 spec = twin_spec();
            pf_native_run_spec_ext_v1 ext;
            pf_native_callbacks_v1 table;
            corner_state state;

            memset(&state, 0, sizeof(state));
            table = blank_callbacks(&state);
            table.on_bar = corner_on_bar;
            table.on_applied = corner_on_applied;
            state.host = strategy_native_host_create_v1(&table);
            CHECK(state.host != NULL, "corner host create failed");
            if (!state.host) return;
            if (with_bit) spec.optional_mask |= PF_NATIVE_SPEC_OPTIONAL_EXACT_WAYPOINT_EXECUTION;
            memset(&ext, 0, sizeof(ext));
            ext.struct_size = (uint32_t)sizeof(ext);
            ext.version = PF_NATIVE_API_VERSION;
            CHECK_EQ_INT(extended ? strategy_configure_native_ext_v1(state.host, &spec, &ext)
                                  : strategy_configure_native_v1(state.host, &spec),
                         0, "a run spec with the corner bit was refused");
            CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, 3, NULL), PF_NATIVE_OK,
                         "the run with the corner bit did not complete");
            CHECK_EQ_INT(state.fills, 2, "two market orders do not give two fills");
            CHECK(state.price[0] == 100.0, "the first order did not trade at the opening");
            CHECK(state.price[1] == (with_bit ? 95.0 : 104.0),
                  "the bit on market orders inside a bar was not read");
            strategy_native_host_free(state.host);
        }
    }
}

/* The bit on a day whose data stop early, through both ways to configure. A stock
 * trades from 00:00 to 02:00, and the first day's last bar of five minutes is the
 * one of 01:40. The hour of 01:00 comes with it, or with the bit it waits for the
 * first bar of the next day. */
static void check_series_wait_for_close_bit(void) {
    pf_bar_t bars[22];
    int extended;
    int with_bit;
    int i;

    for (i = 0; i < 22; ++i) {
        bars[i].open = bars[i].high = bars[i].low = bars[i].close = 100.0;
        bars[i].volume = 1.0;
        bars[i].timestamp = i < 21 ? (int64_t)i * 300000 : 86400000;
    }
    for (extended = 0; extended < 2; ++extended) {
        for (with_bit = 0; with_bit < 2; ++with_bit) {
            pf_native_run_spec_v1 spec = twin_spec();
            pf_native_run_spec_ext_v1 ext;
            pf_native_callbacks_v1 table;
            period_state state;

            memset(&state, 0, sizeof(state));
            table = blank_callbacks(&state);
            table.on_run_begin = period_on_run_begin;
            table.on_timeframe_bar = period_on_timeframe_bar;
            state.host = strategy_native_host_create_v1(&table);
            CHECK(state.host != NULL, "short-day host create failed");
            if (!state.host) return;
            spec.type = "stock";
            spec.session = "0000-0200";
            if (with_bit) spec.optional_mask |= PF_NATIVE_SPEC_OPTIONAL_SERIES_WAIT_FOR_CLOSE;
            memset(&ext, 0, sizeof(ext));
            ext.struct_size = (uint32_t)sizeof(ext);
            ext.version = PF_NATIVE_API_VERSION;
            CHECK_EQ_INT(extended ? strategy_configure_native_ext_v1(state.host, &spec, &ext)
                                  : strategy_configure_native_v1(state.host, &spec),
                         0, "a run spec with the bit on short days was refused");
            CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, 22, NULL), PF_NATIVE_OK,
                         "the run with a short day did not complete");
            CHECK_EQ_INT(state.delivered_at_ms, with_bit ? 86400000 : 6000000,
                         "the hour that a short day left open came with another bar");
            strategy_native_host_free(state.host);
        }
    }
}

/* The bit on a live hour that the close cuts, through both ways to configure. The
 * hours end at 01:30, and the first live bar is the one of 01:25. It ends the hour
 * of 01:00, or with the bit that hour waits for the print at 01:30. Without the bit
 * the print is refused, and the text names the setting. If the hours go on at 02:30,
 * 01:30 is a break inside the day, and with the bit on such prints the hour waits
 * there, too. */
static void check_closing_prints_bit(void) {
    pf_bar_t bars[19];
    int extended;
    int with_bit;
    int i;

    for (i = 0; i < 19; ++i) {
        bars[i].open = bars[i].high = bars[i].low = bars[i].close = 100.0;
        bars[i].volume = 1.0;
        bars[i].timestamp = (int64_t)i * 300000;
    }
    for (extended = 0; extended < 2; ++extended) {
        for (with_bit = 0; with_bit < 3; ++with_bit) {
            pf_native_run_spec_v1 spec = twin_spec();
            pf_native_run_spec_ext_v1 ext;
            pf_native_callbacks_v1 table;
            twin_state state;
            int taken;

            memset(&state, 0, sizeof(state));
            table = blank_callbacks(&state);
            table.on_bar = twin_on_bar;
            state.host = strategy_native_host_create_v1(&table);
            CHECK(state.host != NULL, "closing-print host create failed");
            if (!state.host) return;
            spec.script_tf = "60";
            spec.session = with_bit == 2 ? "0000-0130,0230-0400" : "0000-0130";
            if (with_bit) spec.optional_mask |= PF_NATIVE_SPEC_OPTIONAL_CLOSING_PRINTS;
            if (with_bit == 2) spec.optional_mask |= PF_NATIVE_SPEC_OPTIONAL_PRINTS_AT_BREAKS;
            memset(&ext, 0, sizeof(ext));
            ext.struct_size = (uint32_t)sizeof(ext);
            ext.version = PF_NATIVE_API_VERSION;
            CHECK_EQ_INT(extended ? strategy_configure_native_ext_v1(state.host, &spec, &ext)
                                  : strategy_configure_native_v1(state.host, &spec),
                         0, "a run spec with the bit on closing prints was refused");
            CHECK_EQ_INT(strategy_stream_begin(state.host, bars, 17, "5", "60"), 0,
                         "the live run up to the close did not begin");
            CHECK_EQ_INT(strategy_stream_push_bar(state.host, &bars[17]), 0,
                         "the last bar before the close was refused");
            CHECK_EQ_INT(state.calculations, with_bit ? 1 : 2,
                         "the hour that the close cuts did not wait for the print as the bit says");
            taken = strategy_stream_push_bar(state.host, &bars[18]) == 0;
            CHECK_EQ_INT(taken, with_bit != 0, "a closing print was not taken as the bit says");
            if (!taken) {
                CHECK(strstr(strategy_get_last_error(state.host), "closing_prints") != NULL,
                      "the refusal of a closing print does not name the setting");
            }
            CHECK_EQ_INT(state.calculations, 2, "the hour that the close cuts has not ended");
            CHECK_EQ_INT(strategy_stream_end(state.host, 0), 0, "the live run up to the close did not end");
            strategy_native_host_free(state.host);
        }
    }
}

/* The four feed-shape and presentation policies. They are declarations, not
 * callbacks, so what proves they were READ rather than merely accepted is the
 * run's own continuation identity: the spec digest folds them, so a run that
 * declares them cannot share an identity with one that does not. */
static uint64_t policy_run_hash(int declare) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext;
    pf_native_callbacks_v1 table;
    tail_state state;
    const pf_bar_t* bars;
    uint64_t hash = 0;
    int n = 0;

    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = intrabar_on_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "policy host create failed");
    if (!state.host) return 0;
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    if (declare) {
        ext.present_mask = PF_NATIVE_SPEC_EXT_FEED_POLICY;
        ext.slot_label_policy = PF_NATIVE_SLOT_LABEL_FEED_TOLERANT;
        ext.feed_tolerance = PF_NATIVE_FEED_TOLERANCE_BATCH_STRUCTURAL
                           | PF_NATIVE_FEED_TOLERANCE_WARMUP_NONNEGATIVE;
        ext.path_order = PF_NATIVE_PATH_ORDER_LOW_FIRST;
        ext.abort_reporting = PF_NATIVE_ABORT_QUIET;
    }
    CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext), PF_NATIVE_OK,
                 "the feed-policy block was refused");
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, NULL), PF_NATIVE_OK,
                 "the feed-policy run did not complete");
    CHECK_EQ_INT(strategy_native_continuation_hash_v1(state.host, &hash), PF_NATIVE_OK,
                 "the feed-policy continuation hash was refused");
    strategy_native_host_free(state.host);
    return hash;
}

static void check_feed_policies(void) {
    const uint64_t plain = policy_run_hash(0);
    const uint64_t declared = policy_run_hash(1);
    CHECK(plain != 0u && declared != 0u, "a policy run reported no continuation hash");
    CHECK(plain != declared,
          "declaring the four feed-shape policies left the continuation identity unmoved");
    CHECK(policy_run_hash(1) == declared, "the declared policy run is not reproducible");
}

/* ── Cohort roster operations and a close bound to one opening ── */

#define COHORT_A_UNITS 3.0
#define COHORT_B_UNITS 2.0
#define COHORT_U_UNITS 4.0

typedef struct cohort_state {
    pf_strategy_t host;
    int      calculations;
    int      failures;
    uint64_t cohort;
    uint64_t entry_a;
    uint64_t entry_b;
    uint64_t unrelated;
    int      close_submitted;
    int      close_reject;
    double   units_before_close;
    double   units_after_close;
    int      rejected_zero_cohort;
} cohort_state;

static int cohort_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    cohort_state* state = (cohort_state*)user;
    pf_native_request_v1 request;
    uint32_t reject = 0;
    (void)bar;
    (void)at;
    ++state->calculations;

    if (state->calculations == 3) {
        LCHECK(state, strategy_native_cohort_open_v1(state->host, &state->cohort)
                          == PF_NATIVE_OK, "cohort_open was refused");
        LCHECK(state, state->cohort != 0u, "cohort_open answered the null roster");
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = COHORT_A_UNITS;
        request.label = "cohort-a";
        LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->entry_a, NULL)
                          == PF_NATIVE_OK, "cohort entry A was refused");
        LCHECK(state, strategy_native_cohort_add_v1(state->host, state->cohort,
                                                    state->entry_a) == PF_NATIVE_OK,
               "cohort_add of A was refused");
        /* The roster handle is not optional. */
        LCHECK(state, strategy_native_cohort_add_v1(state->host, 0u, state->entry_a)
                          == PF_NATIVE_E_ARGUMENT, "cohort_add accepted the null roster");
        LCHECK(state, strategy_native_cohort_remove_v1(state->host, 0u, state->entry_a)
                          == PF_NATIVE_E_ARGUMENT, "cohort_remove accepted the null roster");
        /* A BIND_COHORT request needs one too. */
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_FLATTEN;
        request.owner = PF_NATIVE_OWNER_BIND_COHORT;
        request.cohort = 0u;
        request.label = "cohort-null";
        LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, &reject)
                          == PF_NATIVE_E_ARGUMENT,
               "a cohort-bound request with the null roster was accepted");
        state->rejected_zero_cohort = 1;
        return 0;
    }
    if (state->calculations == 5) {
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = COHORT_B_UNITS;
        request.label = "cohort-b";
        LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->entry_b, NULL)
                          == PF_NATIVE_OK, "cohort entry B was refused");
        LCHECK(state, strategy_native_cohort_add_v1(state->host, state->cohort,
                                                    state->entry_b) == PF_NATIVE_OK,
               "cohort_add of B was refused");
        /* Never added to the roster, so the cohort close must not reach it. */
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = COHORT_U_UNITS;
        request.label = "cohort-unrelated";
        LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->unrelated, NULL)
                          == PF_NATIVE_OK, "the unrelated entry was refused");
        return 0;
    }
    if (state->calculations == 8) {
        pf_native_open_lot_v1 lot;
        LCHECK(state, strategy_native_position_v1(state->host, &state->units_before_close,
                                                  NULL, NULL) == PF_NATIVE_OK,
               "the pre-close position was refused");
        /* Remove A from the roster; express the close with B's opening
         * handle and the cycle the book supplies. */
        LCHECK(state, strategy_native_cohort_remove_v1(state->host, state->cohort,
                                                       state->entry_a) == PF_NATIVE_OK,
               "cohort_remove of A was refused");
        request = blank_request();
        memset(&lot, 0, sizeof(lot));
        lot.struct_size = (uint32_t)sizeof(lot);
        LCHECK(state, strategy_native_open_lot_count_v1(state->host, NAN) == 3,
               "expected three live openings before the close");
        LCHECK(state, strategy_native_open_lot_get_v1(state->host, 1, &lot) == PF_NATIVE_OK,
               "the second opening was not readable");
        LCHECK(state, lot.entry_incarnation == state->entry_b, "the second opening was not B");
        request.intent = PF_NATIVE_INTENT_FLATTEN;
        request.owner = PF_NATIVE_OWNER_BIND_OPENING;
        request.owner_n = 1u;
        request.owner_incarnations = &state->entry_b;
        request.owner_cycle = lot.cycle;
        request.label = "cohort-close";
        state->close_submitted = strategy_native_submit_v1(state->host, &request, NULL,
                                                           &reject);
        state->close_reject = (int)reject;
        return 0;
    }
    if (state->calculations == 12 && state->units_after_close == 0.0) {
        LCHECK(state, strategy_native_position_v1(state->host, &state->units_after_close,
                                                  NULL, NULL) == PF_NATIVE_OK,
               "the post-close position was refused");
    }
    return 0;
}

static void check_cohort_roster(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    cohort_state state;
    const pf_bar_t* bars;
    uint64_t cohort = 0;
    int n = 0;

    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = cohort_on_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "cohort host create failed");
    if (!state.host) return;

    CHECK_EQ_INT(strategy_native_cohort_open_v1(NULL, &cohort), PF_NATIVE_E_HANDLE,
                 "cohort_open accepted a NULL handle");
    CHECK_EQ_INT(strategy_native_cohort_open_v1(state.host, NULL), PF_NATIVE_E_ARGUMENT,
                 "cohort_open accepted a NULL output");
    /* Before configure there is no run identity for a roster member to
     * belong to. */
    CHECK_EQ_INT(strategy_native_cohort_add_v1(state.host, 1u, 1u), PF_NATIVE_E_STATE,
                 "cohort_add answered before the run had an identity");
    CHECK_EQ_INT(strategy_native_cohort_remove_v1(state.host, 1u, 1u), PF_NATIVE_E_STATE,
                 "cohort_remove answered before the run had an identity");

    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0, "cohort configure");
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, NULL), PF_NATIVE_OK,
                 "the cohort run did not complete");
    CHECK_EQ_INT(state.failures, 0, "in-callback cohort rows failed");

    CHECK(state.rejected_zero_cohort, "the null-roster refusal never ran");
    CHECK_EQ_INT(state.close_submitted, PF_NATIVE_OK, "the cohort close was refused");
    CHECK_EQ_INT(state.close_reject, 0, "the cohort close reject reason");
    CHECK(fabs(state.units_before_close - (COHORT_A_UNITS + COHORT_B_UNITS + COHORT_U_UNITS))
              < 1e-9,
          "the three entries did not all carry before the close");
    CHECK_EQ_INT((int)(state.units_after_close * 100.0),
                 (int)((COHORT_A_UNITS + COHORT_U_UNITS) * 100.0),
                 "the bound close did not take exactly B's units");
    strategy_native_host_free(state.host);
}

/* ── The auxiliary finer feed ───────────────────────────────────── */

/* Eight 15-minute inputs over 120 one-minute feed bars. The feed rises 0.2 a
 * minute, so a five-minute bucket's open / low are its first minute's and its
 * high / close its fifth's: every expected value below is written down by
 * hand from that, not read back from the runtime. */
#define AUX_INPUTS 8
#define AUX_MINUTES (AUX_INPUTS * 15)

static pf_bar_t aux_inputs[AUX_INPUTS];
static pf_bar_t aux_minutes[AUX_MINUTES];

static void aux_fill(void) {
    int i;
    for (i = 0; i < AUX_MINUTES; ++i) {
        const double open = 100.0 + 0.2 * (double)i;
        aux_minutes[i].open = open;
        aux_minutes[i].high = open + 0.3;
        aux_minutes[i].low = open - 0.2;
        aux_minutes[i].close = open + 0.1;
        aux_minutes[i].volume = 1.0;
        aux_minutes[i].timestamp = (int64_t)i * 60000;
    }
    for (i = 0; i < AUX_INPUTS; ++i) {
        aux_inputs[i].open = aux_minutes[i * 15].open;
        aux_inputs[i].high = aux_minutes[i * 15 + 14].high;
        aux_inputs[i].low = aux_minutes[i * 15].low;
        aux_inputs[i].close = aux_minutes[i * 15 + 14].close;
        aux_inputs[i].volume = 15.0;
        aux_inputs[i].timestamp = (int64_t)i * 900000;
    }
}

typedef struct aux_state {
    pf_strategy_t host;
    int from_input;   /* buckets of row 0, the "60" series built from the input */
    int from_feed;    /* buckets of row 1, the "5" series built from the feed */
    int wrong;        /* a bucket that is not the hand-derived one */
    int interval_checks;
    int interval_wrong;
    int interval_elsewhere; /* on_bar asked and was refused with E_STATE */
    int timeframe_command_checked;
    int timeframe_command_rc;
} aux_state;

static int aux_on_timeframe_bar(void* user, const pf_bar_t* bar, uint32_t subscription,
                                uint32_t completion, int64_t delivered_at_ms) {
    aux_state* state = (aux_state*)user;
    pf_native_timeframe_interval_v1 interval;
    if (!state->timeframe_command_checked) {
        state->timeframe_command_rc = strategy_native_cancel_all_v1(state->host);
        state->timeframe_command_checked = 1;
    }
    memset(&interval, 0, sizeof(interval));
    interval.struct_size = (uint32_t)sizeof(interval);
    interval.version = PF_NATIVE_API_VERSION;
    if (strategy_native_timeframe_bar_interval_v1(state->host, &interval) != PF_NATIVE_OK) {
        ++state->interval_wrong;
    } else {
        ++state->interval_checks;
    }
    if (subscription == 0u) {
        ++state->from_input;
        if (interval.next_period_open_ms <= interval.open_ms) ++state->interval_wrong;
        return 0;
    }
    {
        const int k = state->from_feed++;
        const pf_bar_t* first = &aux_minutes[k * 5];
        const pf_bar_t* last = &aux_minutes[k * 5 + 4];
        if (subscription != 1u || completion != 0u
            || bar->timestamp != (int64_t)k * 300000
            || bar->open != first->open || bar->low != first->low
            || bar->high != last->high || bar->close != last->close
            || bar->volume != 5.0
            /* Buckets 3j, 3j+1, 3j+2 ride on input j. */
            || delivered_at_ms != (int64_t)(k / 3) * 900000) {
            ++state->wrong;
        }
        if (interval.open_ms != (int64_t)k * 300000
            || interval.eligible_open_ms != (int64_t)k * 300000
            || interval.last_traded_close_ms != (int64_t)(k + 1) * 300000
            || interval.next_period_open_ms != (int64_t)(k + 1) * 300000
            || interval.next_input_open_ms != (int64_t)(k + 1) * 300000) {
            ++state->interval_wrong;
        }
    }
    return 0;
}

/* Any callback but on_timeframe_bar has no bucket to read: on_bar asks at
 * every calculation and must be refused with E_STATE, output untouched. */
static int aux_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    aux_state* state = (aux_state*)user;
    pf_native_timeframe_interval_v1 interval;
    (void)bar;
    (void)at;
    memset(&interval, 0, sizeof(interval));
    interval.struct_size = (uint32_t)sizeof(interval);
    interval.version = PF_NATIVE_API_VERSION;
    interval.open_ms = -7;
    if (strategy_native_timeframe_bar_interval_v1(state->host, &interval) == PF_NATIVE_E_STATE
        && interval.open_ms == -7) {
        ++state->interval_elsewhere;
    } else {
        ++state->interval_wrong;
    }
    return 0;
}

static pf_native_run_spec_ext_v1 aux_ext(const pf_native_subscription_v1* rows,
                                         const uint32_t* sources, int32_t feed_n) {
    pf_native_run_spec_ext_v1 ext;
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_SUBSCRIPTIONS | PF_NATIVE_SPEC_EXT_AUXILIARY_FEED;
    ext.subscriptions = rows;
    ext.subscriptions_n = 2u;
    ext.subscription_sources = sources;
    ext.auxiliary_tf = "1";
    ext.auxiliary_bars = aux_minutes;
    ext.auxiliary_n = feed_n;
    return ext;
}

static void check_auxiliary_feed(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_subscription_v1 rows[2];
    const uint32_t sources[2] = {PF_NATIVE_SERIES_SOURCE_INPUT,
                                 PF_NATIVE_SERIES_SOURCE_AUXILIARY_FEED};
    uint32_t bad_sources[2] = {PF_NATIVE_SERIES_SOURCE_INPUT, 9u};
    pf_native_run_spec_ext_v1 ext;
    pf_native_callbacks_v1 table;
    pf_native_state_v1 lifecycle;
    aux_state state;
    pf_strategy_t host;
    int i;

    aux_fill();
    spec.session_key = "native-c-api-auxiliary";
    spec.input_tf = "15";
    spec.script_tf = "15";
    memset(rows, 0, sizeof(rows));
    rows[0].struct_size = (uint32_t)sizeof(rows[0]);
    rows[0].tf = "60";
    rows[1].struct_size = (uint32_t)sizeof(rows[1]);
    rows[1].tf = "5";

    /* Refusals first, all on one handle that must stay Unconfigured. */
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_timeframe_bar = aux_on_timeframe_bar;
    table.on_bar = aux_on_bar;
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "auxiliary host create failed");
    if (!host) return;

    /* The feed lives in the appended tail: a caller sending the risk layout
     * (the header as it was before the tail) cannot declare it... */
    ext = aux_ext(rows, sources, AUX_MINUTES);
    ext.struct_size = PF_NATIVE_RUN_SPEC_EXT_V1_RISK_SIZE;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &spec, &ext), PF_NATIVE_E_STRUCT,
                 "the auxiliary feed was accepted from a risk-layout extension");
    ext = aux_ext(rows, sources, AUX_MINUTES);
    ext.auxiliary_tf = NULL;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &spec, &ext), PF_NATIVE_E_ARGUMENT,
                 "an auxiliary feed without a timeframe was accepted");
    ext = aux_ext(rows, sources, AUX_MINUTES);
    ext.auxiliary_n = -1;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &spec, &ext), PF_NATIVE_E_ARGUMENT,
                 "a negative auxiliary bar count was accepted");
    ext = aux_ext(rows, sources, AUX_MINUTES);
    ext.reserved1 = 1u;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &spec, &ext), PF_NATIVE_E_TAG,
                 "a non-zero reserved word was accepted");
    ext = aux_ext(rows, bad_sources, AUX_MINUTES);
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &spec, &ext), PF_NATIVE_E_TAG,
                 "an unknown series source was accepted");
    memset(&lifecycle, 0, sizeof(lifecycle));
    lifecycle.struct_size = (uint32_t)sizeof(lifecycle);
    CHECK_EQ_INT(strategy_native_state_v1(host, &lifecycle), PF_NATIVE_OK, "auxiliary state read");
    CHECK_EQ_INT(lifecycle.lifecycle, PF_NATIVE_LIFECYCLE_UNCONFIGURED,
                 "a refused auxiliary feed configured or failed the host");
    /* An append has nothing to append to before a realtime stream. */
    CHECK_EQ_INT(strategy_native_append_auxiliary_bars_v1(host, aux_minutes, 15),
                 PF_NATIVE_E_STATE, "an append was accepted before any run");
    CHECK_EQ_INT(strategy_native_append_auxiliary_bars_v1(NULL, aux_minutes, 15),
                 PF_NATIVE_E_HANDLE, "an append was accepted on a NULL handle");
    CHECK_EQ_INT(strategy_native_append_auxiliary_bars_v1(host, aux_minutes, -1),
                 PF_NATIVE_E_ARGUMENT, "a negative append count was accepted");

    /* A series may not name a feed nobody declared, and a feed of the input's
     * own timeframe is no finer feed at all. Both are the KERNEL's validation,
     * which fails the host it refuses, so each takes a handle of its own. */
    {
        pf_native_callbacks_v1 plain = blank_callbacks(NULL);
        pf_strategy_t refused = strategy_native_host_create_v1(&plain);
        CHECK(refused != NULL, "undeclared-feed host create failed");
        if (refused) {
            ext = aux_ext(rows, sources, AUX_MINUTES);
            ext.present_mask = PF_NATIVE_SPEC_EXT_SUBSCRIPTIONS;
            CHECK_EQ_INT(strategy_configure_native_ext_v1(refused, &spec, &ext),
                         PF_NATIVE_E_ARGUMENT,
                         "a series was built from an undeclared auxiliary feed");
            strategy_native_host_free(refused);
        }
        refused = strategy_native_host_create_v1(&plain);
        CHECK(refused != NULL, "coarse-feed host create failed");
        if (refused) {
            ext = aux_ext(rows, sources, AUX_MINUTES);
            ext.auxiliary_tf = "15";
            CHECK_EQ_INT(strategy_configure_native_ext_v1(refused, &spec, &ext),
                         PF_NATIVE_E_ARGUMENT,
                         "an auxiliary feed no finer than the input was accepted");
            strategy_native_host_free(refused);
        }
    }

    /* Batch: the "60" series from the input, the "5" series from the feed. */
    ext = aux_ext(rows, sources, AUX_MINUTES);
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &spec, &ext), PF_NATIVE_OK,
                 "the auxiliary feed was refused");
    state.host = host;
    CHECK_EQ_INT(strategy_native_run_v1(host, aux_inputs, AUX_INPUTS, NULL), PF_NATIVE_OK,
                 "the auxiliary batch did not complete");
    CHECK_EQ_INT(state.from_input, 2, "the input-built hour series");
    CHECK_EQ_INT(state.from_feed, 24, "the feed-built five-minute series");
    CHECK_EQ_INT(state.wrong, 0, "a feed-built bucket is not the hand-derived one");
    CHECK(state.interval_checks > 0 && state.interval_wrong == 0,
          "on_timeframe_bar did not read the C++ bucket interval");
    CHECK(state.interval_elsewhere > 0, "on_bar never asked for a bucket interval");
    CHECK(state.timeframe_command_checked && state.timeframe_command_rc >= 0,
          "on_timeframe_bar refused a command the C++ callback guard allows");
    /* After the run there is no bucket either; a missing or mis-sized output,
     * or a NULL handle, is refused before the phase is judged. */
    {
        pf_native_timeframe_interval_v1 outside;
        memset(&outside, 0, sizeof(outside));
        outside.struct_size = (uint32_t)sizeof(outside);
        outside.version = PF_NATIVE_API_VERSION;
        outside.open_ms = -7;
        CHECK_EQ_INT(strategy_native_timeframe_bar_interval_v1(host, &outside), PF_NATIVE_E_STATE,
                     "the bucket interval was readable after the run");
        CHECK(outside.open_ms == -7, "a refused interval query wrote its output");
        outside.struct_size = (uint32_t)sizeof(outside) - 8u;
        CHECK_EQ_INT(strategy_native_timeframe_bar_interval_v1(host, &outside), PF_NATIVE_E_STRUCT,
                     "a mis-sized interval output was accepted");
        CHECK_EQ_INT(strategy_native_timeframe_bar_interval_v1(host, NULL), PF_NATIVE_E_ARGUMENT,
                     "a NULL interval output was accepted");
        outside.struct_size = (uint32_t)sizeof(outside);
        CHECK_EQ_INT(strategy_native_timeframe_bar_interval_v1(NULL, &outside), PF_NATIVE_E_HANDLE,
                     "a NULL handle answered the interval query");
    }
    strategy_native_host_free(host);

    /* A caller compiled before the tail existed still configures its risk
     * block: the second published layout stays accepted. */
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "risk-layout host create failed");
    if (!host) return;
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = PF_NATIVE_RUN_SPEC_EXT_V1_RISK_SIZE;
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_RISK;
    ext.risk_has_max_fills_per_day = 1u;
    ext.risk_max_fills_per_day = 3u;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &spec, &ext), PF_NATIVE_OK,
                 "a risk-layout extension is no longer accepted");
    strategy_native_host_free(host);

    /* Stream: the feed is declared as far as the four warmup inputs reach;
     * each live input's fifteen finer bars are appended, then the input is
     * pushed. The series is the batch's, bucket for bucket. */
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_timeframe_bar = aux_on_timeframe_bar;
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "auxiliary stream host create failed");
    if (!host) return;
    ext = aux_ext(rows, sources, 60);
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &spec, &ext), PF_NATIVE_OK,
                 "the streaming auxiliary feed was refused");
    state.host = host;
    CHECK_EQ_INT(strategy_stream_begin(host, aux_inputs, 4, "15", "15"), 0,
                 "the auxiliary stream did not begin");
    CHECK_EQ_INT(state.from_feed, 12, "the warmup's feed-built buckets");
    /* A bar of a period the warmup already accepted is refused by name and
     * leaves the stream running. */
    CHECK_EQ_INT(strategy_native_append_auxiliary_bars_v1(host, &aux_minutes[59], 1),
                 PF_NATIVE_E_STATE, "a repeated auxiliary bar was accepted");
    CHECK(strategy_get_last_error(host) != NULL && strategy_get_last_error(host)[0] != '\0',
          "a refused append left no reason");
    for (i = 4; i < AUX_INPUTS; ++i) {
        CHECK_EQ_INT(strategy_native_append_auxiliary_bars_v1(host, &aux_minutes[i * 15], 15),
                     PF_NATIVE_OK, "a live append was refused");
        CHECK_EQ_INT(strategy_stream_push_bar(host, &aux_inputs[i]), 0,
                     "a live input was refused");
    }
    CHECK_EQ_INT(strategy_stream_end(host, 0), 0, "the auxiliary stream did not end");
    CHECK_EQ_INT(state.from_input, 2, "the streamed input-built hour series");
    CHECK_EQ_INT(state.from_feed, 24, "the streamed feed-built five-minute series");
    CHECK_EQ_INT(state.wrong, 0, "a streamed feed-built bucket is not the hand-derived one");
    CHECK(state.interval_checks > 0 && state.interval_wrong == 0,
          "stream on_timeframe_bar did not read the C++ bucket interval");
    strategy_native_host_free(host);
}

/* --- the FX roll check point, and the ticket its liquidation books --- */

/* Audit lane P4. The scenario below is the C spelling of the kernel test's
 * own acceptance row (tests/test_native_margin_fx_roll.cpp), with the same
 * hand arithmetic -- four flat bars at 100 and a long 10 opened at bar 1's
 * open, under a curve whose single step to 2.5 takes effect at bar 1's close:
 *
 *     equity(100, fx)   = 1000                       (no price ever moves)
 *     required(100, fx) = 10 * 100 * fx * 0.5        = 500 at 1.0, 1250 at 2.5
 *
 * The call at bar 1's close restores the minimum:
 * (1250 - 1000) / (100 * 2.5 * 0.5) = 2 units.
 *
 * The entry keeps its fill rate even when its callback presents
 * 600000. Bar 1 opens at 1.0; its close has the moment 600000, so it is at 2.5.
 *
 * on_margin_call is handed the call's event row, and
 * strategy_native_margin_call_v1 reads the call whole by its ordinal: what the
 * sale left, at its price. The second half reads the TICKET that slice
 * is booked under. A C host has no pf_trade_t::exit_id -- that struct is the
 * codegen ABI's and grows only with PF_ABI_VERSION -- but it does not need
 * one: the machine's own id ("Margin call <n>") is read
 * back per report row with strategy_closed_trade_exit_id, a kernel-archive
 * PF_API symbol that takes any handle, this header's included. That is the
 * route the COVERAGE block names, and this is its executed proof. */
#define FX_ROLL_CAPITAL     1000.0
#define FX_ROLL_UNITS       10.0
#define FX_ROLL_MAINTENANCE 0.5
#define FX_ROLL_RATE        2.5
#define FX_ROLL_SLICE       2.0
#define FX_ROLL_MARK        100.0
#define FX_ROLL_STEP_MS     600000   /* bar 1's close == bar 2's open coordinate */
#define FX_ROLL_N           4
#define FX_ROLL_CAUSE_MARGIN_CALL 3

static pf_bar_t fx_roll_bars[FX_ROLL_N];

static void fx_roll_fill(void) {
    int i;
    for (i = 0; i < FX_ROLL_N; ++i) {
        fx_roll_bars[i].open = FX_ROLL_MARK;
        fx_roll_bars[i].high = FX_ROLL_MARK;
        fx_roll_bars[i].low = FX_ROLL_MARK;
        fx_roll_bars[i].close = FX_ROLL_MARK;
        fx_roll_bars[i].volume = 1.0;
        fx_roll_bars[i].timestamp = (int64_t)i * 300000;
    }
}

typedef struct fx_roll_state {
    pf_strategy_t host;
    int failures;
    int calculations;
    int margin_calls;
    double called_units;
    int64_t call_time_ms;     /* the cursor the call was made at */
    /* The call's whole economics, read back by its ordinal from inside
     * on_margin_call. */
    uint64_t call_ordinal;
    uint64_t call_incarnation;
    int economics_rc;
    pf_native_margin_call_v1 economics;
    double position_in_call;
    int margin_command_rc;
} fx_roll_state;

static int fx_roll_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    fx_roll_state* state = (fx_roll_state*)user;
    pf_native_request_v1 request;
    (void)bar;
    (void)at;
    if (state->calculations++ != 0) return 0;
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = FX_ROLL_UNITS;
    request.trigger = PF_NATIVE_TRIGGER_MARKET;
    request.label = "fx-roll-entry";
    LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL) == PF_NATIVE_OK,
           "the fx-roll entry was refused");
    return 0;
}

static int fx_roll_on_margin_call(void* user, const pf_native_event_v1* call) {
    fx_roll_state* state = (fx_roll_state*)user;
    ++state->margin_calls;
    state->called_units = call->closed_units;
    state->call_time_ms = call->effective_time_ms;
    state->call_ordinal = call->ordinal;
    state->call_incarnation = call->incarnation;
    memset(&state->economics, 0, sizeof(state->economics));
    state->economics.struct_size = (uint32_t)sizeof(state->economics);
    state->economics.version = PF_NATIVE_API_VERSION;
    state->economics_rc =
        strategy_native_margin_call_v1(state->host, call->ordinal, &state->economics);
    strategy_native_position_v1(state->host, &state->position_in_call, NULL, NULL);
    state->margin_command_rc = strategy_native_cancel_all_v1(state->host);
    return 0;
}

static void check_fx_roll_margin_point(void) {
    const int64_t step_ms = (int64_t)FX_ROLL_STEP_MS;
    const double step_rate = FX_ROLL_RATE;
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext;
    pf_native_fx_curve_v1 curve;
    pf_native_callbacks_v1 table;
    fx_roll_state state;
    pf_report_t report;
    int ticket_rows = 0;
    int i;

    fx_roll_fill();
    memset(&state, 0, sizeof(state));
    state.margin_command_rc = PF_NATIVE_E_STATE;
    memset(&report, 0, sizeof(report));
    table = blank_callbacks(&state);
    table.on_bar = fx_roll_on_bar;
    table.on_margin_call = fx_roll_on_margin_call;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "fx-roll host create failed");
    if (!state.host) return;

    spec.session_key = "native-c-api-fx-roll";
    spec.initial_capital = FX_ROLL_CAPITAL;
    spec.account_fx = 1.0;

    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_MARGIN;
    ext.margin_has_maintenance_long = 1u;
    ext.margin_maintenance_long = FX_ROLL_MAINTENANCE;
    ext.margin_has_maintenance_short = 1u;
    ext.margin_maintenance_short = FX_ROLL_MAINTENANCE;
    ext.margin_call_multiple = 1.0;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext), PF_NATIVE_OK,
                 "the fx-roll margin extension was refused");

    {
        int64_t bad_times[2] = {step_ms, step_ms - 1};
        double bad_rates[2] = {step_rate, step_rate};
        pf_native_fx_curve_v1 bad;
        pf_native_fx_curve_error_t error = (pf_native_fx_curve_error_t)0xffffffffu;
        uint64_t index = UINT64_MAX;
        memset(&bad, 0, sizeof(bad));
        bad.struct_size = (uint32_t)sizeof(bad);
        bad.n = 2u;
        bad.effective_from_ms = bad_times;
        bad.account_per_quote = bad_rates;
        CHECK_EQ_INT(strategy_configure_native_fx_curve_ext_v1(state.host, &bad, &error, &index),
                     -1, "a decreasing FX curve was accepted");
        CHECK_EQ_INT(error, PF_NATIVE_FX_CURVE_ERROR_NOT_STRICTLY_INCREASING,
                     "the FX curve refusal did not name its validation error");
        CHECK_EQ_INT(index, 1u, "the FX curve refusal did not name its bad element");
    }

    memset(&curve, 0, sizeof(curve));
    curve.struct_size = (uint32_t)sizeof(curve);
    curve.n = 1u;
    curve.effective_from_ms = &step_ms;
    curve.account_per_quote = &step_rate;
    CHECK_EQ_INT(strategy_configure_native_fx_curve_v1(state.host, &curve), 0,
                 "the fx-roll curve was refused");

    CHECK_EQ_INT(strategy_native_run_v1(state.host, fx_roll_bars, FX_ROLL_N, &report),
                 PF_NATIVE_OK, "the fx-roll run did not complete");
    CHECK_EQ_INT(state.failures, 0, "in-callback fx-roll rows failed");

    CHECK_EQ_INT(state.margin_calls, 1, "the roll's breach called no margin");
    CHECK(state.margin_command_rc >= 0,
          "on_margin_call refused a command the C++ callback guard allows");
    CHECK(fabs(state.called_units - FX_ROLL_SLICE) < 1e-9,
          "the liquidation sliced another quantity");
    /* R5 lane E3: the call belongs to the ROLL's instant. The entry fill's own
     * applied check stands at 300000, where the curve still says 1.0 and the
     * requirement is 500 against equity 1000 -- quiet. The engine is
     * presenting 600000 while that check is drained, and converting there is
     * what used to breach at the entry.
     * expectation corrected: 300000 -> 600000, because the notice is the call's event again
     * (native_c_api.h, on_margin_call) and has the instant, not the opening of its bar. */
    CHECK(state.call_time_ms == (int64_t)FX_ROLL_STEP_MS,
          "the margin call was not made at the roll's own instant");

    /* The call's economics, as MarginCallEvent carries them to a C++ host. The
     * kernel sold the 2-unit restore at bar 1's close, at 100, out of the long
     * 10: the surviving 8 are marked at 100 against equity 1000 -- nothing moved
     * but the rate -- and require 8 * 100 * 2.5 * 0.5 = 1000, which is exactly
     * the minimum restored.
     * expectation corrected: 1250 -> 1000 required, because the call is read with what the
     * sale leaves (native_c_api.h, pf_native_margin_call_v1). */
    CHECK_EQ_INT(state.economics_rc, PF_NATIVE_OK,
                 "the margin call's economics were not readable inside on_margin_call");
    CHECK(state.economics.ordinal == state.call_ordinal
              && state.economics.incarnation == state.call_incarnation,
          "the economics named another margin call");
    CHECK(state.economics.applied_ordinal != 0u
              && state.economics.applied_ordinal <= state.call_ordinal,
          "the economics named no applied execution before the call");
    CHECK_EQ_INT(state.economics.side, PF_NATIVE_SIDE_LONG, "the liquidated side is not long");
    CHECK(fabs(state.economics.mark - FX_ROLL_MARK) < 1e-9, "the call was booked at another mark");
    CHECK(fabs(state.economics.units - FX_ROLL_SLICE) < 1e-9, "the call liquidated another size");
    CHECK(fabs(state.economics.position_before - FX_ROLL_UNITS) < 1e-9,
          "the position before the call is not the long 10");
    CHECK(fabs(state.economics.position_after - (FX_ROLL_UNITS - FX_ROLL_SLICE)) < 1e-9
              && fabs(state.position_in_call - state.economics.position_after) < 1e-9,
          "the position after the call is not what the book holds");
    CHECK(fabs(state.economics.equity - FX_ROLL_CAPITAL) < 1e-9,
          "the surviving book's equity is not the untouched capital");
    CHECK(fabs(state.economics.required
               - (FX_ROLL_UNITS - FX_ROLL_SLICE) * FX_ROLL_MARK * FX_ROLL_RATE
                     * FX_ROLL_MAINTENANCE) < 1e-9,
          "the surviving book's requirement is not the hand-derived 1000");
    CHECK(state.economics.cursor_effective_time_ms == state.call_time_ms,
          "the economics carry another cursor than the call row");
    // expectation corrected: MODELED_OHLC_OPEN / OPEN -> CONFIRMED / CLOSE, because a
    // margin call trades where it is found, and the look at bar 1's close finds it.
    CHECK(state.economics.cursor_provenance == PF_NATIVE_PROVENANCE_CONFIRMED
              && state.economics.cursor_path_phase == PF_NATIVE_PATH_PHASE_CLOSE,
          "the call was not taken at bar 1's close");
    /* Bar 1 opens at 300000. */
    CHECK(state.economics.number == 0u && state.economics.bar_time_ms == 300000
              && state.economics.ticket != 0u,
          "the first call has another number, another bar or no key of its order");
    {
        /* The same row after the run, from the event history's ordinal; an
         * ordinal that is no margin call is the documented empty; a
         * mis-sized struct is refused and written nothing. */
        pf_native_margin_call_v1 after;
        pf_native_margin_call_v1 untouched;
        pf_native_margin_call_v1 reference;
        memset(&after, 0, sizeof(after));
        after.struct_size = (uint32_t)sizeof(after);
        CHECK_EQ_INT(strategy_native_margin_call_v1(state.host, state.call_ordinal, &after),
                     PF_NATIVE_OK, "the margin call was not readable after the run");
        CHECK(memcmp(&after, &state.economics, sizeof(after)) == 0,
              "the economics read after the run differ from the in-call read");
        memset(&untouched, 0x5a, sizeof(untouched));
        untouched.struct_size = (uint32_t)sizeof(untouched);
        reference = untouched;
        CHECK_EQ_INT(strategy_native_margin_call_v1(state.host, state.call_ordinal + 1000u,
                                                    &untouched),
                     PF_NATIVE_ABSENT, "an ordinal that is no margin call answered one");
        CHECK(memcmp(&untouched, &reference, sizeof(untouched)) == 0,
              "the empty answer wrote the row");
        CHECK_EQ_INT(strategy_native_margin_call_v1(state.host, 0u, &untouched),
                     PF_NATIVE_ABSENT, "ordinal 0 answered a margin call");
        untouched.struct_size = (uint32_t)sizeof(untouched) - 8u;
        CHECK_EQ_INT(strategy_native_margin_call_v1(state.host, state.call_ordinal, &untouched),
                     PF_NATIVE_E_STRUCT, "a mis-sized economics row was accepted");
        CHECK_EQ_INT(strategy_native_margin_call_v1(state.host, state.call_ordinal, NULL),
                     PF_NATIVE_E_ARGUMENT, "a NULL economics row was accepted");
        CHECK_EQ_INT(strategy_native_margin_call_v1(NULL, state.call_ordinal, &after),
                     PF_NATIVE_E_HANDLE, "a NULL handle answered a margin call");
    }
    {
        /* A caller with the size of 1.16.0 gets the fields of 1.16.0. */
        const size_t old_size = PF_NATIVE_MARGIN_CALL_V1_BASE_SIZE;
        const size_t head = sizeof(uint32_t);
        pf_native_margin_call_v1 old;
        pf_native_margin_call_v1 reference;
        memset(&old, 0x5a, sizeof(old));
        old.struct_size = PF_NATIVE_MARGIN_CALL_V1_BASE_SIZE;
        reference = old;
        CHECK_EQ_INT(strategy_native_margin_call_v1(state.host, state.call_ordinal, &old),
                     PF_NATIVE_OK, "the size of 1.16.0 was refused");
        CHECK(old.struct_size == PF_NATIVE_MARGIN_CALL_V1_BASE_SIZE
                  && memcmp((const char*)&old + head, (const char*)&state.economics + head,
                            old_size - head) == 0,
              "a caller with the size of 1.16.0 got other fields");
        CHECK(memcmp((const char*)&old + old_size, (const char*)&reference + old_size,
                     sizeof(old) - old_size) == 0,
              "a caller with the size of 1.16.0 was written past it");
    }

    /* And the closed row it books carries the call's id. */
    CHECK(report.trades_len > 0, "the fx-roll run booked no closed row");
    for (i = 0; i < report.trades_len; ++i) {
        const char* exit_id = strategy_closed_trade_exit_id(state.host, i);
        CHECK(exit_id != NULL, "a report row answered no exit ticket");
        if (strategy_closed_trade_close_cause(state.host, i) != FX_ROLL_CAUSE_MARGIN_CALL) {
            CHECK(exit_id && strcmp(exit_id, "Margin call 0") != 0, "another trade carries the margin order id");
            continue;
        }
        ++ticket_rows;
        // expectation corrected: "Close position order" -> the call's id,
        // because a native trade carries the order's numbered id.
        CHECK(exit_id && strcmp(exit_id, "Margin call 0") == 0,
              "expected the first margin order's id on its trade");
        CHECK_EQ_INT(strategy_closed_trade_close_cause(state.host, i),
                     FX_ROLL_CAUSE_MARGIN_CALL,
                     "the liquidation row is not classified as a margin call");
        CHECK_EQ_INT(report.trades[i].is_long, 1, "the liquidation row closed another side");
        CHECK(fabs(report.trades[i].qty - FX_ROLL_SLICE) < 1e-9,
              "the liquidation row closed another quantity");
        CHECK(fabs(report.trades[i].entry_price - FX_ROLL_MARK) < 1e-9,
              "the liquidation row entered at another price");
    }
    CHECK_EQ_INT(ticket_rows, 1, "expected one trade with the margin call cause");
    CHECK(strategy_closed_trade_exit_id(state.host, report.trades_len) == NULL,
          "an out-of-range report row answered a ticket");

    strategy_native_report_free_v1(&report);
    strategy_native_host_free(state.host);
}

/* The word that says which moment's account rate counts, on the scenario
 * above. Answers the configure status and the index of the bar that called. */
static int account_fx_word_case(uint32_t size, uint32_t mask, uint32_t word, int* called) {
    const int64_t step_ms = (int64_t)FX_ROLL_STEP_MS;
    const double step_rate = FX_ROLL_RATE;
    fx_roll_state state = {0};
    pf_native_callbacks_v1 table = blank_callbacks(&state);
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext = {0};
    pf_native_fx_curve_v1 curve = {0};
    int configure;

    fx_roll_fill();
    table.on_bar = fx_roll_on_bar;
    table.on_margin_call = fx_roll_on_margin_call;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "account-rate host create failed");
    if (!state.host) return -100;
    spec.session_key = "native-c-api-account-rate";
    spec.initial_capital = FX_ROLL_CAPITAL;
    spec.account_fx = 1.0;
    ext.struct_size = size;
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_MARGIN | mask;
    ext.margin_has_maintenance_long = 1u;
    ext.margin_maintenance_long = FX_ROLL_MAINTENANCE;
    ext.margin_has_maintenance_short = 1u;
    ext.margin_maintenance_short = FX_ROLL_MAINTENANCE;
    ext.margin_call_multiple = 1.0;
    ext.account_fx_at_bar_open = word;
    configure = strategy_configure_native_ext_v1(state.host, &spec, &ext);
    if (configure == PF_NATIVE_OK) {
        curve.struct_size = (uint32_t)sizeof(curve);
        curve.n = 1u;
        curve.effective_from_ms = &step_ms;
        curve.account_per_quote = &step_rate;
        CHECK_EQ_INT(strategy_configure_native_fx_curve_v1(state.host, &curve), 0,
                     "the account-rate curve was refused");
        CHECK_EQ_INT(strategy_native_run_v1(state.host, fx_roll_bars, FX_ROLL_N, NULL),
                     PF_NATIVE_OK, "the account-rate run did not complete");
        CHECK_EQ_INT(state.margin_calls, 1, "the step called no margin");
    }
    *called = state.economics.cursor_interval_index;
    strategy_native_host_free(state.host);
    return configure;
}

static void check_account_fx_at_bar_open_word(void) {
    const uint32_t current = (uint32_t)sizeof(pf_native_run_spec_ext_v1);
    const uint32_t bit = PF_NATIVE_SPEC_EXT_ACCOUNT_FX_AT_BAR_OPEN;
    int called = 0;

    /* The step's moment is bar 1's close and bar 2's opening, so the bar tells
     * the two apart.
     * expectation corrected: the openings 300000, 300000 and 600000 -> their bars 1, 1 and 2,
     * because a call is read with the place of its fill (native_c_api.h,
     * pf_native_margin_call_v1) and not with the opening of its bar. */
    CHECK_EQ_INT(bit, 1u << 15, "the account-rate word's mask bit moved");
    CHECK_EQ_INT(account_fx_word_case(current, 0u, 0u, &called), PF_NATIVE_OK,
                 "the full layout without the account-rate bit was refused");
    CHECK_EQ_INT(called, 1, "without the bit the close has another rate");
    CHECK_EQ_INT(account_fx_word_case(current, bit, 0u, &called), PF_NATIVE_OK,
                 "an account-rate word of 0 was refused");
    CHECK_EQ_INT(called, 1, "with 0 the close has another rate");
    CHECK_EQ_INT(account_fx_word_case(current, bit, 1u, &called), PF_NATIVE_OK,
                 "an account-rate word of 1 was refused");
    CHECK_EQ_INT(called, 2, "with 1 the step counts before the next opening");
    CHECK_EQ_INT(account_fx_word_case(current, bit, 2u, &called), PF_NATIVE_E_TAG,
                 "an account-rate word of 2 was accepted");
    CHECK_EQ_INT(account_fx_word_case(PF_NATIVE_RUN_SPEC_EXT_V1_TOLERANCE_SIZE, bit, 1u, &called),
                 PF_NATIVE_E_STRUCT, "the account-rate bit was accepted from the sixth layout");
}

/* --- what a margin call's row in the history says about the position, and what
 * stands right before it --- */

/* 20 units at 100 from 1200, half of the position's value to hold them, no
 * fee. The price then goes to `price` and stays there. The call trades what is
 * short, times the multiple, and at most what is held. Behind it the money
 * ends where what is left of it is half of the value of what is left.
 *
 *   long at 64: 480 for 640, 160 short at 32 a unit, 5 units times 1.6 = 8.
 *     1200 - 8 * 36 = 912 and 12 units: 912 + 12 * (p - 100) = 6 * p, p = 48.
 *   short at 128: 640 for 1280, 640 short at 64 a unit, 10 times 1.6 = 16.
 *     1200 - 16 * 28 = 752 and 4 units: 752 + 4 * (100 - p) = 2 * p, p = 192.
 *   short at 128, times 4: 40 asked, 20 held. Nothing is left, and there is
 *     no price at which the money ends: 0. */
typedef struct call_row_case {
    const char* name;
    double      units;     /* the program's order; below zero it sells */
    double      price;
    double      multiple;
    double      closed;
    uint32_t    side;
    double      left;
    double      ends_at;
} call_row_case;

typedef struct call_row_state {
    pf_strategy_t host;
    double        units;
    int           failures;
    int           calculations;
} call_row_state;

static int call_row_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    call_row_state* state = (call_row_state*)user;
    pf_native_request_v1 request;
    (void)bar;
    (void)at;
    if (state->calculations++ != 0) return 0;
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = state->units;
    request.trigger = PF_NATIVE_TRIGGER_MARKET;
    request.label = "call-row-entry";
    LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL) == PF_NATIVE_OK,
           "the call-row entry was refused");
    return 0;
}

static void check_margin_call_row(void) {
    static const call_row_case cases[] = {
        {"a long, cut", 20.0, 64.0, 1.6, 8.0, PF_NATIVE_SIDE_LONG, 12.0, 48.0},
        {"a short, cut", -20.0, 128.0, 1.6, 16.0, PF_NATIVE_SIDE_SHORT, -4.0, 192.0},
        {"a short, all of it", -20.0, 128.0, 4.0, 20.0, PF_NATIVE_SIDE_SHORT, 0.0, 0.0},
    };
    static pf_native_event_v1 events[PF_TWIN_MAX_EVENTS];
    size_t c;

    for (c = 0; c < sizeof(cases) / sizeof(cases[0]); ++c) {
        const call_row_case* row = &cases[c];
        const int before = failures;
        pf_native_run_spec_v1 spec = twin_spec();
        pf_native_run_spec_ext_v1 ext;
        pf_native_callbacks_v1 table;
        call_row_state state;
        pf_bar_t bars[4];
        int written, i, k, fills;
        int call_rows = 0;

        for (i = 0; i < 4; ++i) {
            const double price = i < 2 ? 100.0 : row->price;
            bars[i].open = bars[i].high = bars[i].low = bars[i].close = price;
            bars[i].volume = 1.0;
            bars[i].timestamp = (int64_t)i * 300000;
        }
        memset(&state, 0, sizeof(state));
        state.units = row->units;
        table = blank_callbacks(&state);
        table.on_bar = call_row_on_bar;
        state.host = strategy_native_host_create_v1(&table);
        CHECK(state.host != NULL, "call-row host create failed");
        if (!state.host) return;

        spec.session_key = "native-c-api-call-row";
        spec.initial_capital = 1200.0;
        memset(&ext, 0, sizeof(ext));
        ext.struct_size = (uint32_t)sizeof(ext);
        ext.version = PF_NATIVE_API_VERSION;
        ext.present_mask = PF_NATIVE_SPEC_EXT_MARGIN;
        ext.margin_has_maintenance_long = 1u;
        ext.margin_maintenance_long = 0.5;
        ext.margin_has_maintenance_short = 1u;
        ext.margin_maintenance_short = 0.5;
        ext.margin_call_multiple = row->multiple;
        CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext), PF_NATIVE_OK,
                     "the call-row margin extension was refused");
        CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, 4, NULL), PF_NATIVE_OK,
                     "the call-row run did not complete");
        CHECK_EQ_INT(state.failures, 0, "in-callback call-row rows failed");

        memset(events, 0, sizeof(events));
        written = strategy_native_events_v1(state.host, 0, events, PF_TWIN_MAX_EVENTS);
        for (i = 0; i < written; ++i) {
            if (events[i].kind != PF_NATIVE_EVENT_MARGIN_CALL) continue;
            ++call_rows;
            CHECK(events[i].price == row->price, "the call's row names another price");
            CHECK(fabs(events[i].closed_units - row->closed) < 1e-9,
                  "the call's row names another number of units");
            CHECK_EQ_INT(events[i].reason, row->side, "the call's row names another side");
            CHECK(fabs(events[i].opened_units - row->left) < 1e-9,
                  "the call's row does not say what is left");
            CHECK(fabs(events[i].raw_price - row->ends_at) < 1e-9,
                  "the call's row does not say where the money ends");
            /* Like every order it was accepted first, and between that and this
             * row stands one fill, its own. */
            fills = 0;
            for (k = i; k > 0 && events[k].kind != PF_NATIVE_EVENT_ACCEPTED; --k) {
                if (events[k].kind != PF_NATIVE_EVENT_APPLIED) continue;
                ++fills;
                CHECK(events[k].incarnation == events[i].incarnation,
                      "another order traded behind the acceptance of the call");
            }
            CHECK_EQ_INT(fills, 1, "the call has another number of fills");
            CHECK(events[k].kind == PF_NATIVE_EVENT_ACCEPTED
                      && events[k].incarnation == events[i].incarnation,
                  "the call was not accepted right before it traded");
        }
        CHECK_EQ_INT(call_rows, 1, "the run made another number of margin calls");
        if (failures != before) fprintf(stderr, "  in the row of %s\n", row->name);
        strategy_native_host_free(state.host);
    }
}

/* ── A subscription row's two delivery words (lane E7) ──────────────
 *
 * pf_native_subscription_v1::lookahead holds a pf_native_lookahead_e value and
 * ::gaps a pf_native_gaps_e value: the same two uint32_t words at the same
 * offsets, now translated by an exhaustive switch like every other enum-valued
 * field. Four rows of one "15" series, one per pair of values, run over
 * thirteen whole buckets of the twin's "5" feed, and each value must select
 * its own rule as a C host sees it: WHEN a bucket is delivered
 * (on_timeframe_bar's `delivered_at_ms` against the bucket's own open) and
 * what the series answers on the inputs that deliver nothing
 * (strategy_native_series_bar_v1). A value outside either enumeration is
 * refused on both entry points that take a row, and changes nothing. */

#define DELIVERY_ROWS        4
#define DELIVERY_BUCKET_BARS 3   /* one "15" bucket of the "5" feed */
#define DELIVERY_BUCKETS     13
#define DELIVERY_BARS        (DELIVERY_BUCKETS * DELIVERY_BUCKET_BARS)

static const uint32_t delivery_lookahead[DELIVERY_ROWS] = {
    PF_NATIVE_LOOKAHEAD_AT_COMPLETION, PF_NATIVE_LOOKAHEAD_AT_FIRST_INPUT,
    PF_NATIVE_LOOKAHEAD_AT_COMPLETION, PF_NATIVE_LOOKAHEAD_AT_FIRST_INPUT};
static const uint32_t delivery_gaps[DELIVERY_ROWS] = {
    PF_NATIVE_GAPS_HOLD, PF_NATIVE_GAPS_HOLD, PF_NATIVE_GAPS_CLEAR, PF_NATIVE_GAPS_CLEAR};

typedef struct delivery_state {
    pf_strategy_t host;
    int           calculations;
    int           failures;
    int           deliveries[DELIVERY_ROWS];
    int           off_input[DELIVERY_ROWS];    /* rode on another input than the rule names */
    int           off_bucket[DELIVERY_ROWS];   /* values that are not the whole bucket */
    int           off_presence[DELIVERY_ROWS]; /* series_bar answered against the rule */
} delivery_state;

static int delivery_on_timeframe_bar(void* user, const pf_bar_t* bar, uint32_t subscription,
                                     uint32_t completion, int64_t delivered_at_ms) {
    delivery_state* state = (delivery_state*)user;
    const pf_bar_t* feed = pf_twin_bars(NULL);
    const int64_t bucket_ms = (int64_t)DELIVERY_BUCKET_BARS * 300000;
    int first;
    int last;
    int rides_on;
    (void)completion;
    LCHECK(state, subscription < DELIVERY_ROWS, "a bucket was delivered under no declared row");
    if (subscription >= DELIVERY_ROWS) return 0;
    ++state->deliveries[subscription];
    first = (int)(bar->timestamp / bucket_ms) * DELIVERY_BUCKET_BARS;
    last = first + DELIVERY_BUCKET_BARS - 1;
    LCHECK(state, bar->timestamp % bucket_ms == 0 && first >= 0 && last < DELIVERY_BARS,
           "a delivered bucket is not one of the feed's thirteen");
    if (first < 0 || last >= DELIVERY_BARS) return 0;
    /* AT_FIRST_INPUT: the bucket's final values ride on its first input.
     * AT_COMPLETION: the bucket rides on the input that completes it. */
    rides_on = delivery_lookahead[subscription] == PF_NATIVE_LOOKAHEAD_AT_FIRST_INPUT ? first
                                                                                        : last;
    if (delivered_at_ms != feed[rides_on].timestamp) ++state->off_input[subscription];
    /* The whole bucket under either rule. The feed rises bar by bar, so its
     * high and close are the last input's and its open and low the first's. */
    if (bar->open != feed[first].open || bar->low != feed[first].low
        || bar->high != feed[last].high || bar->close != feed[last].close
        || bar->volume != (double)DELIVERY_BUCKET_BARS * feed[first].volume) {
        ++state->off_bucket[subscription];
    }
    return 0;
}

static int delivery_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    delivery_state* state = (delivery_state*)user;
    const int input = state->calculations++;  /* 0-based: one calculation per input */
    const int phase = input % DELIVERY_BUCKET_BARS;
    uint32_t row;
    (void)bar;
    (void)at;
    for (row = 0; row < DELIVERY_ROWS; ++row) {
        const int at_first = delivery_lookahead[row] == PF_NATIVE_LOOKAHEAD_AT_FIRST_INPUT;
        /* Whether this input delivers the row's bucket, and whether any
         * input has delivered one yet. */
        const int delivered_here = at_first ? phase == 0 : phase == DELIVERY_BUCKET_BARS - 1;
        const int delivered_yet = at_first ? 1 : input >= DELIVERY_BUCKET_BARS - 1;
        const int want = delivery_gaps[row] == PF_NATIVE_GAPS_CLEAR ? delivered_here
                                                                    : delivered_yet;
        pf_bar_t series;
        int rc;
        memset(&series, 0, sizeof(series));
        rc = strategy_native_series_bar_v1(state->host, row, &series);
        LCHECK(state, rc == PF_NATIVE_OK || rc == PF_NATIVE_ABSENT,
               "a declared series answered neither a bar nor absent");
        if ((rc == PF_NATIVE_OK) != want) ++state->off_presence[row];
    }
    return 0;
}

static void check_subscription_delivery_words(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_subscription_v1 rows[DELIVERY_ROWS];
    pf_native_subscription_v1 row;
    pf_native_run_spec_ext_v1 ext;
    pf_native_callbacks_v1 table;
    pf_native_state_v1 lifecycle;
    delivery_state state;
    char what[128];
    uint32_t i;

    /* Typing the words moved nothing: each is still one uint32_t, zero is the
     * default of both, and on LP64 -- every CI host's data model -- the row
     * keeps the offsets and the size measured on 0a47cbf7, before the two
     * enumerations existed. */
    memset(&row, 0, sizeof(row));
    CHECK_EQ_INT(sizeof(row.lookahead), sizeof(uint32_t), "lookahead is not one uint32_t word");
    CHECK_EQ_INT(sizeof(row.gaps), sizeof(uint32_t), "gaps is not one uint32_t word");
    CHECK_EQ_INT(row.lookahead, PF_NATIVE_LOOKAHEAD_AT_COMPLETION,
                 "a zero-filled row does not deliver at completion");
    CHECK_EQ_INT(row.gaps, PF_NATIVE_GAPS_HOLD, "a zero-filled row does not hold its bucket");
    if (sizeof(void*) == 8) {
        CHECK_EQ_INT(offsetof(pf_native_subscription_v1, lookahead), 4, "lookahead moved");
        CHECK_EQ_INT(offsetof(pf_native_subscription_v1, tf), 8, "tf moved");
        CHECK_EQ_INT(offsetof(pf_native_subscription_v1, authoritative_bars), 16,
                     "authoritative_bars moved");
        CHECK_EQ_INT(offsetof(pf_native_subscription_v1, authoritative_n), 24,
                     "authoritative_n moved");
        CHECK_EQ_INT(offsetof(pf_native_subscription_v1, gaps), 28, "gaps moved");
        CHECK_EQ_INT(sizeof(pf_native_subscription_v1), 32, "pf_native_subscription_v1 resized");
    }

    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = delivery_on_bar;
    table.on_timeframe_bar = delivery_on_timeframe_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "delivery-word host create failed");
    if (!state.host) return;

    spec.session_key = "native-c-api-delivery-words";
    memset(rows, 0, sizeof(rows));
    for (i = 0; i < DELIVERY_ROWS; ++i) {
        rows[i].struct_size = (uint32_t)sizeof(rows[i]);
        rows[i].tf = "15";
        rows[i].lookahead = delivery_lookahead[i];
        rows[i].gaps = delivery_gaps[i];
    }
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_SUBSCRIPTIONS;
    ext.subscriptions = rows;
    ext.subscriptions_n = DELIVERY_ROWS;

    /* One past the end of each enumeration: refused at the boundary with the
     * tag error every enum-valued field uses, at configure time and at begin
     * time alike, leaving the handle Unconfigured. */
    rows[1].lookahead = PF_NATIVE_LOOKAHEAD_AT_FIRST_INPUT + 1u;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext), PF_NATIVE_E_TAG,
                 "a lookahead past pf_native_lookahead_e was configured");
    CHECK_EQ_INT(strategy_native_declare_subscriptions_v1(state.host, rows, DELIVERY_ROWS),
                 PF_NATIVE_E_TAG, "a lookahead past pf_native_lookahead_e was declared");
    rows[1].lookahead = delivery_lookahead[1];
    rows[2].gaps = PF_NATIVE_GAPS_CLEAR + 1u;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext), PF_NATIVE_E_TAG,
                 "a gaps word past pf_native_gaps_e was configured");
    CHECK_EQ_INT(strategy_native_declare_subscriptions_v1(state.host, rows, DELIVERY_ROWS),
                 PF_NATIVE_E_TAG, "a gaps word past pf_native_gaps_e was declared");
    rows[2].gaps = delivery_gaps[2];
    memset(&lifecycle, 0, sizeof(lifecycle));
    lifecycle.struct_size = (uint32_t)sizeof(lifecycle);
    CHECK_EQ_INT(strategy_native_state_v1(state.host, &lifecycle), PF_NATIVE_OK,
                 "delivery-word state read");
    CHECK_EQ_INT(lifecycle.lifecycle, PF_NATIVE_LIFECYCLE_UNCONFIGURED,
                 "a refused delivery word configured or failed the host");

    /* Both values of both words, on one run. */
    CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext), PF_NATIVE_OK,
                 "the four typed rows were refused");
    CHECK_EQ_INT(strategy_native_run_v1(state.host, pf_twin_bars(NULL), DELIVERY_BARS, NULL),
                 PF_NATIVE_OK, "the delivery-word run did not complete");
    CHECK_EQ_INT(state.failures, 0, "in-callback delivery-word rows failed");
    CHECK_EQ_INT(state.calculations, DELIVERY_BARS, "the run calculated another input count");
    for (i = 0; i < DELIVERY_ROWS; ++i) {
        snprintf(what, sizeof(what), "row %u (lookahead %u, gaps %u): ", (unsigned)i,
                 (unsigned)delivery_lookahead[i], (unsigned)delivery_gaps[i]);
        if (state.deliveries[i] != DELIVERY_BUCKETS) {
            fprintf(stderr, "  %sdelivered another bucket count\n", what);
        }
        CHECK_EQ_INT(state.deliveries[i], DELIVERY_BUCKETS, "a row delivered another bucket count");
        if (state.off_input[i] != 0) {
            fprintf(stderr, "  %sa bucket rode on another input than its lookahead names\n", what);
        }
        CHECK_EQ_INT(state.off_input[i], 0, "a bucket rode on another input than its lookahead names");
        if (state.off_bucket[i] != 0) {
            fprintf(stderr, "  %sa delivered bucket is not the whole bucket\n", what);
        }
        CHECK_EQ_INT(state.off_bucket[i], 0, "a delivered bucket is not the whole bucket");
        if (state.off_presence[i] != 0) {
            fprintf(stderr, "  %sthe series answered against its gaps word\n", what);
        }
        CHECK_EQ_INT(state.off_presence[i], 0, "the series answered against its gaps word");
    }
    strategy_native_host_free(state.host);
}

/* ── A trail's arm, read back ────────────────────────────────────
 *
 * pf_native_request_v1 has always said whether a TRAIL carries an arm price
 * (`trail_has_arm_price`), but pf_native_working_v1 carried only p1 and p2,
 * so a trail with no arm and a trail armed at 0.0 read back as the same row.
 * Since lane E1 an anchored trail's absent arm is a spelling of its own,
 * which made that observable: the two legs below differ in nothing else a C
 * caller can read. The readout's appended tail carries the request's own
 * flag, and a caller compiled against the base layout is still served --
 * only as far as its own struct reaches. */

#define PRESENCE_ENTRY_BAR    3
#define PRESENCE_TRAIL_OFFSET 5.0
#define PRESENCE_ANCHOR       1.0
#define PRESENCE_SENTINEL     0xA5

typedef struct presence_state {
    pf_strategy_t host;
    int      calculations;
    int      failures;
    uint64_t entry;
    uint64_t absent;        /* anchored, arm left unwritten */
    uint64_t placeholder;   /* anchored, arm written as 0.0 */
    double   entry_fill;    /* the owner's booked fill; NaN until it lands */
    int      read_waiting;  /* 1 once the two waiting rows were told apart */
    int      read_armed;    /* 1 once both armed rows read back their level */
} presence_state;

/* The index of `incarnation` in a fresh working snapshot, or -1. */
static int presence_index(pf_strategy_t host, uint64_t incarnation) {
    pf_native_working_v1 row;
    const int n = strategy_native_working_len_v1(host);
    int i;
    for (i = 0; i < n; ++i) {
        memset(&row, 0, sizeof(row));
        row.struct_size = (uint32_t)sizeof(row);
        if (strategy_native_working_get_v1(host, i, &row) == PF_NATIVE_OK
            && row.incarnation == incarnation) {
            return i;
        }
    }
    return -1;
}

static int presence_row(pf_strategy_t host, uint64_t incarnation, pf_native_working_v1* row) {
    const int index = presence_index(host, incarnation);
    memset(row, 0, sizeof(*row));
    row->struct_size = (uint32_t)sizeof(*row);
    if (index < 0) return PF_NATIVE_E_ARGUMENT;
    return strategy_native_working_get_v1(host, index, row);
}

static int presence_on_applied(void* user, const pf_native_applied_v1* applied,
                               const pf_native_decision_v1* at) {
    presence_state* state = (presence_state*)user;
    (void)at;
    if (applied->incarnation == state->entry) state->entry_fill = applied->resolved_price;
    return 0;
}

static int presence_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    presence_state* state = (presence_state*)user;
    pf_native_request_v1 request;
    pf_native_working_v1 absent;
    pf_native_working_v1 placeholder;
    pf_native_working_v1 earlier;
    const unsigned char* bytes;
    uint64_t owner;
    int index;
    int untouched;
    int rc;
    size_t i;
    (void)bar;
    (void)at;
    ++state->calculations;

    if (state->calculations == PRESENCE_ENTRY_BAR) {
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = 1.0;
        request.label = "presence-entry";
        LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->entry, NULL)
                          == PF_NATIVE_OK, "the presence entry was refused");
        owner = state->entry;

        /* Two protective sell trails on that entry, each arming one point
         * above its fill. They differ only in how they spell the arm the
         * fill will supply: left unwritten, or written as the 0.0
         * placeholder. */
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_REDUCE;
        request.reduce_size = PF_NATIVE_REDUCE_OWNER_OPENED;
        request.trigger = PF_NATIVE_TRIGGER_TRAIL;
        request.p1 = PRESENCE_TRAIL_OFFSET;
        request.anchor = PF_NATIVE_ANCHOR_FROM_OWNER_FILL;
        request.anchor_offset = PRESENCE_ANCHOR;
        request.owner = PF_NATIVE_OWNER_WAIT_FOR_APPLIED;
        request.owner_n = 1u;
        request.owner_incarnations = &owner;
        request.label = "presence-absent";
        LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->absent, NULL)
                          == PF_NATIVE_OK, "the absent-arm anchored trail was refused");
        request.trail_has_arm_price = 1;
        request.p2 = 0.0;
        request.label = "presence-placeholder";
        LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->placeholder,
                                                NULL) == PF_NATIVE_OK,
               "the 0.0-arm anchored trail was refused");

        /* Waiting on the entry, each reads back the spelling it was
         * submitted with, and that flag is the one field telling them
         * apart. */
        LCHECK(state, presence_row(state->host, state->absent, &absent) == PF_NATIVE_OK,
               "the absent-arm trail is not a working row");
        LCHECK(state, presence_row(state->host, state->placeholder, &placeholder)
                          == PF_NATIVE_OK, "the 0.0-arm trail is not a working row");
        LCHECK(state, absent.trigger == PF_NATIVE_TRIGGER_TRAIL
                          && placeholder.trigger == PF_NATIVE_TRIGGER_TRAIL,
               "a waiting leg does not read back as a trail");
        LCHECK(state, absent.intent == placeholder.intent
                          && absent.intent_value == placeholder.intent_value
                          && absent.owner == placeholder.owner
                          && absent.trigger_state == placeholder.trigger_state
                          && absent.remaining_kind == placeholder.remaining_kind
                          && absent.p1 == PRESENCE_TRAIL_OFFSET
                          && placeholder.p1 == PRESENCE_TRAIL_OFFSET
                          && absent.p2 == 0.0 && placeholder.p2 == 0.0,
               "the two waiting trails differ in more than their arm spelling");
        LCHECK(state, absent.trail_has_arm_price == 0u,
               "the absent-arm trail reads back an arm price");
        LCHECK(state, placeholder.trail_has_arm_price == 1u,
               "the 0.0-arm trail reads back no arm price");
        LCHECK(state, absent.reserved1 == 0u && placeholder.reserved1 == 0u,
               "the tail's reserved word is not 0");
        state->read_waiting = absent.trail_has_arm_price == 0u
                              && placeholder.trail_has_arm_price == 1u;

        /* A caller compiled against the base layout sends the base length.
         * It is served, and written exactly that far: the bytes past its own
         * struct keep whatever it left there. */
        index = presence_index(state->host, state->absent);
        memset(&earlier, PRESENCE_SENTINEL, sizeof(earlier));
        earlier.struct_size = PF_NATIVE_WORKING_V1_BASE_SIZE;
        rc = strategy_native_working_get_v1(state->host, index, &earlier);
        LCHECK(state, rc == PF_NATIVE_OK, "a base-length working row was refused");
        if (rc == PF_NATIVE_OK) {
            LCHECK(state, earlier.struct_size == PF_NATIVE_WORKING_V1_BASE_SIZE,
                   "a base-length row came back with another length");
            LCHECK(state, earlier.incarnation == state->absent
                              && earlier.trigger == PF_NATIVE_TRIGGER_TRAIL
                              && earlier.p1 == PRESENCE_TRAIL_OFFSET && earlier.p2 == 0.0
                              && earlier.label != NULL
                              && strcmp(earlier.label, "presence-absent") == 0,
                   "a base-length row does not carry the base fields");
            bytes = (const unsigned char*)&earlier;
            untouched = 1;
            for (i = PF_NATIVE_WORKING_V1_BASE_SIZE; i < sizeof(earlier); ++i) {
                if (bytes[i] != PRESENCE_SENTINEL) untouched = 0;
            }
            LCHECK(state, untouched, "the runtime wrote past a base-length caller's struct");
        }

        /* Any third length is a caller this runtime cannot write. */
        memset(&earlier, 0, sizeof(earlier));
        earlier.struct_size = PF_NATIVE_WORKING_V1_BASE_SIZE + 4u;
        LCHECK(state, strategy_native_working_get_v1(state->host, index, &earlier)
                          == PF_NATIVE_E_STRUCT,
               "a third working-row length was accepted");
        return 0;
    }

    if (state->calculations == PRESENCE_ENTRY_BAR + 1) {
        /* The entry filled at this bar's open and armed both legs: the arm
         * installs fill + anchor into each definition, so both now carry the
         * same arm price and read it back the same way. */
        LCHECK(state, !isnan(state->entry_fill), "the presence entry never filled");
        LCHECK(state, presence_row(state->host, state->absent, &absent) == PF_NATIVE_OK,
               "the armed absent-arm trail is not a working row");
        LCHECK(state, presence_row(state->host, state->placeholder, &placeholder)
                          == PF_NATIVE_OK, "the armed 0.0-arm trail is not a working row");
        LCHECK(state, absent.trail_has_arm_price == 1u
                          && placeholder.trail_has_arm_price == 1u,
               "an armed trail reads back no arm price");
        LCHECK(state, absent.p2 == state->entry_fill + PRESENCE_ANCHOR
                          && placeholder.p2 == state->entry_fill + PRESENCE_ANCHOR,
               "an armed trail reads back another arm level");
        state->read_armed = absent.trail_has_arm_price == 1u
                            && placeholder.trail_has_arm_price == 1u;
    }
    return 0;
}

static void check_working_arm_presence(void) {
    presence_state state;
    pf_native_callbacks_v1 table;
    pf_native_run_spec_v1 spec = twin_spec();
    const pf_bar_t* bars;
    int n = 0;

    /* Two published working-row lengths. */
    CHECK(PF_NATIVE_WORKING_V1_BASE_SIZE < (uint32_t)sizeof(pf_native_working_v1),
          "the arm-presence tail is not past the base layout");

    memset(&state, 0, sizeof(state));
    state.entry_fill = NAN;
    table = blank_callbacks(&state);
    table.on_bar = presence_on_bar;
    table.on_applied = presence_on_applied;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "presence host create failed");
    if (!state.host) return;
    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0, "presence configure");
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, NULL), PF_NATIVE_OK,
                 "the presence run did not complete");
    CHECK_EQ_INT(state.failures, 0, "in-callback arm-presence rows failed");
    CHECK(state.read_waiting == 1, "the two waiting trails were not told apart");
    CHECK(state.read_armed == 1, "the two armed trails did not both read back their arm");
    strategy_native_host_free(state.host);
}

/* Two units open at 100. The stop and limit are ordinary orders for two
 * units each: a guard left too large can open the opposite position. */
typedef struct market_group_state {
    pf_strategy_t host;
    double side;
    uint32_t effect;
    uint64_t entry, stop, limit, close;
    int fills, failures;
} market_group_state;

static void check_group_guards(market_group_state* state, double units) {
    pf_native_working_v1 row;
    LCHECK(state, strategy_native_working_len_v1(state->host) == (units ? 2 : 0),
           "wrong number of guards");
    if (units == 0) return;
    LCHECK(state, presence_row(state->host, state->stop, &row) == PF_NATIVE_OK
                  && row.trigger == PF_NATIVE_TRIGGER_STOP
                  && row.remaining_kind == PF_NATIVE_REMAINING_UNITS
                  && row.remaining_units == units, "wrong size on the stop");
    LCHECK(state, presence_row(state->host, state->limit, &row) == PF_NATIVE_OK
                  && row.trigger == PF_NATIVE_TRIGGER_LIMIT
                  && row.remaining_kind == PF_NATIVE_REMAINING_UNITS
                  && row.remaining_units == units, "wrong size on the limit");
}

static int market_group_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    market_group_state* state = (market_group_state*)user;
    const int reduce = state->effect == PF_NATIVE_GROUP_REDUCE;
    const double side = state->side;
    pf_native_request_v1 request = blank_request();
    (void)bar;
    if (at->interval_index == 0) {
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = 2 * side;
        return strategy_native_submit_v1(state->host, &request, &state->entry, NULL);
    }
    if (at->interval_index != 1) return 0;

    /* Each member has its own cohort so the close acts on both guards. */
    request.group_kind = PF_NATIVE_GROUP_MEMBER;
    request.group_id = 7;
    request.group_effect = state->effect;
    request.group_cohort = 1;
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = -2 * side;
    request.trigger = PF_NATIVE_TRIGGER_STOP;
    request.p1 = 100 - 4 * side;
    LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->stop, NULL)
                  == PF_NATIVE_OK, "the group stop was refused");
    request.group_cohort = 2;
    request.trigger = PF_NATIVE_TRIGGER_LIMIT;
    request.p1 = 100 + 4 * side;
    LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->limit, NULL)
                  == PF_NATIVE_OK, "the group limit was refused");
    check_group_guards(state, 2);

    request.group_cohort = 3;
    request.trigger = PF_NATIVE_TRIGGER_MARKET;
    request.p1 = 0;
    request.intent = reduce ? PF_NATIVE_INTENT_REDUCE : PF_NATIVE_INTENT_FLATTEN;
    request.reduce_size = PF_NATIVE_REDUCE_EXPLICIT_UNITS;
    request.intent_value = reduce ? 1 : 0;
    return strategy_native_submit_v1(state->host, &request, &state->close, NULL);
}

static int market_group_on_applied(void* user, const pf_native_applied_v1* fill,
                                   const pf_native_decision_v1* at) {
    market_group_state* state = (market_group_state*)user;
    const int reduce = state->effect == PF_NATIVE_GROUP_REDUCE;
    ++state->fills;
    if (state->fills == 1) {
        LCHECK(state, fill->incarnation == state->entry && fill->resolved_price == 100
                      && fill->opened_units == 2 * state->side, "expected two units at 100");
    } else if (state->fills == 2) {
        /* Both openings are 100. Cancel closes both units and removes both
         * guards. Reduce closes one, leaving 2 - 1 = 1 on each guard. */
        LCHECK(state, fill->incarnation == state->close && at->interval_index == 2
                      && fill->resolved_price == 100 && fill->opened_units == 0
                      && fill->closed_units == (reduce ? 1 : 2), "wrong market close");
        check_group_guards(state, reduce ? 1 : 0);
    } else {
        /* The stop four points away closes the last unit, leaving 1 - 1 = 0. */
        LCHECK(state, reduce && fill->incarnation == state->stop && at->interval_index == 3
                      && fill->resolved_price == 100 - 4 * state->side
                      && fill->closed_units == 1 && fill->opened_units == 0,
               "only the reduced stop should trade, without reversing");
    }
    return 0;
}

static void check_market_group_close(void) {
    static const uint32_t effects[] = {PF_NATIVE_GROUP_CANCEL, PF_NATIVE_GROUP_REDUCE};
    int side, i;
    for (side = 1; side >= -1; side -= 2) {
        for (i = 0; i < 2; ++i) {
            market_group_state state = {0};
            pf_native_callbacks_v1 table = blank_callbacks(&state);
            pf_native_run_spec_v1 spec = twin_spec();
            /* After the close, open at the stop, go one point beyond it,
             * then open at the limit. Mirror both prices for a short. */
            const double stop = 100 - 4 * side, limit = 100 + 4 * side;
            const pf_bar_t bars[] = {
                {100, 100, 100, 100, 1, 0},
                {100, 100, 100, 100, 1, 300000},
                {100, 100, 100, 100, 1, 600000},
                {stop, side > 0 ? stop : stop + 1, side > 0 ? stop - 1 : stop, stop, 1, 900000},
                {limit, limit, limit, limit, 1, 1200000},
            };
            double units = NAN;
            state.side = side;
            state.effect = effects[i];
            table.on_bar = market_group_on_bar;
            table.on_applied = market_group_on_applied;
            state.host = strategy_native_host_create_v1(&table);
            CHECK(state.host != NULL, "could not create the group host");
            if (!state.host) return;
            CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), PF_NATIVE_OK,
                         "could not configure the group host");
            CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, 5, NULL), PF_NATIVE_OK,
                         "the group run did not complete");
            CHECK_EQ_INT(state.failures, 0, "the market close left the wrong guards");
            /* Entry and close, plus the stop only after a partial close. */
            CHECK_EQ_INT(state.fills, state.effect == PF_NATIVE_GROUP_REDUCE ? 3 : 2,
                         "unexpected number of group fills");
            CHECK(strategy_native_position_v1(state.host, &units, NULL, NULL) == PF_NATIVE_OK
                  && units == 0, "a guard opened the opposite position");
            CHECK_EQ_INT(strategy_native_working_len_v1(state.host), 0, "a guard survived");
            strategy_native_host_free(state.host);
        }
    }
}

/* ── The run specifications' enum-valued words (lane E22) ───────────
 *
 * Eight words of the two run specifications hold a value of a C enumeration
 * named after the kernel rule it selects: the base spec's `fee_kind`
 * (pf_native_fee_kind_t), `close_execution` (pf_native_close_execution_t) and
 * `allowed_open_directions` (pf_native_open_directions_t), and the
 * extension's `report_policy` (pf_native_report_policy_t), `price_grid`
 * (pf_native_price_grid_t), `grid_rounding` (pf_native_grid_rounding_t),
 * `calculation` (pf_native_calc_trigger_t) and `open_bar_view`
 * (pf_native_open_bar_view_t). They are the same uint32_t words at the
 * same offsets, accepted and refused exactly as before. One scenario per word
 * runs every value and reads, from C alone, the rule that value selects; one
 * past the end of each enumeration is PF_NATIVE_E_TAG on a fresh handle,
 * which stays Unconfigured and then configures with the word restored. */

#define WORD_FEE        1.0   /* fee_value under every fee kind */
#define WORD_UNITS      2.0   /* the fee scenario's position */

typedef struct word_step {
    int      calculation;   /* 1-based: the step runs in that close calculation */
    uint32_t intent;
    double   value;
} word_step;

typedef struct word_state {
    pf_strategy_t    host;
    const word_step* steps;
    int              n_steps;
    int              calculations;
    int              failures;
    int              fills;
    int              first_fill_interval;  /* the decision's script interval, first fill */
    int              long_openings;
    int              short_openings;
    int              bar_opens;
    int              complete_opens;    /* on_bar_open was handed the whole script bar */
    int              open_only_opens;   /* on_bar_open was handed H = L = C = open, no volume */
    int              recalculations[4]; /* on_recalculate calls, by pf_native_calc_reason_t */
    int              marks_every;       /* a report point behind every n-th calculation; 0: none */
    int              mark_status;       /* what the last of those calls answered */
    int              margin_calls;      /* notices of a margin call */
} word_state;

static pf_native_run_spec_ext_v1 word_ext(uint32_t present_mask) {
    pf_native_run_spec_ext_v1 ext;
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = present_mask;
    return ext;
}

static uint32_t word_lifecycle(pf_strategy_t host) {
    pf_native_state_v1 lifecycle;
    memset(&lifecycle, 0, sizeof(lifecycle));
    lifecycle.struct_size = (uint32_t)sizeof(lifecycle);
    CHECK_EQ_INT(strategy_native_state_v1(host, &lifecycle), PF_NATIVE_OK, "word state read");
    return lifecycle.lifecycle;
}

/* `word` points into `spec` or `ext`. One past the end of its enumeration is
 * the tag error; the refused configure leaves the handle Unconfigured, and the
 * same handle then configures with the word restored.
 *
 * A base-spec word is also read by strategy_configure_native_v1, which has
 * no boundary refusal of its own: the word reaches the kernel's validation,
 * which rejects the spec and, as it does for every spec it rejects, fails
 * the host. That entry point answers its one failure, -1, on a fresh handle
 * that is then Failed -- pinned here so the asymmetry cannot move quietly. */
static int configure_past_refusal(pf_strategy_t host, pf_native_run_spec_v1* spec,
                                  pf_native_run_spec_ext_v1* ext, uint32_t* word,
                                  uint32_t past_end, int base_word, const char* what) {
    const uint32_t kept = *word;
    *word = past_end;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, spec, ext), PF_NATIVE_E_TAG, what);
    CHECK_EQ_INT(word_lifecycle(host), PF_NATIVE_LIFECYCLE_UNCONFIGURED,
                 "a refused word configured or failed the host");
    if (base_word) {
        pf_native_callbacks_v1 table = blank_callbacks(NULL);
        pf_strategy_t fresh = strategy_native_host_create_v1(&table);
        CHECK(fresh != NULL, "word-refusal host create failed");
        if (fresh) {
            CHECK_EQ_INT(strategy_configure_native_v1(fresh, spec), -1, what);
            CHECK_EQ_INT(word_lifecycle(fresh), PF_NATIVE_LIFECYCLE_FAILED,
                         "configure_native_v1 did not fail the host its kernel refused");
            strategy_native_host_free(fresh);
        }
    }
    *word = kept;
    return strategy_configure_native_ext_v1(host, spec, ext);
}

static void word_run_steps(word_state* state) {
    pf_native_request_v1 request;
    int i;
    ++state->calculations;
    for (i = 0; i < state->n_steps; ++i) {
        if (state->steps[i].calculation != state->calculations) continue;
        request = blank_request();
        request.intent = state->steps[i].intent;
        request.intent_value = state->steps[i].value;
        request.label = "word-step";
        LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL)
                          == PF_NATIVE_OK, "a word-scenario command was refused");
    }
}

static int word_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    word_state* state = (word_state*)user;
    (void)at;
    word_run_steps(state);
    if (state->marks_every && state->calculations % state->marks_every == 0)
        state->mark_status = strategy_native_mark_report_point_v1(state->host, bar->timestamp);
    return 0;
}

static int word_on_applied(void* user, const pf_native_applied_v1* applied,
                           const pf_native_decision_v1* at) {
    word_state* state = (word_state*)user;
    if (state->fills++ == 0) state->first_fill_interval = at->interval_index;
    if (applied->opened_units > 0.0) ++state->long_openings;
    if (applied->opened_units < 0.0) ++state->short_openings;
    return 0;
}

static int word_on_margin_call(void* user, const pf_native_event_v1* call) {
    word_state* state = (word_state*)user;
    pf_native_margin_call_v1 whole;
    LCHECK(state, call->kind == PF_NATIVE_EVENT_MARGIN_CALL,
           "the notice of a margin call has another event's row");
    /* The calls count from 0, also where the program gives them a label of its own. */
    memset(&whole, 0, sizeof(whole));
    whole.struct_size = (uint32_t)sizeof(whole);
    LCHECK(state, strategy_native_margin_call_v1(state->host, call->ordinal, &whole) == PF_NATIVE_OK
                      && whole.number == (uint64_t)state->margin_calls,
           "a margin call has another number");
    ++state->margin_calls;
    return 0;
}

/* A fresh host driven by `steps` from on_bar, with on_applied recording. */
static pf_strategy_t word_host(word_state* state, const word_step* steps, int n_steps) {
    pf_native_callbacks_v1 table;
    memset(state, 0, sizeof(*state));
    state->steps = steps;
    state->n_steps = n_steps;
    state->first_fill_interval = -1;
    table = blank_callbacks(state);
    table.on_bar = word_on_bar;
    table.on_applied = word_on_applied;
    table.on_margin_call = word_on_margin_call;
    state->host = strategy_native_host_create_v1(&table);
    CHECK(state->host != NULL, "word host create failed");
    return state->host;
}

/* A base-spec word is read by both entry points that take the base spec:
 * `entry` 0 is strategy_configure_native_v1 (0 on success, like PF_NATIVE_OK),
 * 1 is strategy_configure_native_ext_v1 with no extension block. The first
 * value's ext run also carries the refusal. */
static int configure_base_word(word_state* state, pf_native_run_spec_v1* spec, uint32_t* word,
                               uint32_t past_end, int entry, int first, const char* what) {
    pf_native_run_spec_ext_v1 ext = word_ext(0u);
    if (entry == 0) return strategy_configure_native_v1(state->host, spec);
    if (first) return configure_past_refusal(state->host, spec, &ext, word, past_end, 1, what);
    return strategy_configure_native_ext_v1(state->host, spec, &ext);
}

/* --- fee_kind: what one execution costs --- */

static const word_step fee_steps[] = {
    {3, PF_NATIVE_INTENT_TRANSACT, WORD_UNITS},   /* fills at the fourth open, 103 */
    {6, PF_NATIVE_INTENT_FLATTEN, 0.0}};          /* fills at the seventh open, 106 */

static void check_fee_kind_word(void) {
    static const pf_native_fee_kind_t kinds[] = {
        PF_NATIVE_FEE_PERCENT, PF_NATIVE_FEE_CASH_PER_UNIT, PF_NATIVE_FEE_CASH_PER_EXECUTION};
    const double entry_price = 103.0;
    const double exit_price = 106.0;
    word_state state;
    pf_report_t report;
    int k;
    int entry;

    for (k = 0; k < 3; ++k) {
        for (entry = 0; entry < 2; ++entry) {
            pf_native_run_spec_v1 spec = twin_spec();
            double want = 0.0;
            spec.session_key = "native-c-api-word-fee-kind";
            spec.fee_kind = kinds[k];
            spec.fee_value = WORD_FEE;
            if (!word_host(&state, fee_steps, 2)) return;
            CHECK_EQ_INT(configure_base_word(&state, &spec, &spec.fee_kind,
                                             PF_NATIVE_FEE_CASH_PER_EXECUTION + 1u, entry, k == 0,
                                             "a fee kind past pf_native_fee_kind_e was accepted"),
                         PF_NATIVE_OK, "a typed fee kind was refused");
            memset(&report, 0, sizeof(report));
            CHECK_EQ_INT(strategy_native_run_v1(state.host, pf_twin_bars(NULL), TWIN_BARS, &report),
                         PF_NATIVE_OK, "the fee-kind run did not complete");
            CHECK_EQ_INT(state.failures, 0, "in-callback fee-kind rows failed");
            switch (kinds[k]) {
            case PF_NATIVE_FEE_PERCENT:
                /* abs(units) x price x point_value x account_fx x fee / 100, per execution */
                want = WORD_UNITS * entry_price * WORD_FEE / 100.0
                       + WORD_UNITS * exit_price * WORD_FEE / 100.0;
                break;
            case PF_NATIVE_FEE_CASH_PER_UNIT:
                want = 2.0 * WORD_UNITS * WORD_FEE;
                break;
            case PF_NATIVE_FEE_CASH_PER_EXECUTION:
                want = 2.0 * WORD_FEE;
                break;
            }
            CHECK_EQ_INT(report.total_trades, 1, "the fee-kind run closed another trade count");
            if (report.total_trades == 1) {
                CHECK(report.trades[0].entry_price == entry_price
                          && report.trades[0].exit_price == exit_price
                          && report.trades[0].qty == WORD_UNITS,
                      "the fee-kind trade is not the scripted one");
                if (fabs(report.trades[0].commission - want) > 1e-9) {
                    fprintf(stderr, "  fee kind %u, entry %d: commission %.12g, want %.12g\n",
                            (unsigned)kinds[k], entry, report.trades[0].commission, want);
                }
                CHECK(fabs(report.trades[0].commission - want) <= 1e-9,
                      "a fee kind charged another rule's commission");
            }
            strategy_native_report_free_v1(&report);
            strategy_native_host_free(state.host);
        }
    }
}

/* --- close_execution: where a close-calculation order may first match --- */

static const word_step close_steps[] = {{3, PF_NATIVE_INTENT_TRANSACT, 1.0}};

static void check_close_execution_word(void) {
    static const pf_native_close_execution_t rules[] = {
        PF_NATIVE_CLOSE_EXECUTION_NEXT_ELIGIBLE_POINT,
        PF_NATIVE_CLOSE_EXECUTION_AFTER_CALCULATION};
    word_state state;
    int k;
    int entry;

    for (k = 0; k < 2; ++k) {
        for (entry = 0; entry < 2; ++entry) {
            pf_native_run_spec_v1 spec = twin_spec();
            /* The order is born in the third close calculation, script bar 2:
             * NEXT_ELIGIBLE_POINT waits for bar 3's open, AFTER_CALCULATION
             * matches at bar 2's own modeled close. */
            const int want = rules[k] == PF_NATIVE_CLOSE_EXECUTION_AFTER_CALCULATION ? 2 : 3;
            spec.session_key = "native-c-api-word-close-execution";
            spec.close_execution = rules[k];
            if (!word_host(&state, close_steps, 1)) return;
            CHECK_EQ_INT(configure_base_word(&state, &spec, &spec.close_execution,
                                             PF_NATIVE_CLOSE_EXECUTION_AFTER_CALCULATION + 1u,
                                             entry, k == 0,
                                             "a close execution past its enumeration was accepted"),
                         PF_NATIVE_OK, "a typed close execution was refused");
            CHECK_EQ_INT(strategy_native_run_v1(state.host, pf_twin_bars(NULL), TWIN_BARS, NULL),
                         PF_NATIVE_OK, "the close-execution run did not complete");
            CHECK_EQ_INT(state.failures, 0, "in-callback close-execution rows failed");
            CHECK_EQ_INT(state.fills, 1, "the close-execution run filled another count");
            CHECK_EQ_INT(state.first_fill_interval, want,
                         "a close-calculation order matched where another rule would");
            strategy_native_host_free(state.host);
        }
    }
}

/* --- allowed_open_directions: which openings the run admits --- */

static const word_step direction_steps[] = {
    {3, PF_NATIVE_INTENT_TRANSACT, 1.0},    /* a long opening */
    {6, PF_NATIVE_INTENT_FLATTEN, 0.0},
    {9, PF_NATIVE_INTENT_TRANSACT, -1.0},   /* a short opening */
    {12, PF_NATIVE_INTENT_FLATTEN, 0.0}};

/* Walks the whole event history a page at a time and answers how many
 * events are of `kind`, copying the first `cap` of them into `out`. */
static int page_events(pf_strategy_t host, uint32_t kind, pf_native_event_v1* out, int cap) {
    static pf_native_event_v1 page[32];
    uint64_t cursor = 0;
    int count = 0;
    int written;
    int i;
    for (;;) {
        memset(page, 0, sizeof(page));
        written = strategy_native_events_v1(host, cursor, page, 32);
        CHECK(written >= 0, "a word scenario's event history did not read");
        if (written <= 0) break;
        for (i = 0; i < written; ++i) {
            if (page[i].kind != kind) continue;
            if (count < cap) out[count] = page[i];
            ++count;
        }
        cursor = page[written - 1].ordinal;
    }
    return count;
}

static int count_events(pf_strategy_t host, uint32_t kind) {
    return page_events(host, kind, NULL, 0);
}

static void check_open_directions_word(void) {
    static const pf_native_open_directions_t admitted[] = {
        PF_NATIVE_OPEN_DIRECTIONS_NONE, PF_NATIVE_OPEN_DIRECTIONS_LONG,
        PF_NATIVE_OPEN_DIRECTIONS_SHORT, PF_NATIVE_OPEN_DIRECTIONS_BOTH};
    word_state state;
    int k;
    int entry;

    for (k = 0; k < 4; ++k) {
        for (entry = 0; entry < 2; ++entry) {
            pf_native_run_spec_v1 spec = twin_spec();
            const int want_long = admitted[k] == PF_NATIVE_OPEN_DIRECTIONS_LONG
                                  || admitted[k] == PF_NATIVE_OPEN_DIRECTIONS_BOTH;
            const int want_short = admitted[k] == PF_NATIVE_OPEN_DIRECTIONS_SHORT
                                   || admitted[k] == PF_NATIVE_OPEN_DIRECTIONS_BOTH;
            spec.session_key = "native-c-api-word-open-directions";
            spec.allowed_open_directions = admitted[k];
            if (!word_host(&state, direction_steps, 4)) return;
            CHECK_EQ_INT(configure_base_word(&state, &spec, &spec.allowed_open_directions,
                                             PF_NATIVE_OPEN_DIRECTIONS_BOTH + 1u, entry, k == 0,
                                             "an opening mask past its enumeration was accepted"),
                         PF_NATIVE_OK, "a typed opening mask was refused");
            CHECK_EQ_INT(strategy_native_run_v1(state.host, pf_twin_bars(NULL), TWIN_BARS, NULL),
                         PF_NATIVE_OK, "the open-directions run did not complete");
            CHECK_EQ_INT(state.failures, 0, "in-callback open-directions rows failed");
            CHECK_EQ_INT(state.long_openings, want_long, "a long opening met another rule");
            CHECK_EQ_INT(state.short_openings, want_short, "a short opening met another rule");
            /* A refused opening is a match rejection, not a silent drop. */
            CHECK_EQ_INT(count_events(state.host, PF_NATIVE_EVENT_MATCH_REJECTED) > 0,
                         !(want_long && want_short),
                         "an opening was match-rejected against its direction mask");
            strategy_native_host_free(state.host);
        }
    }
}

/* --- report_policy: who records the per-bar report series --- */

static void check_report_policy_word(void) {
    static const pf_native_report_policy_t policies[] = {
        PF_NATIVE_REPORT_HOST_RECORDED, PF_NATIVE_REPORT_KERNEL_RECORDED,
        PF_NATIVE_REPORT_KERNEL_RECORDED_AT_HOST_MARKS};
    /* Two units bought at 103 and sold at 106. The points stand behind bars 2,
     * 4, 6 and 8, which close at 102, 104, 106 and 108. */
    static const double equity[] = {10000.0, 10002.0, 10006.0, 10006.0};
    static const double open_profit[] = {0.0, 2.0, 6.0, 0.0};
    const pf_bar_t* bars = pf_twin_bars(NULL);
    word_state state;
    pf_report_t report;
    int rc;
    int k;
    int i;

    for (k = 0; k < 3; ++k) {
        const int at_marks = policies[k] == PF_NATIVE_REPORT_KERNEL_RECORDED_AT_HOST_MARKS;
        pf_native_run_spec_v1 spec = twin_spec();
        pf_native_run_spec_ext_v1 ext = word_ext(PF_NATIVE_SPEC_EXT_REPORT);
        spec.session_key = "native-c-api-word-report-policy";
        ext.report_policy = policies[k];
        if (!word_host(&state, fee_steps, 2)) return;
        state.marks_every = 2;
        if (k == 0) {
            rc = configure_past_refusal(state.host, &spec, &ext, &ext.report_policy,
                                        PF_NATIVE_REPORT_KERNEL_RECORDED_AT_HOST_MARKS + 1u, 0,
                                        "a report policy past its enumeration was accepted");
        } else {
            rc = strategy_configure_native_ext_v1(state.host, &spec, &ext);
        }
        CHECK_EQ_INT(rc, PF_NATIVE_OK, "a typed report policy was refused");
        memset(&report, 0, sizeof(report));
        CHECK_EQ_INT(strategy_native_run_v1(state.host, pf_twin_bars(NULL), TWIN_BARS, &report),
                     PF_NATIVE_OK, "the report-policy run did not complete");
        CHECK_EQ_INT(state.failures, 0, "in-callback report-policy rows failed");
        CHECK_EQ_INT(report.script_bars_processed, TWIN_BARS,
                     "the report-policy run calculated another bar count");
        /* HOST_RECORDED leaves the series to the host, which records nothing
         * here; KERNEL_RECORDED marks one point per script calculation; the
         * third policy marks where the host asks, here at every second one. */
        CHECK_EQ_INT(report.equity_curve_len,
                     at_marks ? TWIN_BARS / 2
                     : policies[k] == PF_NATIVE_REPORT_KERNEL_RECORDED ? TWIN_BARS : 0,
                     "a report policy recorded another rule's series");
        CHECK_EQ_INT(state.mark_status, at_marks ? PF_NATIVE_OK : PF_NATIVE_E_STATE,
                     "a host's report point met another policy's answer");
        if (at_marks && report.equity_curve_len == TWIN_BARS / 2) {
            for (i = 0; i < 4; ++i) {
                CHECK(report.equity_curve[i].time_ms == bars[2 * i + 1].timestamp
                          && report.equity_curve[i].equity == equity[i]
                          && report.equity_curve[i].open_profit == open_profit[i],
                      "a host's report point is not the account at its bar's close");
            }
        }
        strategy_native_report_free_v1(&report);
        CHECK_EQ_INT(strategy_native_mark_report_point_v1(state.host, bars[0].timestamp),
                     PF_NATIVE_E_STATE, "a report point was marked behind the run");
        strategy_native_host_free(state.host);
    }
    CHECK_EQ_INT(strategy_native_mark_report_point_v1(NULL, 0), PF_NATIVE_E_HANDLE,
                 "a report point was marked on a NULL handle");
}

/* --- report_options: when the report measures the equity, and when an entry's
 * fee counts in it --- */

/* Ten units bought at the second open for a fee of 10 and held to the end. That
 * bar falls from 100 to 90 and closes at 100 again. */
static void check_report_options_word(void) {
    static const word_step buy[] = {{1, PF_NATIVE_INTENT_TRANSACT, 10.0}};
    static const pf_bar_t tape[] = {
        {100.0, 100.0, 100.0, 100.0, 1.0, 0},
        {100.0, 100.0,  90.0, 100.0, 1.0, 300000},
        {100.0, 100.0, 100.0, 100.0, 1.0, 600000}};
    static const struct {
        uint32_t options;
        double   drawdown;
        double   paid;      /* what the report takes off for the fee */
    } rows[] = {
        {0u, 0.0, 0.0},
        {PF_NATIVE_REPORT_EVERY_LOOK, 10.0 * 10.0, 0.0},
        {PF_NATIVE_REPORT_ENTRY_FEE_WHEN_PAID, 10.0, 10.0},
        {PF_NATIVE_REPORT_EVERY_LOOK | PF_NATIVE_REPORT_ENTRY_FEE_WHEN_PAID,
         10.0 + 10.0 * 10.0, 10.0}};
    word_state state;
    pf_report_t report;
    int rc;
    int k;

    CHECK_EQ_INT(PF_NATIVE_SPEC_EXT_REPORT_OPTIONS, 1u << 14,
                 "the report options' mask bit moved");
    for (k = 0; k < 4; ++k) {
        pf_native_run_spec_v1 spec = twin_spec();
        pf_native_run_spec_ext_v1 ext =
            word_ext(PF_NATIVE_SPEC_EXT_REPORT | PF_NATIVE_SPEC_EXT_REPORT_OPTIONS);
        spec.session_key = "native-c-api-word-report-options";
        spec.fee_kind = PF_NATIVE_FEE_CASH_PER_EXECUTION;
        spec.fee_value = 10.0;
        ext.report_policy = PF_NATIVE_REPORT_KERNEL_RECORDED;
        ext.report_options = rows[k].options;
        if (!word_host(&state, buy, 1)) return;
        if (k == 0) {
            ext.struct_size = PF_NATIVE_RUN_SPEC_EXT_V1_TOLERANCE_SIZE;
            CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext),
                         PF_NATIVE_E_STRUCT,
                         "report options were accepted from an earlier layout");
            ext.struct_size = (uint32_t)sizeof(ext);
            rc = configure_past_refusal(state.host, &spec, &ext, &ext.report_options,
                                        PF_NATIVE_REPORT_ENTRY_FEE_WHEN_PAID << 1, 0,
                                        "an unknown report option was accepted");
        } else {
            rc = strategy_configure_native_ext_v1(state.host, &spec, &ext);
        }
        CHECK_EQ_INT(rc, PF_NATIVE_OK, "typed report options were refused");
        memset(&report, 0, sizeof(report));
        CHECK_EQ_INT(strategy_native_run_v1(state.host, tape, 3, &report), PF_NATIVE_OK,
                     "the report-options run did not complete");
        CHECK_EQ_INT(state.failures, 0, "in-callback report-options rows failed");
        CHECK(report.metrics.equity.max_equity_drawdown == rows[k].drawdown,
              "a report option measured another drawdown");
        CHECK(report.net_profit == -rows[k].paid
                  && report.metrics.all.net_profit == -rows[k].paid
                  && report.metrics.all.commission_paid == rows[k].paid,
              "a report option counted another fee in the totals");
        CHECK_EQ_INT(report.equity_curve_len, 3, "a report option changed the points' number");
        if (report.equity_curve_len == 3) {
            CHECK(report.equity_curve[0].equity == 10000.0
                      && report.equity_curve[1].equity == 10000.0 - rows[k].paid
                      && report.equity_curve[2].equity == 10000.0 - rows[k].paid,
                  "a report option counted another fee in the points");
        }
        strategy_native_report_free_v1(&report);
        strategy_native_host_free(state.host);
    }
}

/* --- ten_digit_money: whether money is rounded --- */

/* One unit bought at the second open and sold at the third, both at 100. Each of
 * the two fills costs 1.23456789012. */
static void check_ten_digit_money_word(void) {
    static const word_step trade[] = {{1, PF_NATIVE_INTENT_TRANSACT, 1.0},
                                      {2, PF_NATIVE_INTENT_TRANSACT, -1.0}};
    static const pf_bar_t tape[] = {
        {100.0, 100.0, 100.0, 100.0, 1.0, 0},
        {100.0, 100.0, 100.0, 100.0, 1.0, 300000},
        {100.0, 100.0, 100.0, 100.0, 1.0, 600000}};
    static const struct {
        uint32_t mask;
        uint32_t word;
        double   fee;       /* what one fill is booked with */
    } rows[] = {
        {0u, 1u, 1.23456789012},  /* without the bit nobody reads the word */
        {PF_NATIVE_SPEC_EXT_TEN_DIGIT_MONEY, 0u, 1.23456789012},
        {PF_NATIVE_SPEC_EXT_TEN_DIGIT_MONEY, 1u, 1.23456789}};
    word_state state;
    pf_report_t report;
    int rc;
    int k;

    CHECK_EQ_INT(PF_NATIVE_SPEC_EXT_TEN_DIGIT_MONEY, 1u << 16, "the money word's mask bit moved");
    for (k = 0; k < 3; ++k) {
        pf_native_run_spec_v1 spec = twin_spec();
        pf_native_run_spec_ext_v1 ext = word_ext(rows[k].mask);
        spec.session_key = "native-c-api-word-ten-digit-money";
        spec.fee_kind = PF_NATIVE_FEE_CASH_PER_EXECUTION;
        spec.fee_value = 1.23456789012;
        ext.ten_digit_money = rows[k].word;
        if (!word_host(&state, trade, 2)) return;
        if (rows[k].mask) {
            ext.struct_size = PF_NATIVE_RUN_SPEC_EXT_V1_TOLERANCE_SIZE;
            CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext),
                         PF_NATIVE_E_STRUCT, "the money word was accepted from an earlier layout");
            ext.struct_size = (uint32_t)sizeof(ext);
            rc = configure_past_refusal(state.host, &spec, &ext, &ext.ten_digit_money, 2u, 0,
                                        "a money word of 2 was accepted");
        } else {
            rc = strategy_configure_native_ext_v1(state.host, &spec, &ext);
        }
        CHECK_EQ_INT(rc, PF_NATIVE_OK, "a money word was refused");
        memset(&report, 0, sizeof(report));
        CHECK_EQ_INT(strategy_native_run_v1(state.host, tape, 3, &report), PF_NATIVE_OK,
                     "the money run did not complete");
        CHECK_EQ_INT(state.failures, 0, "in-callback money rows failed");
        CHECK_EQ_INT(report.total_trades, 1, "the money run closed another number of trades");
        if (report.total_trades == 1) {
            CHECK(report.trades[0].entry_commission == rows[k].fee
                      && report.trades[0].commission == 2.0 * rows[k].fee
                      && report.trades[0].pnl == -2.0 * rows[k].fee,
                  "a trade carries a fee of other digits");
        }
        strategy_native_report_free_v1(&report);
        strategy_native_host_free(state.host);
    }
}

/* --- margin_call_covers_cost: whether a margin call also covers what it costs --- */

/* Twenty units bought at 100 from 1200. Half of their worth is required and every
 * fill costs 8. At 64 the money is 1200 - 8 - 20 * 36 = 472 against 640, and a unit
 * gives back 32.
 *   (168 + 8) / 32 = 5.5, and nothing is missing behind it.
 *   168 / 32 = 5.25, and the next look finds the fee of 8 missing. */
static void check_margin_call_cost_word(void) {
    static const word_step buy[] = {{1, PF_NATIVE_INTENT_TRANSACT, 20.0}};
    static const pf_bar_t tape[] = {
        {100.0, 100.0, 100.0, 100.0, 1.0, 0},
        {100.0, 100.0, 100.0, 100.0, 1.0, 300000},
        { 64.0,  64.0,  64.0,  64.0, 1.0, 600000},
        { 64.0,  64.0,  64.0,  64.0, 1.0, 900000}};
    static const struct {
        uint32_t mask;
        uint32_t word;
        double   units;     /* what the first call sells */
        int      alone;     /* no second call behind it */
    } rows[] = {
        {0u, 0u, 5.5, 1},  /* without the bit nobody reads the word */
        {PF_NATIVE_SPEC_EXT_MARGIN_CALL_COVERS_COST, 1u, 5.5, 1},
        {PF_NATIVE_SPEC_EXT_MARGIN_CALL_COVERS_COST, 0u, 5.25, 0}};
    word_state state;
    pf_report_t report;
    int rc;
    int k;

    CHECK_EQ_INT(PF_NATIVE_SPEC_EXT_MARGIN_CALL_COVERS_COST, 1u << 17,
                 "the call-cost word's mask bit moved");
    for (k = 0; k < 3; ++k) {
        pf_native_run_spec_v1 spec = twin_spec();
        pf_native_run_spec_ext_v1 ext = word_ext(PF_NATIVE_SPEC_EXT_MARGIN | rows[k].mask);
        spec.session_key = "native-c-api-word-margin-call-cost";
        spec.initial_capital = 1200.0;
        spec.fee_kind = PF_NATIVE_FEE_CASH_PER_EXECUTION;
        spec.fee_value = 8.0;
        ext.margin_has_maintenance_long = ext.margin_has_maintenance_short = 1u;
        ext.margin_maintenance_long = ext.margin_maintenance_short = 0.5;
        ext.margin_call_multiple = 1.0;
        ext.margin_call_covers_cost = rows[k].word;
        if (!word_host(&state, buy, 1)) return;
        if (rows[k].mask) {
            ext.struct_size = PF_NATIVE_RUN_SPEC_EXT_V1_TOLERANCE_SIZE;
            CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext),
                         PF_NATIVE_E_STRUCT, "the call-cost word was accepted from an earlier layout");
            ext.struct_size = (uint32_t)sizeof(ext);
            rc = configure_past_refusal(state.host, &spec, &ext, &ext.margin_call_covers_cost, 2u, 0,
                                        "a call-cost word of 2 was accepted");
        } else {
            rc = strategy_configure_native_ext_v1(state.host, &spec, &ext);
        }
        CHECK_EQ_INT(rc, PF_NATIVE_OK, "a call-cost word was refused");
        memset(&report, 0, sizeof(report));
        CHECK_EQ_INT(strategy_native_run_v1(state.host, tape, 4, &report), PF_NATIVE_OK,
                     "the call-cost run did not complete");
        CHECK_EQ_INT(state.failures, 0, "in-callback call-cost rows failed");
        /* The entry is the first fill. */
        CHECK((state.fills == 2) == rows[k].alone, "the run made another number of margin calls");
        CHECK(report.trades_len > 0 && report.trades[0].qty == rows[k].units,
              "the first margin call sold another number of units");
        strategy_native_report_free_v1(&report);
        strategy_native_host_free(state.host);
    }
}

/* --- order_rules: one bit for each rule that differs between brokers --- */

/* A long needs half of its worth as margin. A short has none: its opening fraction is 0, and so
 * is its maintenance, which is set. One unit is sold at the second open. Only
 * PF_NATIVE_ORDER_RULE_FREE_SIDE_SHUT refuses that fill. */
static void check_order_rules_word(void) {
    static const word_step sell[] = {{1, PF_NATIVE_INTENT_TRANSACT, -1.0}};
    static const pf_bar_t tape[] = {
        {100.0, 100.0, 100.0, 100.0, 1.0, 0},
        {100.0, 100.0, 100.0, 100.0, 1.0, 300000},
        {100.0, 100.0, 100.0, 100.0, 1.0, 600000}};
    /* The last word of pf_native_order_rule_e in native_c_api.h. */
    static const uint32_t beyond = PF_NATIVE_ORDER_RULE_FILLS_TOLD_AT_NEXT_PRICE << 1;
    static const struct {
        uint32_t mask;
        uint32_t rules;
        int      fills;
    } rows[] = {
        {0u, PF_NATIVE_ORDER_RULE_FREE_SIDE_SHUT, 1},  /* without the bit nobody reads the word */
        {PF_NATIVE_SPEC_EXT_ORDER_RULES, 0u, 1},
        {PF_NATIVE_SPEC_EXT_ORDER_RULES, PF_NATIVE_ORDER_RULE_FREE_SIDE_SHUT, 0},
        {PF_NATIVE_SPEC_EXT_ORDER_RULES,
         (PF_NATIVE_ORDER_RULE_FILLS_TOLD_AT_NEXT_PRICE << 1) - 1u - PF_NATIVE_ORDER_RULE_FREE_SIDE_SHUT, 1}};
    word_state state;
    int rc;
    int k;

    CHECK_EQ_INT(PF_NATIVE_SPEC_EXT_ORDER_RULES, 1u << 18, "the order rules' mask bit moved");
    for (k = 0; k < 4; ++k) {
        pf_native_run_spec_v1 spec = twin_spec();
        pf_native_run_spec_ext_v1 ext = word_ext(PF_NATIVE_SPEC_EXT_MARGIN | rows[k].mask);
        spec.session_key = "native-c-api-word-order-rules";
        ext.margin_initial_long = 0.5;
        ext.margin_has_maintenance_short = 1u;
        ext.margin_maintenance_short = 0.0;
        ext.margin_call_multiple = 1.0;
        ext.order_rules = rows[k].rules;
        if (!word_host(&state, sell, 1)) return;
        if (rows[k].mask) {
            ext.struct_size = PF_NATIVE_RUN_SPEC_EXT_V1_TOLERANCE_SIZE;
            CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext),
                         PF_NATIVE_E_STRUCT, "order rules were accepted from an earlier layout");
            ext.struct_size = (uint32_t)sizeof(ext);
            rc = configure_past_refusal(state.host, &spec, &ext, &ext.order_rules, beyond, 0,
                                        "an unknown order rule was accepted");
        } else {
            rc = strategy_configure_native_ext_v1(state.host, &spec, &ext);
        }
        CHECK_EQ_INT(rc, PF_NATIVE_OK, "order rules were refused");
        CHECK_EQ_INT(strategy_native_run_v1(state.host, tape, 3, NULL), PF_NATIVE_OK,
                     "the order-rules run did not complete");
        CHECK_EQ_INT(state.failures, 0, "in-callback order-rules rows failed");
        CHECK_EQ_INT(state.fills, rows[k].fills, "the order rules let another number of orders fill");
        strategy_native_host_free(state.host);
    }
}

/* --- margin_liquidation_label / margin_liquidation_comment: a margin call's own names --- */

/* Twenty units bought at 100 from 1000. Half of their worth is required. At 95 the money
 * is 900 against 950 and at 90 805 against 853: two calls sell a part. At 40 no money is
 * left, and the third sells the rest. */
static void check_margin_call_names(void) {
    static const word_step buy[] = {{1, PF_NATIVE_INTENT_TRANSACT, 20.0}};
    static const pf_bar_t tape[] = {
        {100.0, 100.0, 100.0, 100.0, 1.0, 0},
        {100.0, 100.0, 100.0, 100.0, 1.0, 300000},
        { 95.0,  95.0,  95.0,  95.0, 1.0, 600000},
        { 90.0,  90.0,  90.0,  90.0, 1.0, 900000},
        { 40.0,  40.0,  40.0,  40.0, 1.0, 1200000}};
    static const struct {
        uint32_t    struct_size;
        const char* label;
        const char* comment;
        const char* exit_id;       /* NULL: the call's number */
        const char* exit_comment;
    } rows[] = {
        {sizeof(pf_native_run_spec_ext_v1), NULL, NULL, NULL, "Margin call"},
        {sizeof(pf_native_run_spec_ext_v1), "", "", NULL, "Margin call"},
        {sizeof(pf_native_run_spec_ext_v1), "forced sale", NULL, "forced sale", "Margin call"},
        {sizeof(pf_native_run_spec_ext_v1), NULL, "too little money", NULL, "too little money"},
        {sizeof(pf_native_run_spec_ext_v1), "forced sale", "too little money",
         "forced sale", "too little money"},
        /* A struct that ends before the names has none. */
        {PF_NATIVE_RUN_SPEC_EXT_V1_RISK_SIZE, "forced sale", "too little money",
         NULL, "Margin call"}};
    word_state state;
    pf_report_t report;
    int k;
    int i;

    for (k = 0; k < 6; ++k) {
        pf_native_run_spec_v1 spec = twin_spec();
        pf_native_run_spec_ext_v1 ext = word_ext(PF_NATIVE_SPEC_EXT_MARGIN);
        spec.session_key = "native-c-api-margin-call-names";
        spec.initial_capital = 1000.0;
        ext.struct_size = rows[k].struct_size;
        ext.margin_has_maintenance_long = ext.margin_has_maintenance_short = 1u;
        ext.margin_maintenance_long = ext.margin_maintenance_short = 0.5;
        ext.margin_call_multiple = 1.0;
        ext.margin_liquidation_label = rows[k].label;
        ext.margin_liquidation_comment = rows[k].comment;
        if (!word_host(&state, buy, 1)) return;
        CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext), PF_NATIVE_OK,
                     "a name for the margin calls was refused");
        memset(&report, 0, sizeof(report));
        CHECK_EQ_INT(strategy_native_run_v1(state.host, tape, 5, &report), PF_NATIVE_OK,
                     "the run with named margin calls did not complete");
        CHECK_EQ_INT(state.failures, 0, "a notice had another event's row or another number");
        CHECK_EQ_INT(state.margin_calls, 3, "the run made another number of margin calls");
        CHECK_EQ_INT(report.trades_len, 3, "the margin calls closed another number of parts");
        for (i = 0; i < report.trades_len; ++i) {
            const char* exit_id = strategy_closed_trade_exit_id(state.host, i);
            const char* comment = strategy_closed_trade_exit_comment(state.host, i);
            char number[32];
            snprintf(number, sizeof(number), "Margin call %d", i);
            CHECK(exit_id && strcmp(exit_id, rows[k].exit_id ? rows[k].exit_id : number) == 0,
                  "a margin call's trade has another exit id");
            CHECK(comment && strcmp(comment, rows[k].exit_comment) == 0,
                  "a margin call's trade has another exit comment");
        }
        strategy_native_report_free_v1(&report);
        strategy_native_host_free(state.host);
    }
}

/* --- price_grid / grid_rounding: the instrument tick ladder --- */

#define GRID_BARS  6
#define GRID_FILLS 5
#define GRID_MS    (15LL * 60LL * 1000LL)

/* examples/native/native_price_grid_c.c's tape: a 0.25 ladder under a feed
 * whose every print is sub-tick. */
static const pf_bar_t grid_bars[GRID_BARS] = {
    {100.00, 100.20,  99.90, 100.10, 10.0, 0 * GRID_MS},
    {100.10, 100.30, 100.05, 100.20, 10.0, 1 * GRID_MS},
    {100.20, 100.80, 100.15, 100.70, 10.0, 2 * GRID_MS},
    { 99.40,  99.45,  99.20,  99.30, 10.0, 3 * GRID_MS},
    { 99.45,  99.65,  99.35,  99.60, 10.0, 4 * GRID_MS},
    { 99.60,  99.62,  99.30,  99.40, 10.0, 5 * GRID_MS}};

typedef struct grid_state {
    pf_strategy_t host;
    int           calculations;
    int           failures;
} grid_state;

static void grid_submit(grid_state* state, uint32_t intent, double value, uint32_t trigger,
                        double price) {
    pf_native_request_v1 request = blank_request();
    request.intent = intent;
    request.reduce_size = PF_NATIVE_REDUCE_EXPLICIT_UNITS;
    request.intent_value = value;
    request.trigger = trigger;
    request.p1 = price;
    request.label = "grid-word";
    LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL) == PF_NATIVE_OK,
           "a grid-word command was refused");
}

static int grid_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    grid_state* state = (grid_state*)user;
    double units = 0.0;
    (void)bar;
    (void)at;
    ++state->calculations;
    if (state->calculations == 1) {
        /* entry: the market fill at bar 1's open 100.10 */
        grid_submit(state, PF_NATIVE_INTENT_TRANSACT, 2.0, PF_NATIVE_TRIGGER_MARKET, 0.0);
    } else if (state->calculations == 2) {
        /* a limit at the ladder price 100.75, and a stop at 99.50 that the
         * open 99.40 gaps through */
        grid_submit(state, PF_NATIVE_INTENT_REDUCE, 1.0, PF_NATIVE_TRIGGER_LIMIT, 100.75);
        grid_submit(state, PF_NATIVE_INTENT_REDUCE, 1.0, PF_NATIVE_TRIGGER_STOP, 99.50);
    } else if (state->calculations == 4) {
        /* a stop at 99.75 only the quantized path reaches: the raw high is 99.65 */
        grid_submit(state, PF_NATIVE_INTENT_TRANSACT, 1.0, PF_NATIVE_TRIGGER_STOP, 99.75);
    } else if (state->calculations == 5) {
        if (strategy_native_position_v1(state->host, &units, NULL, NULL) == PF_NATIVE_OK
            && units > 0.0) {
            grid_submit(state, PF_NATIVE_INTENT_FLATTEN, 0.0, PF_NATIVE_TRIGGER_MARKET, 0.0);
        }
    }
    return 0;
}

/* A retired grid word must not consume the handle or mask another refusal. */
/* A bad grid word leaves the handle ready for a fills-only grid. */
static void check_unknown_price_grid(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext = word_ext(PF_NATIVE_SPEC_EXT_PRICE_GRID);
    pf_native_callbacks_v1 table = blank_callbacks(NULL);
    pf_strategy_t host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "grid host create failed");
    if (!host) return;
    spec.price_tick = 0.25;
    ext.price_grid = PF_NATIVE_PRICE_GRID_QUANTIZE_FILLS;
    ext.grid_rounding = PF_NATIVE_GRID_ROUNDING_HALF_UP;
    CHECK_EQ_INT(configure_past_refusal(host, &spec, &ext, &ext.price_grid, 3u, 0,
                                         "an unknown price grid was accepted"),
                 PF_NATIVE_OK, "the fills-only grid was refused after the bad word");
    strategy_native_host_free(host);
}

/* Runs the tape under one grid and one rounding. `refuse` 1 checks an
 * out-of-range grid, 2 an out-of-range rounding, on the same handle;
 * 0 refuses nothing. Answers the fill count, and the first fills' raw
 * and booked prices in `raw` / `booked`. */
static int run_grid_tape(pf_native_price_grid_t grid, pf_native_grid_rounding_t rounding,
                         int refuse, double* raw, double* booked) {
    pf_native_event_v1 applied[GRID_FILLS];
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext = word_ext(PF_NATIVE_SPEC_EXT_PRICE_GRID);
    pf_native_callbacks_v1 table;
    grid_state state;
    int fills;
    int rc;
    int i;

    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = grid_on_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "grid-word host create failed");
    if (!state.host) return -1;
    spec.session_key = "native-c-api-word-price-grid";
    spec.input_tf = "15";
    spec.script_tf = "15";
    spec.price_tick = 0.25;
    ext.price_grid = grid;
    ext.grid_rounding = rounding;
    if (refuse == 1) {
        rc = configure_past_refusal(state.host, &spec, &ext, &ext.price_grid,
                                    PF_NATIVE_PRICE_GRID_QUANTIZE_FILLS_AND_TRIGGERS + 1u, 0,
                                    "a price grid past its enumeration was accepted");
    } else if (refuse == 2) {
        rc = configure_past_refusal(state.host, &spec, &ext, &ext.grid_rounding,
                                    PF_NATIVE_GRID_ROUNDING_DIRECTIONAL + 1u, 0,
                                    "a grid rounding past its enumeration was accepted");
    } else {
        rc = strategy_configure_native_ext_v1(state.host, &spec, &ext);
    }
    CHECK_EQ_INT(rc, PF_NATIVE_OK, "a typed price grid or grid rounding was refused");
    CHECK_EQ_INT(strategy_native_run_v1(state.host, grid_bars, GRID_BARS, NULL), PF_NATIVE_OK,
                 "the grid-word run did not complete");
    CHECK_EQ_INT(state.failures, 0, "in-callback grid-word rows failed");
    memset(applied, 0, sizeof(applied));
    fills = page_events(state.host, PF_NATIVE_EVENT_APPLIED, applied, GRID_FILLS);
    for (i = 0; i < fills && i < GRID_FILLS; ++i) {
        raw[i] = applied[i].raw_price;
        booked[i] = applied[i].resolved_price;
    }
    strategy_native_host_free(state.host);
    return fills;
}

static void check_grid_fills(int fills, const double* raw, const double* booked, int want_fills,
                             const double* want_raw, const double* want_booked) {
    int i;
    CHECK_EQ_INT(fills, want_fills, "grid prices NOT COMPARED: fill count differs");
    if (fills != want_fills) return;
    for (i = 0; i < fills; ++i) {
        CHECK(raw[i] == want_raw[i], "grid fill used another raw price");
        CHECK(booked[i] == want_booked[i], "grid fill booked another price");
    }
}

/* The market entry at 100.10, the limit at the ladder price 100.75, the stop
 * gapped through at 99.40, then -- on the quantized path only -- the stop at
 * 99.75 and its exit at 99.60. */
static const double grid_raw[GRID_FILLS] = {100.10, 100.75, 99.40, 99.75, 99.60};

static void check_price_grid_word(void) {
    /* expectation corrected: the same five fills for all three grids -> those of
     * version 1.16.0's own test, because NONE rounds nothing and only
     * QUANTIZE_FILLS_AND_TRIGGERS lets the high of 99.65 reach 99.75
     * (docs/pages/native-engine.md, "Price grid"). All under HALF_UP. */
    static const pf_native_price_grid_t grids[] = {
        PF_NATIVE_PRICE_GRID_NONE, PF_NATIVE_PRICE_GRID_QUANTIZE_FILLS,
        PF_NATIVE_PRICE_GRID_QUANTIZE_FILLS_AND_TRIGGERS};
    static const int want_fills[] = {3, 3, GRID_FILLS};
    static const double want_booked[3][GRID_FILLS] = {
        {100.10, 100.75, 99.40}, {100.00, 100.75, 99.50}, {100.00, 100.75, 99.50, 99.75, 99.50}};
    double raw[GRID_FILLS];
    double booked[GRID_FILLS];
    int fills;
    int k;

    for (k = 0; k < 3; ++k) {
        memset(raw, 0, sizeof(raw));
        memset(booked, 0, sizeof(booked));
        fills = run_grid_tape(grids[k], PF_NATIVE_GRID_ROUNDING_HALF_UP, k == 0 ? 1 : 0, raw,
                              booked);
        check_grid_fills(fills, raw, booked, want_fills[k], grid_raw, want_booked[k]);
    }
}

static void check_grid_rounding_word(void) {
    /* The market buy at 100.10 books the nearest tick or the adverse buy tick,
     * the gapped sell stop at 99.40 the nearest or the adverse sell tick; the
     * ladder limit is a fixed point.
     * expectation corrected: the same five prices for both words -> two apart,
     * as in version 1.16.0's own test. */
    static const pf_native_grid_rounding_t roundings[] = {
        PF_NATIVE_GRID_ROUNDING_HALF_UP, PF_NATIVE_GRID_ROUNDING_DIRECTIONAL};
    static const double want_booked[2][GRID_FILLS] = {
        {100.00, 100.75, 99.50, 99.75, 99.50}, {100.25, 100.75, 99.25, 99.75, 99.50}};
    double raw[GRID_FILLS];
    double booked[GRID_FILLS];
    int fills;
    int k;

    for (k = 0; k < 2; ++k) {
        memset(raw, 0, sizeof(raw));
        memset(booked, 0, sizeof(booked));
        fills = run_grid_tape(PF_NATIVE_PRICE_GRID_QUANTIZE_FILLS, roundings[k],
                              k == 0 ? 2 : 0, raw, booked);
        check_grid_fills(fills, raw, booked, 3, grid_raw, want_booked[k]);
        fills = run_grid_tape(PF_NATIVE_PRICE_GRID_QUANTIZE_FILLS_AND_TRIGGERS, roundings[k],
                              0, raw, booked);
        check_grid_fills(fills, raw, booked, GRID_FILLS, grid_raw, want_booked[k]);
    }
}

/* --- calculation: what a run calculates on --- */

static const word_step calc_steps[] = {{4, PF_NATIVE_INTENT_TRANSACT, 1.0}};

static int word_on_recalculate(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at,
                               uint32_t reason, const pf_native_applied_v1* cause) {
    word_state* state = (word_state*)user;
    (void)bar;
    (void)at;
    (void)cause;
    LCHECK(state, reason <= PF_NATIVE_CALC_SUB_BAR, "a recalculation carried an unknown reason");
    if (reason <= PF_NATIVE_CALC_SUB_BAR) ++state->recalculations[reason];
    if (reason == PF_NATIVE_CALC_BAR_CLOSE) word_run_steps(state);
    return 0;
}

static void check_calc_trigger_word(void) {
    /* The one fill lies at an opening, and an opening is a stop: one calculation
     * behind the fill, one for the stop, or both. */
    static const struct {
        uint32_t word;
        int      order_fills;
        int      at_points;
    } rows[] = {
        {PF_NATIVE_CALC_TRIGGER_BAR_CLOSE, 0, 0},
        {PF_NATIVE_CALC_TRIGGER_BAR_CLOSE_AND_FILLS, 1, 0},
        {PF_NATIVE_CALC_TRIGGER_EVERY_MODELED_POINT, 1, 1},
        {PF_NATIVE_CALC_TRIGGER_EACH_STOP_WITH_FILLS, 1, 0},
        {PF_NATIVE_CALC_TRIGGER_EACH_POINT, 0, 1},
        {PF_NATIVE_CALC_TRIGGER_EACH_POINT_BEFORE_CLOSE, 0, 1},
        {PF_NATIVE_CALC_TRIGGER_EACH_FILL | PF_NATIVE_CALC_TRIGGER_EACH_STOP_WITH_FILLS, 2, 0},
        {PF_NATIVE_CALC_TRIGGER_EACH_FILL | PF_NATIVE_CALC_TRIGGER_EACH_POINT, 1, 1}};
    word_state state;
    pf_native_callbacks_v1 table;
    uint64_t driven;
    int rc;
    int k;

    for (k = 0; k < (int)(sizeof(rows) / sizeof(rows[0])); ++k) {
        pf_native_run_spec_v1 spec = twin_spec();
        pf_native_run_spec_ext_v1 ext = word_ext(PF_NATIVE_SPEC_EXT_CALCULATION);
        memset(&state, 0, sizeof(state));
        state.steps = calc_steps;
        state.n_steps = 1;
        table = blank_callbacks(&state);
        table.on_recalculate = word_on_recalculate;
        table.on_applied = word_on_applied;
        state.host = strategy_native_host_create_v1(&table);
        CHECK(state.host != NULL, "calculation-word host create failed");
        if (!state.host) return;
        spec.session_key = "native-c-api-word-calculation";
        ext.calculation = rows[k].word;
        ext.max_recalculations_per_point = 4u;
        if (k == 0) {
            rc = configure_past_refusal(state.host, &spec, &ext, &ext.calculation,
                                        PF_NATIVE_CALC_TRIGGER_EVERY_MODELED_POINT + 1u, 0,
                                        "a calculation trigger past its enumeration was accepted");
        } else {
            rc = strategy_configure_native_ext_v1(state.host, &spec, &ext);
        }
        CHECK_EQ_INT(rc, PF_NATIVE_OK, "a typed calculation trigger was refused");
        CHECK_EQ_INT(strategy_native_run_v1(state.host, pf_twin_bars(NULL), TWIN_BARS, NULL),
                     PF_NATIVE_OK, "the calculation-word run did not complete");
        CHECK_EQ_INT(state.failures, 0, "in-callback calculation-word rows failed");
        CHECK_EQ_INT(state.fills, 1, "the calculation-word entry did not fill once");
        driven = 0;
        CHECK_EQ_INT(strategy_native_recalculations_v1(state.host, &driven, NULL), PF_NATIVE_OK,
                     "calculation-word recalculation counters");
        CHECK_EQ_INT(state.recalculations[PF_NATIVE_CALC_BAR_CLOSE], TWIN_BARS,
                     "a calculation trigger lost the close calculation");
        /* expectation corrected: 0 -> 1 under EVERY_MODELED_POINT, because it is
         * "EACH_FILL | EACH_POINT" (native_c_api.h), as in version 1.16.0's text
         * of this row. */
        CHECK_EQ_INT(state.recalculations[PF_NATIVE_CALC_ORDER_FILL], rows[k].order_fills,
                     "a fill was recalculated against its calculation trigger");
        CHECK_EQ_INT(state.recalculations[PF_NATIVE_CALC_TICK] > 0, rows[k].at_points,
                     "a modeled point was recalculated against its calculation trigger");
        CHECK_EQ_INT(driven > 0, rows[k].word != PF_NATIVE_CALC_TRIGGER_BAR_CLOSE,
                     "the driven recalculation count contradicts the calculation trigger");
        strategy_native_host_free(state.host);
    }
}

/* --- open_bar_view: what on_bar_open is handed --- */

static int word_on_bar_open(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    word_state* state = (word_state*)user;
    const pf_bar_t* feed = pf_twin_bars(NULL);
    const int64_t i = bar->timestamp / 300000;
    (void)at;
    ++state->bar_opens;
    LCHECK(state, i >= 0 && i < TWIN_BARS && bar->timestamp % 300000 == 0,
           "on_bar_open was handed a bar outside the feed");
    if (i < 0 || i >= TWIN_BARS) return 0;
    if (bar->open == feed[i].open && bar->high == feed[i].high && bar->low == feed[i].low
        && bar->close == feed[i].close && bar->volume == feed[i].volume) {
        ++state->complete_opens;
    }
    if (bar->open == feed[i].open && bar->high == feed[i].open && bar->low == feed[i].open
        && bar->close == feed[i].open && bar->volume == 0.0) {
        ++state->open_only_opens;
    }
    return 0;
}

static void check_open_bar_view_word(void) {
    static const pf_native_open_bar_view_t views[] = {
        PF_NATIVE_OPEN_BAR_VIEW_COMPLETE, PF_NATIVE_OPEN_BAR_VIEW_OPEN_ONLY};
    word_state state;
    pf_native_callbacks_v1 table;
    int rc;
    int k;

    for (k = 0; k < 2; ++k) {
        pf_native_run_spec_v1 spec = twin_spec();
        pf_native_run_spec_ext_v1 ext = word_ext(PF_NATIVE_SPEC_EXT_OPEN_BAR_VIEW);
        memset(&state, 0, sizeof(state));
        table = blank_callbacks(&state);
        table.on_bar_open = word_on_bar_open;
        state.host = strategy_native_host_create_v1(&table);
        CHECK(state.host != NULL, "open-bar-view host create failed");
        if (!state.host) return;
        spec.session_key = "native-c-api-word-open-bar-view";
        ext.open_bar_view = views[k];
        if (k == 0) {
            rc = configure_past_refusal(state.host, &spec, &ext, &ext.open_bar_view,
                                        PF_NATIVE_OPEN_BAR_VIEW_OPEN_ONLY + 1u, 0,
                                        "an open-bar view past its enumeration was accepted");
        } else {
            rc = strategy_configure_native_ext_v1(state.host, &spec, &ext);
        }
        CHECK_EQ_INT(rc, PF_NATIVE_OK, "a typed open-bar view was refused");
        CHECK_EQ_INT(strategy_native_run_v1(state.host, pf_twin_bars(NULL), TWIN_BARS, NULL),
                     PF_NATIVE_OK, "the open-bar-view run did not complete");
        CHECK_EQ_INT(state.failures, 0, "in-callback open-bar-view rows failed");
        CHECK_EQ_INT(state.bar_opens, TWIN_BARS, "on_bar_open ran another bar count");
        /* COMPLETE hands over the whole script bar; OPEN_ONLY masks its
         * lookahead: H = L = C = open and no volume. The twin feed's bars are
         * never flat, so no bar can satisfy both. */
        CHECK_EQ_INT(state.complete_opens,
                     views[k] == PF_NATIVE_OPEN_BAR_VIEW_COMPLETE ? TWIN_BARS : 0,
                     "an open-bar view handed over another view's bar");
        CHECK_EQ_INT(state.open_only_opens,
                     views[k] == PF_NATIVE_OPEN_BAR_VIEW_OPEN_ONLY ? TWIN_BARS : 0,
                     "an open-bar view handed over another view's bar");
        strategy_native_host_free(state.host);
    }
}

/* --- the eight words' layout --- */

static void check_spec_word_layout(void) {
    pf_native_run_spec_v1 spec;
    pf_native_run_spec_ext_v1 ext;
    memset(&spec, 0, sizeof(spec));
    memset(&ext, 0, sizeof(ext));
    /* Typing the words moved nothing: each is still one uint32_t word. Zero
     * is the kernel default of seven of them; allowed_open_directions is the
     * exception, so a zero-filled base spec admits no opening. */
    CHECK(sizeof(spec.fee_kind) == sizeof(uint32_t)
              && sizeof(spec.close_execution) == sizeof(uint32_t)
              && sizeof(spec.allowed_open_directions) == sizeof(uint32_t)
              && sizeof(ext.report_policy) == sizeof(uint32_t)
              && sizeof(ext.price_grid) == sizeof(uint32_t)
              && sizeof(ext.grid_rounding) == sizeof(uint32_t)
              && sizeof(ext.calculation) == sizeof(uint32_t)
              && sizeof(ext.open_bar_view) == sizeof(uint32_t),
          "a typed run-spec word is not one uint32_t word");
    CHECK(spec.fee_kind == PF_NATIVE_FEE_PERCENT
              && spec.close_execution == PF_NATIVE_CLOSE_EXECUTION_NEXT_ELIGIBLE_POINT
              && spec.allowed_open_directions == PF_NATIVE_OPEN_DIRECTIONS_NONE
              && ext.report_policy == PF_NATIVE_REPORT_HOST_RECORDED
              && ext.price_grid == PF_NATIVE_PRICE_GRID_NONE
              && ext.grid_rounding == PF_NATIVE_GRID_ROUNDING_HALF_UP
              && ext.calculation == PF_NATIVE_CALC_TRIGGER_BAR_CLOSE
              && ext.open_bar_view == PF_NATIVE_OPEN_BAR_VIEW_COMPLETE,
          "a zero-filled run-spec word is not its enumeration's zero");
    /* On LP64, every CI host's data model, the offsets and sizes measured on
     * e9ad37dd, before the enumerations existed (the run spec: 224 since ABI 6). */
    if (sizeof(void*) == 8) {
        CHECK_EQ_INT(offsetof(pf_native_run_spec_v1, fee_kind), 156, "fee_kind moved");
        CHECK_EQ_INT(offsetof(pf_native_run_spec_v1, close_execution), 172,
                     "close_execution moved");
        CHECK_EQ_INT(offsetof(pf_native_run_spec_v1, allowed_open_directions), 176,
                     "allowed_open_directions moved");
        CHECK_EQ_INT(offsetof(pf_native_run_spec_v1, country), 224, "symbol tail moved");
        /* The five words of optional symbol metadata bring the LP64 size to 264 bytes. */
        CHECK_EQ_INT(sizeof(pf_native_run_spec_v1), 264, "pf_native_run_spec_v1 resized");
        CHECK_EQ_INT(offsetof(pf_native_run_spec_ext_v1, report_policy), 12,
                     "report_policy moved");
        CHECK_EQ_INT(offsetof(pf_native_run_spec_ext_v1, price_grid), 20, "price_grid moved");
        CHECK_EQ_INT(offsetof(pf_native_run_spec_ext_v1, grid_rounding), 24,
                     "grid_rounding moved");
        CHECK_EQ_INT(offsetof(pf_native_run_spec_ext_v1, calculation), 28, "calculation moved");
        CHECK_EQ_INT(offsetof(pf_native_run_spec_ext_v1, open_bar_view), 36,
                     "open_bar_view moved");
        /* expectation corrected: every offset below moves down 32 bytes, the removed margin
         * fields before them: margin_sizing, margin_check, margin_has_min_units and its
         * padding (16), margin_min_units (8), margin_equity_basis, margin_level_base (8). */
        CHECK_EQ_INT(offsetof(pf_native_run_spec_ext_v1, event_retention), 272,
                     "the event-retention tail does not start where the auxiliary layout ended");
        CHECK_EQ_INT(PF_NATIVE_RUN_SPEC_EXT_V1_AUXILIARY_SIZE, 272,
                     "the auxiliary layout's length moved");
        /* K-ULP4 appends the quantity-tolerance tail: one double where the
         * retention layout ended, 280 -> 288. */
        CHECK_EQ_INT(offsetof(pf_native_run_spec_ext_v1, quantity_tolerance), 280,
                     "the quantity-tolerance tail does not start where the retention layout ended");
        CHECK_EQ_INT(PF_NATIVE_RUN_SPEC_EXT_V1_RETENTION_SIZE, 280,
                     "the retention layout's length moved");
        /* The last tail holds the unfilled-order cap (8), then six words of 4: the quiet
         * intervals, the report options, the account rate, the rounding of money, the cost of a
         * margin call and the order rules, 288 -> 320. */
        CHECK_EQ_INT(PF_NATIVE_RUN_SPEC_EXT_V1_TOLERANCE_SIZE, 288,
                     "the quantity-tolerance layout's length moved");
        CHECK_EQ_INT(offsetof(pf_native_run_spec_ext_v1, max_unfilled_orders), 288,
                     "the unfilled-order cap tail does not start where the tolerance layout ended");
        CHECK_EQ_INT(offsetof(pf_native_run_spec_ext_v1, report_options), 300,
                     "report_options moved");
        CHECK_EQ_INT(offsetof(pf_native_run_spec_ext_v1, account_fx_at_bar_open), 304,
                     "account_fx_at_bar_open moved");
        CHECK_EQ_INT(offsetof(pf_native_run_spec_ext_v1, ten_digit_money), 308,
                     "ten_digit_money moved");
        CHECK_EQ_INT(offsetof(pf_native_run_spec_ext_v1, margin_call_covers_cost), 312,
                     "margin_call_covers_cost moved");
        CHECK_EQ_INT(offsetof(pf_native_run_spec_ext_v1, order_rules), 316, "order_rules moved");
        /* That tail is as long as the removed margin fields, so the size is the old one. */
        CHECK_EQ_INT(sizeof(pf_native_run_spec_ext_v1), 320, "pf_native_run_spec_ext_v1 resized");
    }
}

/* ── Every enumerated readout word, read back by its C name (lane F4) ──
 *
 * Lane E22 typed the words a C host WRITES. The words the runtime writes
 * BACK stayed bare integers a C host could decode only from the C++ headers:
 * a decision point's provenance, path phase, completion and quote kind; an
 * applied fill's terminal reason; the reason of every event kind; a working
 * row's origin; the run state's failure, operation, phase and completion; the
 * margin view's cursor words; a delivered bucket's completion; and the
 * `reject` out-parameters of submit and replace. Each now has a C enumeration
 * pinned enumerator by enumerator to its kernel one (src/native_c_host.cpp)
 * and is written through an exhaustive translation.
 *
 * The runs below produce the values each word can reach on a bare host and
 * read every one back BY NAME. The classifiers are switches over the C names,
 * so a value the header does not spell counts as `unnamed` and fails, and a
 * reachable value that never arrives fails its own row. */

#define WORD_BIT(v) ((v) < 32u ? (1u << (v)) : 0u)

static int provenance_named(uint32_t w) {
    switch (w) {
    case PF_NATIVE_PROVENANCE_CONFIRMED:
    case PF_NATIVE_PROVENANCE_OBSERVED_PRINT:
    case PF_NATIVE_PROVENANCE_MODELED_OHLC_OPEN:
    case PF_NATIVE_PROVENANCE_MODELED_OHLC_CLOSE:
    case PF_NATIVE_PROVENANCE_CARRIED_OPEN:
    case PF_NATIVE_PROVENANCE_AFTER_CALCULATION_CLOSE:
    case PF_NATIVE_PROVENANCE_PARTIAL_FINALIZED:
    case PF_NATIVE_PROVENANCE_CALCULATION:
    case PF_NATIVE_PROVENANCE_CURRENT_EXECUTION:
        return 1;
    default:
        return 0;
    }
}

static int path_phase_named(uint32_t w) {
    switch (w) {
    case PF_NATIVE_PATH_PHASE_NONE:
    case PF_NATIVE_PATH_PHASE_OPEN:
    case PF_NATIVE_PATH_PHASE_HIGH:
    case PF_NATIVE_PATH_PHASE_LOW:
    case PF_NATIVE_PATH_PHASE_CLOSE:
        return 1;
    default:
        return 0;
    }
}

static int completion_kind_named(uint32_t w) {
    switch (w) {
    case PF_NATIVE_COMPLETION_KIND_CONFIRMED:
    case PF_NATIVE_COMPLETION_KIND_LAZY_COMPLETE:
    case PF_NATIVE_COMPLETION_KIND_SESSION_SHORTENED:
    case PF_NATIVE_COMPLETION_KIND_PARTIAL_FINALIZED:
        return 1;
    default:
        return 0;
    }
}

static int quote_kind_named(uint32_t w) {
    switch (w) {
    case PF_NATIVE_QUOTE_MARKET_DECISION:
    case PF_NATIVE_QUOTE_EXECUTION_ANCHOR:
        return 1;
    default:
        return 0;
    }
}

static int terminal_reason_named(uint32_t w) {
    switch (w) {
    case PF_NATIVE_TERMINAL_WORKING_UNITS_SATISFIED:
    case PF_NATIVE_TERMINAL_FLATTENED:
    case PF_NATIVE_TERMINAL_TARGET_EXHAUSTED:
        return 1;
    default:
        return 0;
    }
}

static int reject_reason_named(uint32_t w) {
    switch (w) {
    case PF_NATIVE_REJECT_INVALID_QUANTITY:
    case PF_NATIVE_REJECT_OFF_GRID:
    case PF_NATIVE_REJECT_INVALID_TRIGGER:
    case PF_NATIVE_REJECT_INVALID_CAPACITY:
    case PF_NATIVE_REJECT_INVALID_OWNER:
    case PF_NATIVE_REJECT_INVALID_QUANTITY_BASIS:
    case PF_NATIVE_REJECT_INVALID_GROUP:
    case PF_NATIVE_REJECT_PLACEMENT_ADMISSION:
        return 1;
    default:
        return 0;
    }
}

static int cancel_reason_named(uint32_t w) {
    switch (w) {
    case PF_NATIVE_CANCEL_USER:
    case PF_NATIVE_CANCEL_GROUP:
    case PF_NATIVE_CANCEL_OWNER_GONE:
    case PF_NATIVE_CANCEL_UNSUPPORTED_RELATION:
    case PF_NATIVE_CANCEL_SUPERSEDED:
        return 1;
    default:
        return 0;
    }
}

static int match_reject_named(uint32_t w) {
    switch (w) {
    case PF_NATIVE_MATCH_REJECT_NONPOSITIVE_PRICE:
    case PF_NATIVE_MATCH_REJECT_OPENING_DIRECTION:
    case PF_NATIVE_MATCH_REJECT_MAX_ABS_UNITS:
    case PF_NATIVE_MATCH_REJECT_MAX_OPEN_LOTS:
    case PF_NATIVE_MATCH_REJECT_INITIAL_MARGIN:
    case PF_NATIVE_MATCH_REJECT_TERMS_UNRESOLVED:
    case PF_NATIVE_MATCH_REJECT_INVALID_TERMS:
    case PF_NATIVE_MATCH_REJECT_NO_OPPOSITE_EXPOSURE:
    case PF_NATIVE_MATCH_REJECT_HOST_PRECOMMIT:
    case PF_NATIVE_MATCH_REJECT_RISK_LIMIT:
    case PF_NATIVE_MATCH_REJECT_UNREPRESENTABLE_QUANTITY:
        return 1;
    default:
        return 0;
    }
}

static int activation_named(uint32_t w) {
    switch (w) {
    case PF_NATIVE_ACTIVATION_STOP:
    case PF_NATIVE_ACTIVATION_STOP_LIMIT:
    case PF_NATIVE_ACTIVATION_TRAIL_ARM:
    case PF_NATIVE_ACTIVATION_TRAIL_TRIGGER:
        return 1;
    default:
        return 0;
    }
}

static int origin_named(uint32_t w) {
    switch (w) {
    case PF_NATIVE_ORIGIN_HOST:
    case PF_NATIVE_ORIGIN_KERNEL_LIQUIDATION:
    case PF_NATIVE_ORIGIN_KERNEL_RISK:
        return 1;
    default:
        return 0;
    }
}

static int failure_code_named(uint32_t w) {
    switch (w) {
    case PF_NATIVE_FAILURE_NONE:
    case PF_NATIVE_FAILURE_INVALID_SPECIFICATION:
    case PF_NATIVE_FAILURE_CONTRACT:
    case PF_NATIVE_FAILURE_PREFLIGHT:
    case PF_NATIVE_FAILURE_UNSUPPORTED_SOURCE:
    case PF_NATIVE_FAILURE_CALLBACK_EXCEPTION:
    case PF_NATIVE_FAILURE_SETTLEMENT_FAILURE:
    case PF_NATIVE_FAILURE_ALLOCATION:
    case PF_NATIVE_FAILURE_COUNTER_EXHAUSTED:
    case PF_NATIVE_FAILURE_ABORTED:
    case PF_NATIVE_FAILURE_PROJECTION_MISMATCH:
    case PF_NATIVE_FAILURE_CALENDAR:
    case PF_NATIVE_FAILURE_UNEXPECTED:
        return 1;
    default:
        return 0;
    }
}

static int failure_operation_named(uint32_t w) {
    switch (w) {
    case PF_NATIVE_OPERATION_NONE:
    case PF_NATIVE_OPERATION_CONFIGURE:
    case PF_NATIVE_OPERATION_BEGIN:
    case PF_NATIVE_OPERATION_COMMAND:
    case PF_NATIVE_OPERATION_INPUT:
    case PF_NATIVE_OPERATION_CALLBACK:
    case PF_NATIVE_OPERATION_SETTLEMENT:
    case PF_NATIVE_OPERATION_MUTATION:
    case PF_NATIVE_OPERATION_STREAM:
        return 1;
    default:
        return 0;
    }
}

static int run_phase_named(uint32_t w) {
    switch (w) {
    case PF_NATIVE_PHASE_BATCH:
    case PF_NATIVE_PHASE_WARMUP:
    case PF_NATIVE_PHASE_REALTIME:
        return 1;
    default:
        return 0;
    }
}

static int completion_named(uint32_t w) {
    switch (w) {
    case PF_NATIVE_COMPLETION_BATCH_COMPLETE:
    case PF_NATIVE_COMPLETION_STREAM_ENDED:
        return 1;
    default:
        return 0;
    }
}

/* The per-kind `reason` of an event row, by its kind's own enumeration. */
static int event_reason_named(const pf_native_event_v1* row) {
    switch (row->kind) {
    case PF_NATIVE_EVENT_REJECTED:
    case PF_NATIVE_EVENT_REPLACE_REJECTED:
        return reject_reason_named(row->reason);
    case PF_NATIVE_EVENT_CANCELLED:
        return cancel_reason_named(row->reason);
    case PF_NATIVE_EVENT_MATCH_REJECTED:
        return match_reject_named(row->reason);
    case PF_NATIVE_EVENT_ACTIVATED:
        return activation_named(row->reason);
    case PF_NATIVE_EVENT_APPLIED:
        return terminal_reason_named(row->reason);
    case PF_NATIVE_EVENT_CLOSE_BOUND:
    case PF_NATIVE_EVENT_MARGIN_CALL:
        return row->reason == PF_NATIVE_SIDE_LONG || row->reason == PF_NATIVE_SIDE_SHORT;
    case PF_NATIVE_EVENT_RESERVATION_REDUCED:
    case PF_NATIVE_EVENT_DEFERRED_GROUP:
        return row->reason == PF_NATIVE_GROUP_CANCEL || row->reason == PF_NATIVE_GROUP_REDUCE;
    case PF_NATIVE_EVENT_RISK:
        return row->reason <= PF_NATIVE_RISK_MAX_FILLS_PER_DAY;
    default:
        /* Every other kind carries no reason: the documented zero. */
        return row->reason == 0u;
    }
}

typedef struct words_state {
    pf_strategy_t host;
    int           failures;
    int           calculations;
    int           unnamed;          /* a word that names no C enumerator */
    uint32_t      open_provenance, open_phase, open_completion, open_quote;
    uint32_t      calc_provenance, calc_phase, calc_completion, calc_quote;
    uint32_t      applied_provenance, applied_phase, applied_quote;
    uint32_t      terminal_reasons; /* pf_native_applied_v1::terminal_reason seen */
    uint32_t      rejects;          /* the submit/replace `reject` words seen */
    uint32_t      running_phases;   /* pf_native_state_v1::phase while Running */
    uint32_t      origins;          /* pf_native_working_v1::origin seen */
    uint64_t      parent, child, resting, tp, sl;
} words_state;

static void words_decision(words_state* state, const pf_native_decision_v1* at,
                           uint32_t* provenance, uint32_t* phase, uint32_t* completion,
                           uint32_t* quote) {
    if (!provenance_named(at->provenance) || !path_phase_named(at->path_phase)
        || !completion_kind_named(at->completion) || !quote_kind_named(at->quote_kind)) {
        ++state->unnamed;
    }
    *provenance |= WORD_BIT(at->provenance);
    *phase |= WORD_BIT(at->path_phase);
    if (completion) *completion |= WORD_BIT(at->completion);
    *quote |= WORD_BIT(at->quote_kind);
}

static void words_state_phase(words_state* state) {
    pf_native_state_v1 run;
    memset(&run, 0, sizeof(run));
    run.struct_size = (uint32_t)sizeof(run);
    if (strategy_native_state_v1(state->host, &run) != PF_NATIVE_OK) {
        ++state->failures;
        return;
    }
    if (!run_phase_named(run.phase) || run.lifecycle != PF_NATIVE_LIFECYCLE_RUNNING) {
        ++state->unnamed;
    }
    state->running_phases |= WORD_BIT(run.phase);
}

static uint64_t words_submit(words_state* state, pf_native_request_v1* request,
                             uint32_t want_reject) {
    uint64_t handle = 0;
    uint32_t reject = 0xffffffffu;
    const int rc = strategy_native_submit_v1(state->host, request, &handle, &reject);
    if (want_reject == 0xffffffffu) {
        LCHECK(state, rc == PF_NATIVE_OK, "a readout-words request was refused");
        return handle;
    }
    LCHECK(state, rc == PF_NATIVE_E_REJECTED, "a refused request was not E_REJECTED");
    if (!reject_reason_named(reject)) ++state->unnamed;
    state->rejects |= WORD_BIT(reject);
    LCHECK(state, reject == want_reject, "a refused request named another reason");
    return 0;
}

static pf_native_request_v1 words_order(uint32_t trigger, double units, double p1) {
    pf_native_request_v1 request = blank_request();
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = units;
    request.trigger = trigger;
    request.p1 = p1;
    request.label = "readout-words";
    return request;
}

/* Bar i of the twin feed opens at 100 + i, reaches 102 + i and 99 + i, and
 * closes at 101 + i; the open is nearer the low, so the modeled path walks
 * open, low, high, close. */
static int words_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    words_state* state = (words_state*)user;
    pf_native_request_v1 request;
    (void)bar;
    words_decision(state, at, &state->calc_provenance, &state->calc_phase,
                   &state->calc_completion, &state->calc_quote);
    words_state_phase(state);
    ++state->calculations;
    if (state->calculations == 1) {
        /* Each request refusal below has its own word. */
        request = words_order(PF_NATIVE_TRIGGER_MARKET, 0.0, 0.0);
        words_submit(state, &request, PF_NATIVE_REJECT_INVALID_QUANTITY);
        request = words_order(PF_NATIVE_TRIGGER_MARKET, 1.5, 0.0);  /* grid 1.0 */
        words_submit(state, &request, PF_NATIVE_REJECT_OFF_GRID);
        request = words_order(PF_NATIVE_TRIGGER_LIMIT, 1.0, INFINITY);
        words_submit(state, &request, PF_NATIVE_REJECT_INVALID_TRIGGER);
        {
            uint64_t nobody = 4242u;
            request = words_order(PF_NATIVE_TRIGGER_LIMIT, 1.0, 50.0);
            request.owner = PF_NATIVE_OWNER_WAIT_FOR_APPLIED;
            request.owner_n = 1u;
            request.owner_incarnations = &nobody;
            words_submit(state, &request, PF_NATIVE_REJECT_INVALID_OWNER);
        }
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_SIZED;
        request.side = PF_NATIVE_SIDE_LONG;
        request.size_basis = PF_NATIVE_SIZE_BASIS_EQUITY_FRACTION;
        request.intent_value = 1.25;
        words_submit(state, &request, PF_NATIVE_REJECT_INVALID_QUANTITY_BASIS);
        request = words_order(PF_NATIVE_TRIGGER_LIMIT, 1.0, 50.0);
        request.group_kind = PF_NATIVE_GROUP_MEMBER;
        request.group_id = 0u;
        words_submit(state, &request, PF_NATIVE_REJECT_INVALID_GROUP);
        /* Sized at acceptance to ~99 units against max_abs_units 50. */
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_SIZED;
        request.side = PF_NATIVE_SIDE_LONG;
        request.size_basis = PF_NATIVE_SIZE_BASIS_CASH;
        request.size_time = PF_NATIVE_SIZE_AT_ACCEPTANCE;
        request.intent_value = 10000.0;
        words_submit(state, &request, PF_NATIVE_REJECT_PLACEMENT_ADMISSION);

        /* The entry: filled at bar 1's open. */
        request = words_order(PF_NATIVE_TRIGGER_MARKET, 2.0, 0.0);
        words_submit(state, &request, 0xffffffffu);
        /* A parent that never fills, and a child waiting on it: cancelling
         * the parent withdraws the child as OWNER_GONE. */
        request = words_order(PF_NATIVE_TRIGGER_LIMIT, 1.0, 50.0);
        state->parent = words_submit(state, &request, 0xffffffffu);
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_REDUCE;
        request.reduce_size = PF_NATIVE_REDUCE_OWNER_OPENED;
        request.trigger = PF_NATIVE_TRIGGER_LIMIT;
        request.p1 = 200.0;
        request.owner = PF_NATIVE_OWNER_WAIT_FOR_APPLIED;
        request.owner_n = 1u;
        request.owner_incarnations = &state->parent;
        state->child = words_submit(state, &request, 0xffffffffu);
        /* A resting bid the host cancels itself: USER. */
        request = words_order(PF_NATIVE_TRIGGER_LIMIT, 1.0, 51.0);
        state->resting = words_submit(state, &request, 0xffffffffu);
    } else if (state->calculations == 2) {
        /* Long 2. A one-cancels-other pair -- one group, two cohorts, since a
         * fill acts on the group's OTHER cohorts: the take-profit fills on
         * bar 5's way up, and its sibling stop leaves the book as GROUP. */
        request = words_order(PF_NATIVE_TRIGGER_LIMIT, -1.0, 106.5);
        request.group_kind = PF_NATIVE_GROUP_MEMBER;
        request.group_id = 7u;
        request.group_cohort = 1;
        request.group_effect = PF_NATIVE_GROUP_CANCEL;
        state->tp = words_submit(state, &request, 0xffffffffu);
        request = words_order(PF_NATIVE_TRIGGER_STOP, -1.0, 90.0);
        request.group_kind = PF_NATIVE_GROUP_MEMBER;
        request.group_id = 7u;
        request.group_cohort = 2;
        request.group_effect = PF_NATIVE_GROUP_CANCEL;
        state->sl = words_submit(state, &request, 0xffffffffu);
        /* A buy stop that bar 2 reaches on its way up: ACTIVATED STOP. */
        request = words_order(PF_NATIVE_TRIGGER_STOP, 1.0, 103.5);
        words_submit(state, &request, 0xffffffffu);
        /* A stop-limit bar 3 activates at 104.5: ACTIVATED STOP_LIMIT. */
        request = words_order(PF_NATIVE_TRIGGER_STOP_LIMIT, 1.0, 104.5);
        request.p2 = 104.8;
        words_submit(state, &request, 0xffffffffu);
        /* A trail armed at 104 on bar 3's rise, riding a 1.0 offset from
         * its 105 high to 104: ACTIVATED TRAIL_ARM, then TRAIL_TRIGGER. */
        request = words_order(PF_NATIVE_TRIGGER_TRAIL, 1.0, 1.0);
        request.intent = PF_NATIVE_INTENT_REDUCE;
        request.reduce_size = PF_NATIVE_REDUCE_EXPLICIT_UNITS;
        request.p2 = 104.0;
        request.trail_has_arm_price = 1;
        words_submit(state, &request, 0xffffffffu);
        /* The replace refusal carries its reason the same way. */
        {
            uint64_t successor = 0;
            uint32_t reject = 0xffffffffu;
            request = words_order(PF_NATIVE_TRIGGER_LIMIT, 1.0, INFINITY);
            LCHECK(state, strategy_native_replace_ext_v1(state->host, state->resting, &request,
                                                         &successor, &reject)
                              == PF_NATIVE_E_REJECTED,
                   "a replace with a level at infinity was not rejected");
            if (!reject_reason_named(reject)) ++state->unnamed;
            state->rejects |= WORD_BIT(reject);
            LCHECK(state, reject == PF_NATIVE_REJECT_INVALID_TRIGGER,
                   "the replace refusal named another reason");
        }
        {
            const int rows = strategy_native_working_len_v1(state->host);
            int i;
            for (i = 0; i < rows; ++i) {
                pf_native_working_v1 row;
                memset(&row, 0, sizeof(row));
                row.struct_size = (uint32_t)sizeof(row);
                if (strategy_native_working_get_v1(state->host, i, &row) != PF_NATIVE_OK) {
                    ++state->failures;
                    continue;
                }
                if (!origin_named(row.origin)) ++state->unnamed;
                state->origins |= WORD_BIT(row.origin);
            }
        }
        LCHECK(state, strategy_native_cancel_v1(state->host, state->parent) == PF_NATIVE_OK,
               "the parent was not cancelled");
        LCHECK(state, strategy_native_cancel_v1(state->host, state->resting) == PF_NATIVE_OK,
               "the resting bid was not cancelled");
    } else if (state->calculations == 8) {
        /* Flatten what is left: its applied row is terminal FLATTENED. */
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_FLATTEN;
        request.trigger = PF_NATIVE_TRIGGER_MARKET;
        request.label = "readout-words-flatten";
        words_submit(state, &request, 0xffffffffu);
    }
    return 0;
}

static int words_on_bar_open(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    words_state* state = (words_state*)user;
    (void)bar;
    words_decision(state, at, &state->open_provenance, &state->open_phase,
                   &state->open_completion, &state->open_quote);
    /* Bar 4's open: a market bought and executed at this very point. */
    if (at->interval_index == 4) {
        pf_native_request_v1 request = words_order(PF_NATIVE_TRIGGER_MARKET, 1.0, 0.0);
        uint64_t handle = words_submit(state, &request, 0xffffffffu);
        uint32_t refusal = 0xffffffffu;
        LCHECK(state, strategy_native_execute_current_v1(state->host, handle,
                                                         PF_NATIVE_PRICE_AS_PRESENTED, &refusal)
                          == PF_NATIVE_EXECUTED_APPLIED,
               "the current execution was not applied");
    }
    return 0;
}

static int words_on_applied(void* user, const pf_native_applied_v1* applied,
                            const pf_native_decision_v1* at) {
    words_state* state = (words_state*)user;
    words_decision(state, at, &state->applied_provenance, &state->applied_phase, NULL,
                   &state->applied_quote);
    if (applied->has_terminal_reason) {
        if (!terminal_reason_named(applied->terminal_reason)) ++state->unnamed;
        state->terminal_reasons |= WORD_BIT(applied->terminal_reason);
    }
    return 0;
}

/* A run the directions and the unit cap refuse at the MATCH, not at the
 * command: a short opening when only longs may open, and an opening past
 * max_abs_units. */
static int words_match_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    words_state* state = (words_state*)user;
    pf_native_request_v1 request;
    (void)bar;
    (void)at;
    if (state->calculations++ != 0) return 0;
    request = words_order(PF_NATIVE_TRIGGER_MARKET, -1.0, 0.0);
    words_submit(state, &request, 0xffffffffu);
    request = words_order(PF_NATIVE_TRIGGER_MARKET, 60.0, 0.0);
    words_submit(state, &request, 0xffffffffu);
    return 0;
}

static void words_events(pf_strategy_t host, words_state* state, uint32_t* kinds_seen,
                         uint32_t* cancels, uint32_t* matches, uint32_t* activations,
                         uint32_t* terminals, uint32_t* rejects, uint32_t* provenances,
                         uint32_t* phases) {
    static pf_native_event_v1 page[64];
    uint64_t cursor = 0;
    for (;;) {
        int i;
        const int written = strategy_native_events_v1(host, cursor, page, 64);
        if (written <= 0) break;
        for (i = 0; i < written; ++i) {
            const pf_native_event_v1* row = &page[i];
            if (!event_reason_named(row)) ++state->unnamed;
            if (!provenance_named(row->provenance) || !path_phase_named(row->path_phase)) {
                ++state->unnamed;
            }
            *kinds_seen |= WORD_BIT(row->kind);
            *provenances |= WORD_BIT(row->provenance);
            *phases |= WORD_BIT(row->path_phase);
            if (row->kind == PF_NATIVE_EVENT_CANCELLED) *cancels |= WORD_BIT(row->reason);
            if (row->kind == PF_NATIVE_EVENT_MATCH_REJECTED) *matches |= WORD_BIT(row->reason);
            if (row->kind == PF_NATIVE_EVENT_ACTIVATED) *activations |= WORD_BIT(row->reason);
            if (row->kind == PF_NATIVE_EVENT_APPLIED && row->terminal) {
                *terminals |= WORD_BIT(row->reason);
            }
            if (row->kind == PF_NATIVE_EVENT_REJECTED
                || row->kind == PF_NATIVE_EVENT_REPLACE_REJECTED) {
                *rejects |= WORD_BIT(row->reason);
            }
        }
        cursor = page[written - 1].ordinal;
    }
}

static void check_readout_words_batch(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    pf_native_state_v1 run;
    words_state state;
    const pf_bar_t* bars;
    uint32_t kinds = 0, cancels = 0, matches = 0, activations = 0, terminals = 0;
    uint32_t event_rejects = 0, provenances = 0, phases = 0;
    int n = 0;

    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = words_on_bar;
    table.on_bar_open = words_on_bar_open;
    table.on_applied = words_on_applied;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "readout-words host create failed");
    if (!state.host) return;
    spec.session_key = "native-c-api-readout-words";
    spec.optional_mask = PF_NATIVE_SPEC_OPTIONAL_QUANTITY_GRID
                       | PF_NATIVE_SPEC_OPTIONAL_MAX_ABS_UNITS;
    spec.quantity_grid = 1.0;
    spec.max_abs_units = 50.0;
    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0,
                 "the readout-words spec was refused");
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, 12, NULL), PF_NATIVE_OK,
                 "the readout-words run did not complete");
    CHECK_EQ_INT(state.failures, 0, "in-callback readout-words rows failed");

    /* The decision words, by the point each callback is handed. */
    CHECK(state.open_provenance == WORD_BIT(PF_NATIVE_PROVENANCE_MODELED_OHLC_OPEN),
          "the bar-open point is not the modeled open");
    CHECK(state.open_phase == WORD_BIT(PF_NATIVE_PATH_PHASE_OPEN),
          "the bar-open point is not on the open leg");
    CHECK(state.open_quote == WORD_BIT(PF_NATIVE_QUOTE_MARKET_DECISION),
          "the bar-open quote is not the market decision");
    CHECK(state.calc_provenance == WORD_BIT(PF_NATIVE_PROVENANCE_CALCULATION),
          "the close calculation is not the calculation point");
    CHECK(state.calc_phase == WORD_BIT(PF_NATIVE_PATH_PHASE_NONE),
          "the close calculation sits on a path leg");
    CHECK(state.calc_completion == WORD_BIT(PF_NATIVE_COMPLETION_KIND_CONFIRMED)
              && state.open_completion == WORD_BIT(PF_NATIVE_COMPLETION_KIND_CONFIRMED),
          "a plain batch interval was not closed by its own bar");
    CHECK((state.applied_quote & WORD_BIT(PF_NATIVE_QUOTE_EXECUTION_ANCHOR)) != 0u,
          "an applied fill was not handed its execution anchor");
    CHECK((state.applied_provenance & WORD_BIT(PF_NATIVE_PROVENANCE_MODELED_OHLC_OPEN)) != 0u,
          "the entry's open fill is not on the modeled open");
    CHECK((state.applied_phase & WORD_BIT(PF_NATIVE_PATH_PHASE_HIGH)) != 0u,
          "no fill was taken on the high leg");
    CHECK(state.running_phases == WORD_BIT(PF_NATIVE_PHASE_BATCH),
          "a batch calculation ran in another phase");
    CHECK((state.origins & WORD_BIT(PF_NATIVE_ORIGIN_HOST)) != 0u,
          "a host request is not of HOST origin");
    CHECK((state.terminal_reasons & WORD_BIT(PF_NATIVE_TERMINAL_WORKING_UNITS_SATISFIED)) != 0u,
          "no fill satisfied its working units");
    CHECK((state.terminal_reasons & WORD_BIT(PF_NATIVE_TERMINAL_FLATTENED)) != 0u,
          "the flatten did not end FLATTENED");
    CHECK(state.rejects == (WORD_BIT(PF_NATIVE_REJECT_INVALID_QUANTITY)
                            | WORD_BIT(PF_NATIVE_REJECT_OFF_GRID)
                            | WORD_BIT(PF_NATIVE_REJECT_INVALID_TRIGGER)
                            | WORD_BIT(PF_NATIVE_REJECT_INVALID_OWNER)
                            | WORD_BIT(PF_NATIVE_REJECT_INVALID_QUANTITY_BASIS)
                            | WORD_BIT(PF_NATIVE_REJECT_INVALID_GROUP)
                            | WORD_BIT(PF_NATIVE_REJECT_PLACEMENT_ADMISSION)),
          "a request refusal word is missing");

    /* The same words in the recorded history, with every event reason. */
    words_events(state.host, &state, &kinds, &cancels, &matches, &activations, &terminals,
                 &event_rejects, &provenances, &phases);
    CHECK(event_rejects == state.rejects, "the history's refusals are not the out-parameters'");
    CHECK(cancels == (WORD_BIT(PF_NATIVE_CANCEL_USER) | WORD_BIT(PF_NATIVE_CANCEL_GROUP)
                      | WORD_BIT(PF_NATIVE_CANCEL_OWNER_GONE)),
          "a cancel reason is missing");
    CHECK(activations == (WORD_BIT(PF_NATIVE_ACTIVATION_STOP)
                          | WORD_BIT(PF_NATIVE_ACTIVATION_STOP_LIMIT)
                          | WORD_BIT(PF_NATIVE_ACTIVATION_TRAIL_ARM)
                          | WORD_BIT(PF_NATIVE_ACTIVATION_TRAIL_TRIGGER)),
          "an activation kind is missing");
    CHECK((terminals & WORD_BIT(PF_NATIVE_TERMINAL_FLATTENED)) != 0u,
          "the history's flatten is not FLATTENED");
    CHECK((provenances & WORD_BIT(PF_NATIVE_PROVENANCE_CURRENT_EXECUTION)) != 0u,
          "the current execution's fill is not recorded at a CURRENT_EXECUTION cursor");
    CHECK((phases & WORD_BIT(PF_NATIVE_PATH_PHASE_LOW)) != 0u,
          "no driver point was recorded on the low leg");
    CHECK_EQ_INT(state.unnamed, 0, "a readout word names no C enumerator");

    memset(&run, 0, sizeof(run));
    run.struct_size = (uint32_t)sizeof(run);
    CHECK_EQ_INT(strategy_native_state_v1(state.host, &run), PF_NATIVE_OK, "completed-state read");
    CHECK_EQ_INT(run.lifecycle, PF_NATIVE_LIFECYCLE_COMPLETED, "the batch did not complete");
    CHECK_EQ_INT(run.completion, PF_NATIVE_COMPLETION_BATCH_COMPLETE,
                 "a batch completion is not BATCH_COMPLETE");
    CHECK_EQ_INT(run.failure_code, PF_NATIVE_FAILURE_NONE, "a completed run carries a failure");
    CHECK_EQ_INT(run.failure_operation, PF_NATIVE_OPERATION_NONE,
                 "a completed run names a failing operation");
    CHECK_EQ_INT(run.failure_discriminator, 0, "the kernel recorded a failure discriminator");
    strategy_native_host_free(state.host);

    /* The two match refusals. */
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = words_match_on_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "match-words host create failed");
    if (!state.host) return;
    spec = twin_spec();
    spec.session_key = "native-c-api-readout-match";
    spec.optional_mask = PF_NATIVE_SPEC_OPTIONAL_MAX_ABS_UNITS;
    spec.max_abs_units = 50.0;
    spec.allowed_open_directions = PF_NATIVE_OPEN_DIRECTIONS_LONG;
    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0,
                 "the match-words spec was refused");
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, 4, NULL), PF_NATIVE_OK,
                 "the match-words run did not complete");
    CHECK_EQ_INT(state.failures, 0, "in-callback match-words rows failed");
    kinds = cancels = matches = activations = terminals = event_rejects = provenances = 0;
    phases = 0;
    words_events(state.host, &state, &kinds, &cancels, &matches, &activations, &terminals,
                 &event_rejects, &provenances, &phases);
    CHECK(matches == (WORD_BIT(PF_NATIVE_MATCH_REJECT_OPENING_DIRECTION)
                      | WORD_BIT(PF_NATIVE_MATCH_REJECT_MAX_ABS_UNITS)),
          "a match refusal word is missing");
    CHECK_EQ_INT(state.unnamed, 0, "a match-run word names no C enumerator");
    strategy_native_host_free(state.host);
}

/* The lifecycle words: a stream's warmup and realtime phases, its
 * STREAM_ENDED completion, an observed print's provenance, and the two
 * failure words a bare host reaches most often. */
typedef struct words_stream_state {
    pf_strategy_t host;
    int           failures;
    int           unnamed;
    uint32_t      phases;
    uint32_t      tick_provenance;
    uint32_t      tick_phase;
} words_stream_state;

static void words_stream_phase(words_stream_state* state) {
    pf_native_state_v1 run;
    memset(&run, 0, sizeof(run));
    run.struct_size = (uint32_t)sizeof(run);
    if (strategy_native_state_v1(state->host, &run) != PF_NATIVE_OK) {
        ++state->failures;
        return;
    }
    if (!run_phase_named(run.phase)) ++state->unnamed;
    state->phases |= WORD_BIT(run.phase);
}

static int words_stream_on_bar(void* user, const pf_bar_t* bar,
                               const pf_native_decision_v1* at) {
    words_stream_state* state = (words_stream_state*)user;
    (void)bar;
    (void)at;
    words_stream_phase(state);
    return 0;
}

static int words_stream_on_tick(void* user, const pf_bar_t* bar,
                                const pf_native_decision_v1* at) {
    words_stream_state* state = (words_stream_state*)user;
    (void)bar;
    words_stream_phase(state);
    if (!provenance_named(at->provenance) || !path_phase_named(at->path_phase)) {
        ++state->unnamed;
    }
    state->tick_provenance |= WORD_BIT(at->provenance);
    state->tick_phase |= WORD_BIT(at->path_phase);
    return 0;
}

static void check_readout_words_lifecycle(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    pf_native_state_v1 run;
    words_stream_state state;
    pf_trade_tick_t tick;
    const pf_bar_t* bars;
    int calls = 0;
    int n = 0;
    pf_strategy_t host;

    bars = pf_twin_bars(&n);
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = words_stream_on_bar;
    table.on_tick = words_stream_on_tick;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "stream-words host create failed");
    if (!state.host) return;
    spec.session_key = "native-c-api-readout-stream";
    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0,
                 "the stream-words spec was refused");
    CHECK_EQ_INT(strategy_stream_begin(state.host, bars, 4, "5", "5"), 0,
                 "the stream-words warmup did not begin");
    /* Two prints, one in each of the next two input periods: the second
     * completes the first period on the realtime leg, and the stream's end
     * finalizes the second. */
    memset(&tick, 0, sizeof(tick));
    tick.timestamp = bars[4].timestamp + 1000;
    tick.price = bars[4].open;
    tick.quantity = 1.0;
    CHECK_EQ_INT(strategy_stream_push_tick(state.host, &tick), 0, "a live print was refused");
    tick.timestamp = bars[5].timestamp + 1000;
    tick.price = bars[5].open;
    CHECK_EQ_INT(strategy_stream_push_tick(state.host, &tick), 0,
                 "a second live print was refused");
    CHECK_EQ_INT(strategy_stream_end(state.host, 1), 0, "the stream did not end");
    CHECK_EQ_INT(state.failures, 0, "in-callback stream-words rows failed");
    CHECK(state.phases == (WORD_BIT(PF_NATIVE_PHASE_WARMUP) | WORD_BIT(PF_NATIVE_PHASE_REALTIME)),
          "a stream calculation ran in another phase");
    CHECK(state.tick_provenance == WORD_BIT(PF_NATIVE_PROVENANCE_OBSERVED_PRINT),
          "a live print is not an observed print");
    CHECK(state.tick_phase == WORD_BIT(PF_NATIVE_PATH_PHASE_NONE),
          "a live print sits on a modeled leg");
    CHECK_EQ_INT(state.unnamed, 0, "a stream word names no C enumerator");
    memset(&run, 0, sizeof(run));
    run.struct_size = (uint32_t)sizeof(run);
    CHECK_EQ_INT(strategy_native_state_v1(state.host, &run), PF_NATIVE_OK, "ended-state read");
    CHECK_EQ_INT(run.lifecycle, PF_NATIVE_LIFECYCLE_COMPLETED, "the stream did not complete");
    CHECK_EQ_INT(run.completion, PF_NATIVE_COMPLETION_STREAM_ENDED,
                 "an ended stream is not STREAM_ENDED");
    strategy_native_host_free(state.host);

    /* A callback that refuses fails the run inside the callback operation. */
    table = blank_callbacks(&calls);
    table.on_bar = refusing_on_bar;
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "refusing-words host create failed");
    if (!host) return;
    spec = twin_spec();
    CHECK_EQ_INT(strategy_configure_native_v1(host, &spec), 0, "refusing-words configure");
    CHECK_EQ_INT(strategy_native_run_v1(host, bars, n, NULL), PF_NATIVE_E_RUN_FAILED,
                 "the refusing callback did not fail the run");
    memset(&run, 0, sizeof(run));
    run.struct_size = (uint32_t)sizeof(run);
    CHECK_EQ_INT(strategy_native_state_v1(host, &run), PF_NATIVE_OK, "refused-state read");
    CHECK(failure_code_named(run.failure_code) && failure_operation_named(run.failure_operation),
          "a callback failure's words name no C enumerator");
    CHECK_EQ_INT(run.failure_code, PF_NATIVE_FAILURE_CALLBACK_EXCEPTION,
                 "a refusing callback is not CALLBACK_EXCEPTION");
    CHECK_EQ_INT(PF_NATIVE_FAILURE_CALLBACK, PF_NATIVE_FAILURE_CALLBACK_EXCEPTION,
                 "the historical callback macro left its enumerator");
    CHECK_EQ_INT(run.failure_operation, PF_NATIVE_OPERATION_CALLBACK,
                 "a refusing callback failed another operation");
    strategy_native_host_free(host);

    /* A base-spec word the kernel refuses fails the host at configure --
     * the v1 entry point's documented behaviour (E22 finding 1). */
    table = blank_callbacks(NULL);
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "invalid-spec host create failed");
    if (!host) return;
    spec = twin_spec();
    spec.fee_kind = 9u;
    CHECK_EQ_INT(strategy_configure_native_v1(host, &spec), -1,
                 "an unknown fee kind configured a v1 host");
    memset(&run, 0, sizeof(run));
    run.struct_size = (uint32_t)sizeof(run);
    CHECK_EQ_INT(strategy_native_state_v1(host, &run), PF_NATIVE_OK, "invalid-spec state read");
    CHECK_EQ_INT(run.lifecycle, PF_NATIVE_LIFECYCLE_FAILED, "the refused spec left the host");
    CHECK_EQ_INT(run.failure_code, PF_NATIVE_FAILURE_INVALID_SPECIFICATION,
                 "a refused spec is not INVALID_SPECIFICATION");
    CHECK_EQ_INT(run.failure_operation, PF_NATIVE_OPERATION_CONFIGURE,
                 "a refused spec failed another operation");
    strategy_native_host_free(host);
}

/* A delivered bucket's completion: a "15" series over a "5" feed whose
 * second bucket is missing its last input, so the next bucket's first input
 * closes it LAZY_COMPLETE, while the first and third close CONFIRMED on their
 * own last bar. */
typedef struct words_bucket_state {
    int      unnamed;
    uint32_t completions;
    int      delivered;
} words_bucket_state;

static int words_on_timeframe_bar(void* user, const pf_bar_t* bar, uint32_t subscription,
                                  uint32_t completion, int64_t delivered_at_ms) {
    words_bucket_state* state = (words_bucket_state*)user;
    (void)bar;
    (void)subscription;
    (void)delivered_at_ms;
    if (!completion_kind_named(completion)) ++state->unnamed;
    state->completions |= WORD_BIT(completion);
    ++state->delivered;
    return 0;
}

static void check_readout_words_buckets(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext;
    pf_native_subscription_v1 row;
    pf_native_callbacks_v1 table;
    words_bucket_state state;
    pf_bar_t bars[8];
    const pf_bar_t* twin;
    pf_strategy_t host;
    int n = 0;
    int i;

    twin = pf_twin_bars(&n);
    /* 00:00 00:05 00:10 | 00:15 00:20 (00:25 missing) | 00:30 00:35 00:40 */
    for (i = 0; i < 8; ++i) {
        bars[i] = twin[i < 5 ? i : i + 1];
    }
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_timeframe_bar = words_on_timeframe_bar;
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "bucket-words host create failed");
    if (!host) return;
    memset(&row, 0, sizeof(row));
    row.struct_size = (uint32_t)sizeof(row);
    row.tf = "15";
    row.lookahead = PF_NATIVE_LOOKAHEAD_AT_COMPLETION;
    row.gaps = PF_NATIVE_GAPS_HOLD;
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_SUBSCRIPTIONS;
    ext.subscriptions = &row;
    ext.subscriptions_n = 1u;
    spec.session_key = "native-c-api-readout-buckets";
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &spec, &ext), PF_NATIVE_OK,
                 "the bucket-words spec was refused");
    CHECK_EQ_INT(strategy_native_run_v1(host, bars, 8, NULL), PF_NATIVE_OK,
                 "the bucket-words run did not complete");
    CHECK(state.delivered >= 2, "the bucket-words run delivered too few buckets");
    CHECK(state.completions == (WORD_BIT(PF_NATIVE_COMPLETION_KIND_CONFIRMED)
                                | WORD_BIT(PF_NATIVE_COMPLETION_KIND_LAZY_COMPLETE)),
          "a bucket completion word is missing");
    CHECK_EQ_INT(state.unnamed, 0, "a bucket completion names no C enumerator");
    strategy_native_host_free(host);
}

static void check_readout_words(void) {
    check_readout_words_batch();
    check_readout_words_lifecycle();
    check_readout_words_buckets();
}

/* ── Typed setup and append refusals (lane F4, item 3) ─────────────
 *
 * The C spellings of declare_timeframe_subscriptions and
 * append_auxiliary_bars flattened every kernel refusal to PF_NATIVE_E_STATE,
 * and declare_auxiliary_feed had no C spelling at all (audit AUDIT3 E18
 * GAPs). The _ext_v1 spellings are the same calls with the same statuses,
 * plus out-parameters naming the refusal the kernel's typed answer carries:
 * a pf_native_spec_error_t at a pf_native_spec_field_t for a declaration, a
 * pf_native_append_error_t at the bar of the call for an append. An
 * out-parameter is written whenever the kernel judged the call, and left
 * alone when the C layer refused first. */

#define TYPED_UNTOUCHED 0xdeadbeefu
#define TYPED_CALLS 7

typedef struct typed_state {
    aux_state     buckets;   /* first: aux_on_timeframe_bar reads it */
    pf_strategy_t host;
    int           rc[TYPED_CALLS];
    uint32_t      error[TYPED_CALLS];
    uint32_t      field[TYPED_CALLS];
} typed_state;

static int typed_on_run_begin(void* user) {
    typed_state* state = (typed_state*)user;
    pf_native_subscription_v1 row;
    pf_native_subscription_v1 rows[2];
    const uint32_t sources[2] = {PF_NATIVE_SERIES_SOURCE_INPUT,
                                 PF_NATIVE_SERIES_SOURCE_AUXILIARY_FEED};
    int i;
    for (i = 0; i < TYPED_CALLS; ++i) {
        state->error[i] = TYPED_UNTOUCHED;
        state->field[i] = TYPED_UNTOUCHED;
    }
    memset(&row, 0, sizeof(row));
    row.struct_size = (uint32_t)sizeof(row);
    /* 0: a series finer than the 15-minute input. */
    row.tf = "5";
    state->rc[0] = strategy_native_declare_subscriptions_ext_v1(state->host, &row, 1, NULL,
                                                                &state->error[0],
                                                                &state->field[0]);
    /* 1: a literal no timeframe parses. */
    row.tf = "fortnight";
    state->rc[1] = strategy_native_declare_subscriptions_ext_v1(state->host, &row, 1, NULL,
                                                                &state->error[1],
                                                                &state->field[1]);
    /* 2: a word the C layer refuses before the kernel sees the list. */
    row.tf = "60";
    row.lookahead = 7u;
    state->rc[2] = strategy_native_declare_subscriptions_ext_v1(state->host, &row, 1, NULL,
                                                                &state->error[2],
                                                                &state->field[2]);
    row.lookahead = PF_NATIVE_LOOKAHEAD_AT_COMPLETION;
    /* 3: a feed no finer than the input. */
    state->rc[3] = strategy_native_declare_auxiliary_feed_v1(state->host, "15", aux_minutes, 15,
                                                             &state->error[3], &state->field[3]);
    /* 4: the one-minute feed, then 5: an hour from the input and five
     * minutes from the feed -- the feed first, as the kernel judges them. */
    state->rc[4] = strategy_native_declare_auxiliary_feed_v1(state->host, "1", aux_minutes,
                                                             AUX_MINUTES, &state->error[4],
                                                             &state->field[4]);
    rows[0] = row;
    rows[1] = row;
    rows[1].tf = "5";
    state->rc[5] = strategy_native_declare_subscriptions_ext_v1(state->host, rows, 2, sources,
                                                                &state->error[5],
                                                                &state->field[5]);
    /* 6: withdrawing the feed would strand the feed-built series. */
    state->rc[6] = strategy_native_declare_auxiliary_feed_v1(state->host, NULL, NULL, 0,
                                                             &state->error[6], &state->field[6]);
    return 0;
}

static void check_typed_declarations(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    typed_state state;
    uint32_t error = TYPED_UNTOUCHED;
    uint32_t field = TYPED_UNTOUCHED;
    pf_native_subscription_v1 row;

    aux_fill();
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_run_begin = typed_on_run_begin;
    table.on_timeframe_bar = aux_on_timeframe_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "typed-declaration host create failed");
    if (!state.host) return;
    spec.session_key = "native-c-api-typed-declarations";
    spec.input_tf = "15";
    spec.script_tf = "15";
    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0,
                 "the typed-declaration spec was refused");

    /* Outside on_run_begin nothing is judged: the phase is the refusal. */
    memset(&row, 0, sizeof(row));
    row.struct_size = (uint32_t)sizeof(row);
    row.tf = "60";
    CHECK_EQ_INT(strategy_native_declare_subscriptions_ext_v1(state.host, &row, 1, NULL, &error,
                                                              &field),
                 PF_NATIVE_E_STATE, "a declaration outside on_run_begin was staged");
    CHECK_EQ_INT(error, PF_NATIVE_SPEC_ERROR_WRONG_PHASE, "an early declaration is not WRONG_PHASE");
    CHECK_EQ_INT(field, PF_NATIVE_SPEC_FIELD_NONE, "a phase refusal named a field");
    error = field = TYPED_UNTOUCHED;
    CHECK_EQ_INT(strategy_native_declare_auxiliary_feed_v1(state.host, "1", aux_minutes, 15,
                                                           &error, &field),
                 PF_NATIVE_E_STATE, "a feed declared outside on_run_begin was staged");
    CHECK_EQ_INT(error, PF_NATIVE_SPEC_ERROR_WRONG_PHASE, "an early feed is not WRONG_PHASE");
    CHECK_EQ_INT(field, PF_NATIVE_SPEC_FIELD_NONE, "a phase refusal named a field");
    /* The C layer's own refusals come first and write nothing. */
    error = field = TYPED_UNTOUCHED;
    CHECK_EQ_INT(strategy_native_declare_auxiliary_feed_v1(state.host, "1", NULL, 3, &error,
                                                           &field),
                 PF_NATIVE_E_ARGUMENT, "a feed of NULL bars was accepted");
    CHECK_EQ_INT(strategy_native_declare_auxiliary_feed_v1(state.host, NULL, aux_minutes, 3,
                                                           &error, &field),
                 PF_NATIVE_E_ARGUMENT, "a withdrawal carrying bars was accepted");
    CHECK_EQ_INT(strategy_native_declare_subscriptions_ext_v1(state.host, NULL, 2, NULL, &error,
                                                              &field),
                 PF_NATIVE_E_ARGUMENT, "a NULL list of two rows was accepted");
    CHECK(error == TYPED_UNTOUCHED && field == TYPED_UNTOUCHED,
          "a refusal the kernel never judged wrote its out-parameters");
    CHECK_EQ_INT(strategy_native_declare_auxiliary_feed_v1(NULL, "1", aux_minutes, 3, NULL, NULL),
                 PF_NATIVE_E_HANDLE, "a feed was declared on a NULL handle");

    CHECK_EQ_INT(strategy_native_run_v1(state.host, aux_inputs, AUX_INPUTS, NULL), PF_NATIVE_OK,
                 "the typed-declaration run did not complete");
    CHECK_EQ_INT(state.rc[0], PF_NATIVE_E_STATE, "a finer series was staged");
    CHECK_EQ_INT(state.error[0], PF_NATIVE_SPEC_ERROR_SUBSCRIPTION_FINER_THAN_INPUT,
                 "a finer series is not SUBSCRIPTION_FINER_THAN_INPUT");
    CHECK_EQ_INT(state.field[0], PF_NATIVE_SPEC_FIELD_SUBSCRIPTION_TIMEFRAME,
                 "a finer series named another field");
    CHECK_EQ_INT(state.rc[1], PF_NATIVE_E_STATE, "an unparsed series was staged");
    CHECK_EQ_INT(state.error[1], PF_NATIVE_SPEC_ERROR_INVALID_SUBSCRIPTION_TIMEFRAME,
                 "an unparsed series is not INVALID_SUBSCRIPTION_TIMEFRAME");
    CHECK_EQ_INT(state.field[1], PF_NATIVE_SPEC_FIELD_SUBSCRIPTION_TIMEFRAME,
                 "an unparsed series named another field");
    CHECK_EQ_INT(state.rc[2], PF_NATIVE_E_TAG, "an unknown lookahead word was staged");
    CHECK(state.error[2] == TYPED_UNTOUCHED && state.field[2] == TYPED_UNTOUCHED,
          "the C layer's tag refusal wrote the kernel's out-parameters");
    CHECK_EQ_INT(state.rc[3], PF_NATIVE_E_STATE, "a coarse feed was staged");
    CHECK_EQ_INT(state.error[3], PF_NATIVE_SPEC_ERROR_AUXILIARY_FEED_NOT_FINER_THAN_INPUT,
                 "a coarse feed is not AUXILIARY_FEED_NOT_FINER_THAN_INPUT");
    CHECK_EQ_INT(state.field[3], PF_NATIVE_SPEC_FIELD_AUXILIARY_FEED_TIMEFRAME,
                 "a coarse feed named another field");
    CHECK_EQ_INT(state.rc[4], PF_NATIVE_OK, "the one-minute feed was refused");
    CHECK(state.error[4] == PF_NATIVE_SPEC_ERROR_NONE && state.field[4] == PF_NATIVE_SPEC_FIELD_NONE,
          "an applied feed named a refusal");
    CHECK_EQ_INT(state.rc[5], PF_NATIVE_OK, "the feed-built series were refused");
    CHECK(state.error[5] == PF_NATIVE_SPEC_ERROR_NONE && state.field[5] == PF_NATIVE_SPEC_FIELD_NONE,
          "applied series named a refusal");
    CHECK_EQ_INT(state.rc[6], PF_NATIVE_E_STATE, "a stranding withdrawal was applied");
    CHECK_EQ_INT(state.error[6], PF_NATIVE_SPEC_ERROR_SUBSCRIPTION_WITHOUT_AUXILIARY_FEED,
                 "a stranding withdrawal is not SUBSCRIPTION_WITHOUT_AUXILIARY_FEED");
    CHECK_EQ_INT(state.field[6], PF_NATIVE_SPEC_FIELD_SUBSCRIPTION_SOURCE,
                 "a stranding withdrawal named another field");
    /* What ran is what the host declared at begin, bucket for bucket. */
    CHECK_EQ_INT(state.buckets.from_input, 2, "the begin-declared hour series");
    CHECK_EQ_INT(state.buckets.from_feed, 24, "the begin-declared feed-built five-minute series");
    CHECK_EQ_INT(state.buckets.wrong, 0, "a begin-declared feed bucket is not the hand-derived one");
    strategy_native_host_free(state.host);
}

/* An append's refusal by name and by the bar of the call it stopped on. */
static void check_typed_appends(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_subscription_v1 rows[2];
    const uint32_t sources[2] = {PF_NATIVE_SERIES_SOURCE_INPUT,
                                 PF_NATIVE_SERIES_SOURCE_AUXILIARY_FEED};
    pf_native_run_spec_ext_v1 ext;
    pf_native_callbacks_v1 table;
    pf_native_state_v1 run;
    aux_state state;
    pf_strategy_t host;
    pf_bar_t pair[2];
    pf_bar_t bent;
    uint32_t error = TYPED_UNTOUCHED;
    int32_t index = -7;

    aux_fill();
    spec.session_key = "native-c-api-typed-appends";
    spec.input_tf = "15";
    spec.script_tf = "15";
    memset(rows, 0, sizeof(rows));
    rows[0].struct_size = (uint32_t)sizeof(rows[0]);
    rows[0].tf = "60";
    rows[1].struct_size = (uint32_t)sizeof(rows[1]);
    rows[1].tf = "5";

    /* A stream with no feed has nothing to append to. */
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "no-feed append host create failed");
    if (!host) return;
    CHECK_EQ_INT(strategy_configure_native_v1(host, &spec), 0, "the no-feed spec was refused");
    CHECK_EQ_INT(strategy_native_append_auxiliary_bars_ext_v1(host, &aux_minutes[60], 1, &error,
                                                              &index),
                 PF_NATIVE_E_STATE, "an append before any run was accepted");
    CHECK_EQ_INT(error, PF_NATIVE_APPEND_ERROR_NOT_REALTIME, "an append before any run");
    CHECK_EQ_INT(strategy_stream_begin(host, aux_inputs, 4, "15", "15"), 0,
                 "the no-feed stream did not begin");
    error = TYPED_UNTOUCHED;
    CHECK_EQ_INT(strategy_native_append_auxiliary_bars_ext_v1(host, &aux_minutes[60], 1, &error,
                                                              &index),
                 PF_NATIVE_E_STATE, "an append to no feed was accepted");
    CHECK_EQ_INT(error, PF_NATIVE_APPEND_ERROR_NO_AUXILIARY_FEED, "an append to no feed");
    CHECK_EQ_INT(index, 0, "a whole-call refusal named a bar");
    strategy_native_host_free(host);

    /* The feed declared as far as minute 49: the warmup's four inputs accept
     * every period up to minute 60, so minute 50 is after the feed yet inside
     * a period already accepted. */
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_timeframe_bar = aux_on_timeframe_bar;
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "typed append host create failed");
    if (!host) return;
    ext = aux_ext(rows, sources, 50);
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &spec, &ext), PF_NATIVE_OK,
                 "the typed-append feed was refused");
    CHECK_EQ_INT(strategy_stream_begin(host, aux_inputs, 4, "15", "15"), 0,
                 "the typed-append stream did not begin");
    error = TYPED_UNTOUCHED;
    index = -7;
    CHECK_EQ_INT(strategy_native_append_auxiliary_bars_ext_v1(host, &aux_minutes[50], 1, &error,
                                                              &index),
                 PF_NATIVE_E_STATE, "a bar of an accepted period was appended");
    CHECK_EQ_INT(error, PF_NATIVE_APPEND_ERROR_INPUT_PERIOD_ALREADY_ACCEPTED,
                 "a bar of an accepted period");
    CHECK_EQ_INT(index, 0, "the accepted-period refusal named a bar");
    pair[0] = aux_minutes[61];
    pair[1] = aux_minutes[60];
    CHECK_EQ_INT(strategy_native_append_auxiliary_bars_ext_v1(host, pair, 2, &error, &index),
                 PF_NATIVE_E_STATE, "unordered bars were appended");
    CHECK_EQ_INT(error, PF_NATIVE_APPEND_ERROR_UNORDERED_BARS, "unordered bars");
    CHECK_EQ_INT(index, 1, "the unordered refusal stopped on another bar");
    pair[0] = aux_minutes[60];
    bent = aux_minutes[61];
    bent.high = bent.low - 1.0;
    pair[1] = bent;
    CHECK_EQ_INT(strategy_native_append_auxiliary_bars_ext_v1(host, pair, 2, &error, &index),
                 PF_NATIVE_E_STATE, "a bar with invalid OHLCV was appended");
    CHECK_EQ_INT(error, PF_NATIVE_APPEND_ERROR_INVALID_BAR, "a bar with invalid OHLCV");
    CHECK_EQ_INT(index, 1, "the invalid-bar refusal stopped on another bar");
    /* The C layer screens a NULL array itself: nothing written. */
    error = TYPED_UNTOUCHED;
    index = -7;
    CHECK_EQ_INT(strategy_native_append_auxiliary_bars_ext_v1(host, NULL, 2, &error, &index),
                 PF_NATIVE_E_ARGUMENT, "a NULL append array was accepted");
    CHECK(error == TYPED_UNTOUCHED && index == -7,
          "the C layer's own refusal wrote the kernel's out-parameters");
    /* None of it touched the stream: the next input's own bars append. */
    CHECK_EQ_INT(strategy_native_append_auxiliary_bars_ext_v1(host, &aux_minutes[60], 15, &error,
                                                              &index),
                 PF_NATIVE_OK, "a live append was refused");
    CHECK(error == PF_NATIVE_APPEND_ERROR_NONE && index == 0, "an applied append named a refusal");
    CHECK_EQ_INT(strategy_stream_push_bar(host, &aux_inputs[4]), 0, "the live input was refused");
    CHECK_EQ_INT(strategy_stream_end(host, 0), 0, "the typed-append stream did not end");
    memset(&run, 0, sizeof(run));
    run.struct_size = (uint32_t)sizeof(run);
    CHECK_EQ_INT(strategy_native_state_v1(host, &run), PF_NATIVE_OK, "typed-append state read");
    CHECK_EQ_INT(run.lifecycle, PF_NATIVE_LIFECYCLE_COMPLETED,
                 "a refused append failed the stream");
    strategy_native_host_free(host);
}

static void check_typed_setup_refusals(void) {
    check_typed_declarations();
    check_typed_appends();
}

/* The lifecycle word, and the failure word beside it, of one handle. */
static uint32_t configure_lifecycle(pf_strategy_t host, uint32_t* failure) {
    pf_native_state_v1 state;
    memset(&state, 0, sizeof(state));
    state.struct_size = (uint32_t)sizeof(state);
    if (strategy_native_state_v1(host, &state) != PF_NATIVE_OK) return 0xffffffffu;
    if (failure) *failure = state.failure_code;
    return state.lifecycle;
}

/* A run that asks for a typed configure from inside itself (Running) at its
 * second calculation, and requests a cooperative abort at its fifth. */
typedef struct typed_abort_state {
    pf_strategy_t host;
    int           calls;
    int           in_run_rc;
    uint32_t      in_run_error;
    uint32_t      in_run_field;
    uint32_t      in_run_lifecycle;
} typed_abort_state;

static int typed_abort_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    typed_abort_state* state = (typed_abort_state*)user;
    pf_native_run_spec_v1 next = twin_spec();
    pf_native_run_spec_ext_v1 ext;
    (void)bar;
    (void)at;
    ++state->calls;
    if (state->calls == 2) {
        memset(&ext, 0, sizeof(ext));
        ext.struct_size = (uint32_t)sizeof(ext);
        ext.version = PF_NATIVE_API_VERSION;
        next.run_number = 2;
        state->in_run_error = state->in_run_field = TYPED_UNTOUCHED;
        state->in_run_rc = strategy_configure_native_ext_result_v1(state->host, &next, &ext,
                                                                    &state->in_run_error,
                                                                    &state->in_run_field);
        state->in_run_lifecycle = configure_lifecycle(state->host, NULL);
    }
    if (state->calls == 5) strategy_request_abort(state->host);
    return 0;
}

/* Configure has two additive C contracts. The legacy base call still hands a
 * refused value to the kernel and therefore latches Failed; the typed
 * extension validates first and names both value refusals and the two reuse
 * guards the C++ configure path owns. Its out-parameters also decide which
 * phases it accepts: NULL keeps the Unconfigured-only rule, a typed call
 * configures a Completed or aborted handle's next run. */
static void check_typed_configure_refusals(void) {
    pf_native_callbacks_v1 table = blank_callbacks(NULL);
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext;
    pf_native_state_v1 state;
    typed_abort_state aborted;
    uint32_t error;
    uint32_t field;
    uint32_t failure;
    pf_strategy_t host;
    const pf_bar_t* bars;
    int n = 0;

    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;

    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "typed configure host create failed");
    if (!host) return;
    {
        pf_native_run_spec_v1 invalid = spec;
        invalid.initial_capital = 0.0;
        error = field = TYPED_UNTOUCHED;
        CHECK_EQ_INT(strategy_configure_native_ext_result_v1(host, &invalid, &ext, &error, &field),
                     PF_NATIVE_E_ARGUMENT, "typed configure accepted an invalid capital");
        CHECK_EQ_INT(error, PF_NATIVE_SPEC_ERROR_NOT_FINITE_POSITIVE,
                     "typed configure did not name the invalid capital");
        CHECK_EQ_INT(field, PF_NATIVE_SPEC_FIELD_INITIAL_CAPITAL,
                     "typed configure named another field for invalid capital");
        memset(&state, 0, sizeof(state));
        state.struct_size = (uint32_t)sizeof(state);
        CHECK_EQ_INT(strategy_native_state_v1(host, &state), PF_NATIVE_OK,
                     "typed configure state read after value refusal");
        CHECK_EQ_INT(state.lifecycle, PF_NATIVE_LIFECYCLE_UNCONFIGURED,
                     "typed configure value refusal changed the lifecycle");
        error = field = TYPED_UNTOUCHED;
        CHECK_EQ_INT(strategy_configure_native_ext_result_v1(host, &spec, &ext, &error, &field),
                     PF_NATIVE_OK, "typed configure could not apply after a value refusal");
        CHECK(error == PF_NATIVE_SPEC_ERROR_NONE && field == PF_NATIVE_SPEC_FIELD_NONE,
              "typed configure success did not clear its typed pair");
        CHECK_EQ_INT(configure_lifecycle(host, NULL), PF_NATIVE_LIFECYCLE_READY,
                     "typed retry did not leave the host Ready");
    }
    strategy_native_host_free(host);

    /* The frozen base entry point keeps its historical terminal refusal. */
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "legacy configure host create failed");
    if (host) {
        pf_native_run_spec_v1 invalid = spec;
        invalid.initial_capital = 0.0;
        CHECK_EQ_INT(strategy_configure_native_v1(host, &invalid), -1,
                     "legacy configure accepted an invalid capital");
        memset(&state, 0, sizeof(state));
        state.struct_size = (uint32_t)sizeof(state);
        CHECK_EQ_INT(strategy_native_state_v1(host, &state), PF_NATIVE_OK,
                     "legacy configure state read");
        CHECK_EQ_INT(state.lifecycle, PF_NATIVE_LIFECYCLE_FAILED,
                     "legacy configure value refusal did not latch Failed");
        CHECK_EQ_INT(state.failure_code, PF_NATIVE_FAILURE_INVALID_SPECIFICATION,
                     "legacy configure value refusal latched another failure");
        strategy_native_host_free(host);
    }

    bars = pf_twin_bars(&n);

    /* Reused-host session key refusal: the typed route lets the kernel name it. */
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "session-key reuse host create failed");
    if (host) {
        CHECK_EQ_INT(strategy_configure_native_v1(host, &spec), PF_NATIVE_OK,
                     "session-key reuse initial configure");
        CHECK_EQ_INT(strategy_native_run_v1(host, bars, n, NULL), PF_NATIVE_OK,
                     "session-key reuse initial run");
        {
            pf_native_run_spec_v1 changed = spec;
            changed.session_key = "native-c-api-session-key-changed";
            changed.run_number = 2;
            error = field = TYPED_UNTOUCHED;
            CHECK_EQ_INT(strategy_configure_native_ext_result_v1(host, &changed, &ext,
                                                                 &error, &field),
                         PF_NATIVE_E_ARGUMENT, "a reused session key was accepted");
            CHECK_EQ_INT(error, PF_NATIVE_SPEC_ERROR_SESSION_KEY_CHANGED_ON_REUSE,
                         "the reused session key refusal was not typed");
            CHECK_EQ_INT(field, PF_NATIVE_SPEC_FIELD_SESSION_KEY,
                         "the reused session key refusal named another field");
            /* The kernel latches the Completed handle it refused a reuse of,
             * and no configure call accepts it again. */
            failure = TYPED_UNTOUCHED;
            CHECK_EQ_INT(configure_lifecycle(host, &failure), PF_NATIVE_LIFECYCLE_FAILED,
                         "a refused reuse left the Completed handle usable");
            CHECK_EQ_INT(failure, PF_NATIVE_FAILURE_CONTRACT,
                         "a refused reuse latched another failure");
            changed.session_key = spec.session_key;
            error = field = TYPED_UNTOUCHED;
            CHECK_EQ_INT(strategy_configure_native_ext_result_v1(host, &changed, &ext,
                                                                 &error, &field),
                         PF_NATIVE_E_STATE, "a contract-failed handle was configured again");
            CHECK(error == PF_NATIVE_SPEC_ERROR_WRONG_PHASE && field == PF_NATIVE_SPEC_FIELD_NONE,
                  "a contract-failed handle was not refused as WrongPhase");
        }
        strategy_native_host_free(host);
    }

    /* Reused-host high-water refusal: same key, consumed number again. */
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "high-water reuse host create failed");
    if (host) {
        CHECK_EQ_INT(strategy_configure_native_v1(host, &spec), PF_NATIVE_OK,
                     "high-water reuse initial configure");
        CHECK_EQ_INT(strategy_native_run_v1(host, bars, n, NULL), PF_NATIVE_OK,
                     "high-water reuse initial run");
        {
            pf_native_run_spec_v1 repeated = spec;
            error = field = TYPED_UNTOUCHED;
            CHECK_EQ_INT(strategy_configure_native_ext_result_v1(host, &repeated, &ext,
                                                                 &error, &field),
                         PF_NATIVE_E_ARGUMENT, "a consumed run number was accepted");
            CHECK_EQ_INT(error, PF_NATIVE_SPEC_ERROR_RUN_NUMBER_NOT_ABOVE_CONSUMED_HIGH_WATER,
                         "the high-water refusal was not typed");
            CHECK_EQ_INT(field, PF_NATIVE_SPEC_FIELD_RUN_NUMBER,
                         "the high-water refusal named another field");
        }
        strategy_native_host_free(host);
    }

    /* A Completed handle: NULL out-parameters keep the Unconfigured-only rule
     * and move nothing; an unknown enumerator on the handle a typed call
     * accepts leaves the pair untouched; the typed call then configures the
     * next run, and the Ready handle it leaves is a WrongPhase refusal. */
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "completed reuse host create failed");
    if (host) {
        pf_native_run_spec_v1 next = spec;
        next.run_number = 2;
        CHECK_EQ_INT(strategy_configure_native_v1(host, &spec), PF_NATIVE_OK,
                     "completed reuse initial configure");
        CHECK_EQ_INT(strategy_native_run_v1(host, bars, n, NULL), PF_NATIVE_OK,
                     "completed reuse initial run");
        CHECK_EQ_INT(strategy_configure_native_ext_result_v1(host, &next, &ext, NULL, NULL),
                     PF_NATIVE_E_STATE, "an untyped call configured a Completed handle");
        CHECK_EQ_INT(configure_lifecycle(host, NULL), PF_NATIVE_LIFECYCLE_COMPLETED,
                     "an untyped refusal moved the Completed handle");
        {
            pf_native_run_spec_v1 tagged = next;
            tagged.fee_kind = 99u;
            error = field = TYPED_UNTOUCHED;
            CHECK_EQ_INT(strategy_configure_native_ext_result_v1(host, &tagged, &ext,
                                                                 &error, &field),
                         PF_NATIVE_E_TAG, "an unknown fee kind was accepted on reuse");
            CHECK(error == TYPED_UNTOUCHED && field == TYPED_UNTOUCHED,
                  "a tag refusal wrote the typed pair");
            CHECK_EQ_INT(configure_lifecycle(host, NULL), PF_NATIVE_LIFECYCLE_COMPLETED,
                         "a tag refusal moved the Completed handle");
        }
        error = field = TYPED_UNTOUCHED;
        CHECK_EQ_INT(strategy_configure_native_ext_result_v1(host, &next, &ext, &error, &field),
                     PF_NATIVE_OK, "a typed call did not configure the Completed handle's next run");
        CHECK(error == PF_NATIVE_SPEC_ERROR_NONE && field == PF_NATIVE_SPEC_FIELD_NONE,
              "a typed reuse did not clear its pair");
        CHECK_EQ_INT(configure_lifecycle(host, NULL), PF_NATIVE_LIFECYCLE_READY,
                     "a typed reuse did not leave the handle Ready");
        next.run_number = 3;
        error = field = TYPED_UNTOUCHED;
        CHECK_EQ_INT(strategy_configure_native_ext_result_v1(host, &next, &ext, &error, &field),
                     PF_NATIVE_E_STATE, "a Ready handle was configured again");
        CHECK(error == PF_NATIVE_SPEC_ERROR_WRONG_PHASE && field == PF_NATIVE_SPEC_FIELD_NONE,
              "a Ready handle was not refused as WrongPhase");
        CHECK_EQ_INT(configure_lifecycle(host, NULL), PF_NATIVE_LIFECYCLE_READY,
                     "a WrongPhase refusal moved the Ready handle");
        strategy_native_host_free(host);
    }

    /* A run aborted from inside a callback: a typed call from inside the run
     * is a WrongPhase refusal that moves nothing; after it, a refused reuse
     * keeps the abort, and the next run is configured on the same handle. */
    {
        pf_native_callbacks_v1 aborting;
        memset(&aborted, 0, sizeof(aborted));
        aborting = blank_callbacks(&aborted);
        aborting.on_bar = typed_abort_on_bar;
        host = strategy_native_host_create_v1(&aborting);
        CHECK(host != NULL, "aborted reuse host create failed");
    }
    if (host) {
        pf_native_run_spec_v1 changed = spec;
        pf_native_run_spec_v1 next = spec;
        changed.session_key = "native-c-api-session-key-changed";
        changed.run_number = 2;
        next.run_number = 2;
        aborted.host = host;
        CHECK_EQ_INT(strategy_configure_native_v1(host, &spec), PF_NATIVE_OK,
                     "aborted reuse initial configure");
        CHECK_EQ_INT(strategy_native_run_v1(host, bars, n, NULL), PF_NATIVE_E_RUN_FAILED,
                     "a run that requested an abort completed");
        CHECK_EQ_INT(aborted.in_run_rc, PF_NATIVE_E_STATE,
                     "a typed configure was accepted inside the run");
        CHECK(aborted.in_run_error == PF_NATIVE_SPEC_ERROR_WRONG_PHASE
                  && aborted.in_run_field == PF_NATIVE_SPEC_FIELD_NONE,
              "an in-run typed configure was not refused as WrongPhase");
        CHECK_EQ_INT(aborted.in_run_lifecycle, PF_NATIVE_LIFECYCLE_RUNNING,
                     "an in-run typed refusal moved the run");
        failure = TYPED_UNTOUCHED;
        CHECK_EQ_INT(configure_lifecycle(host, &failure), PF_NATIVE_LIFECYCLE_FAILED,
                     "the aborted run did not fail its handle");
        CHECK_EQ_INT(failure, PF_NATIVE_FAILURE_ABORTED, "the run failed by something but its abort");
        error = field = TYPED_UNTOUCHED;
        CHECK_EQ_INT(strategy_configure_native_ext_result_v1(host, &changed, &ext, &error, &field),
                     PF_NATIVE_E_ARGUMENT, "a changed session key reused an aborted handle");
        CHECK(error == PF_NATIVE_SPEC_ERROR_SESSION_KEY_CHANGED_ON_REUSE
                  && field == PF_NATIVE_SPEC_FIELD_SESSION_KEY,
              "the aborted handle's session key refusal was not typed");
        failure = TYPED_UNTOUCHED;
        CHECK_EQ_INT(configure_lifecycle(host, &failure), PF_NATIVE_LIFECYCLE_FAILED,
                     "a refused reuse moved the aborted handle");
        CHECK_EQ_INT(failure, PF_NATIVE_FAILURE_ABORTED, "a refused reuse replaced the abort");
        error = field = TYPED_UNTOUCHED;
        CHECK_EQ_INT(strategy_configure_native_ext_result_v1(host, &next, &ext, &error, &field),
                     PF_NATIVE_OK, "a typed call did not configure the aborted handle's next run");
        CHECK(error == PF_NATIVE_SPEC_ERROR_NONE && field == PF_NATIVE_SPEC_FIELD_NONE,
              "an aborted handle's reuse did not clear its pair");
        CHECK_EQ_INT(configure_lifecycle(host, NULL), PF_NATIVE_LIFECYCLE_READY,
                     "an aborted handle's reuse did not leave it Ready");
        strategy_native_host_free(host);
    }
}

/* ── The arm relation and the sizing query (lane F4, item 4) ───────
 *
 * Two of the generic hooks the Pine adapter uses had no C route: the arm
 * options of a WaitForApplied child -- `first_match` (does the armed child
 * trade on its owner's own fill print?) and `scope` (does a closing child
 * close its owner's lot, or the whole book that fill left?) -- and
 * native_sized_units, the kernel's sizing function as a pure query. The
 * request's additive arm tail carries the first two. The query is
 * strategy_native_sized_units_v1, which reads a SIZED request's own sizing
 * block. */

#define ARM_PARENT_UNITS 2.0
#define ARM_ADD_UNITS    3.0
#define ARM_TAKE_PROFIT  106.5   /* bar 5 reaches it on its way up (high 107) */
#define ARM_EARLY_LIMIT  100.5   /* bar 1's own open, 101, already satisfies it */

typedef struct arm_state {
    pf_strategy_t host;
    int           failures;
    int           calculations;
    int           case_id;          /* see arm_on_bar */
    uint64_t      parent;
    uint64_t      child;
    int           child_rc;
    uint32_t      child_reject;
    int           child_fills;
    int64_t       parent_fill_ms;
    uint32_t      parent_fill_phase;
    int64_t       child_fill_ms;
    uint32_t      child_fill_phase;
    double        child_fill_price;
} arm_state;

enum {
    ARM_CASE_AT_PRINT = 0,     /* AT_ARM_PRINT child limit already satisfied by the print */
    ARM_CASE_AFTER_PRINT = 1,  /* the same child, AFTER_ARM_PRINT */
    ARM_CASE_OWNER_LOT = 2,    /* a flatten child, OWNER_LOT, after a later add */
    ARM_CASE_BOOK = 3          /* the same child, BOOK */
};

static int arm_on_applied(void* user, const pf_native_applied_v1* applied,
                          const pf_native_decision_v1* at) {
    arm_state* state = (arm_state*)user;
    (void)at;
    if (applied->incarnation == state->parent) {
        pf_native_event_v1 row;
        int written;
        memset(&row, 0, sizeof(row));
        written = strategy_native_events_v1(state->host, applied->ordinal - 1u, &row, 1);
        if (written == 1) {
            state->parent_fill_ms = row.effective_time_ms;
            state->parent_fill_phase = row.path_phase;
        }
    }
    if (applied->incarnation == state->child) {
        pf_native_event_v1 row;
        memset(&row, 0, sizeof(row));
        if (strategy_native_events_v1(state->host, applied->ordinal - 1u, &row, 1) == 1) {
            state->child_fill_ms = row.effective_time_ms;
            state->child_fill_phase = row.path_phase;
        }
        state->child_fill_price = applied->resolved_price;
        if (state->case_id == ARM_CASE_BOOK) {
            /* The book at 106.5 holds the parent's 2 plus the later 3. */
            LCHECK(state, applied->closed_units == 5.0, "the book exit did not sell all five units");
        }
        ++state->child_fills;
    }
    return 0;
}

static int arm_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    arm_state* state = (arm_state*)user;
    pf_native_request_v1 request;
    (void)bar;
    (void)at;
    ++state->calculations;
    if (state->calculations == 1) {
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = ARM_PARENT_UNITS;
        request.trigger = PF_NATIVE_TRIGGER_MARKET;
        request.label = "arm-parent";
        LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->parent, NULL)
                          == PF_NATIVE_OK,
               "the arm parent was refused");
        request = blank_request();
        request.owner = PF_NATIVE_OWNER_WAIT_FOR_APPLIED;
        request.owner_n = 1u;
        request.owner_incarnations = &state->parent;
        request.trigger = PF_NATIVE_TRIGGER_LIMIT;
        request.label = "arm-child";
        switch (state->case_id) {
        case ARM_CASE_AT_PRINT:
        case ARM_CASE_AFTER_PRINT:
            request.intent = PF_NATIVE_INTENT_REDUCE;
            request.reduce_size = PF_NATIVE_REDUCE_OWNER_OPENED;
            request.p1 = ARM_EARLY_LIMIT;
            request.arm_first_match = state->case_id == ARM_CASE_AT_PRINT
                ? PF_NATIVE_ARM_FIRST_MATCH_AT_ARM_PRINT
                : PF_NATIVE_ARM_FIRST_MATCH_AFTER_ARM_PRINT;
            break;
        case ARM_CASE_OWNER_LOT:
        case ARM_CASE_BOOK:
            request.intent = PF_NATIVE_INTENT_FLATTEN;
            request.p1 = ARM_TAKE_PROFIT;
            request.arm_scope = state->case_id == ARM_CASE_BOOK ? PF_NATIVE_ARM_SCOPE_BOOK
                                                                : PF_NATIVE_ARM_SCOPE_OWNER_LOT;
            break;
        }
        state->child_rc = strategy_native_submit_v1(state->host, &request, &state->child,
                                                    &state->child_reject);
    } else if (state->calculations == 2) {
        /* A later add the parent never opened. */
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = ARM_ADD_UNITS;
        request.trigger = PF_NATIVE_TRIGGER_MARKET;
        request.label = "arm-add";
        LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL) == PF_NATIVE_OK,
               "the later add was refused");
    }
    return 0;
}

static double arm_run(int case_id, arm_state* state) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    const pf_bar_t* bars;
    double units = -1.0;
    int n = 0;

    memset(state, 0, sizeof(*state));
    state->case_id = case_id;
    table = blank_callbacks(state);
    table.on_bar = arm_on_bar;
    table.on_applied = arm_on_applied;
    state->host = strategy_native_host_create_v1(&table);
    CHECK(state->host != NULL, "arm host create failed");
    if (!state->host) return units;
    spec.session_key = "native-c-api-arm-tail";
    CHECK_EQ_INT(strategy_configure_native_v1(state->host, &spec), 0, "the arm spec was refused");
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state->host, bars, 8, NULL), PF_NATIVE_OK,
                 "the arm run did not complete");
    CHECK_EQ_INT(state->failures, 0, "in-callback arm rows failed");
    strategy_native_position_v1(state->host, &units, NULL, NULL);
    strategy_native_host_free(state->host);
    return units;
}

static void check_arm_relation_tail(void) {
    arm_state state;
    double units;

    /* first_match: a child whose level the owner's own fill print already
     * satisfies trades AT that print under AT_ARM_PRINT, and only on the
     * path after it under AFTER_ARM_PRINT. */
    arm_run(ARM_CASE_AT_PRINT, &state);
    CHECK_EQ_INT(state.child_rc, PF_NATIVE_OK, "an AT_ARM_PRINT child was refused");
    CHECK_EQ_INT(state.child_fills, 1, "the AT_ARM_PRINT child did not fill");
    CHECK(state.child_fill_ms == state.parent_fill_ms
              && state.child_fill_phase == PF_NATIVE_PATH_PHASE_OPEN,
          "the AT_ARM_PRINT child did not trade on its owner's own print");
    arm_run(ARM_CASE_AFTER_PRINT, &state);
    CHECK_EQ_INT(state.child_rc, PF_NATIVE_OK, "an AFTER_ARM_PRINT child was refused");
    CHECK_EQ_INT(state.child_fills, 1, "the AFTER_ARM_PRINT child did not fill");
    CHECK(!(state.child_fill_ms == state.parent_fill_ms
            && state.child_fill_phase == PF_NATIVE_PATH_PHASE_OPEN),
          "the AFTER_ARM_PRINT child traded on its owner's own print");

    /* scope: a flatten child closes its owner's lot, or the whole book. */
    units = arm_run(ARM_CASE_OWNER_LOT, &state);
    CHECK_EQ_INT(state.child_rc, PF_NATIVE_OK, "an OWNER_LOT child was refused");
    CHECK(fabs(units - ARM_ADD_UNITS) < 1e-9, "an OWNER_LOT flatten closed more than its lot");
    units = arm_run(ARM_CASE_BOOK, &state);
    CHECK_EQ_INT(state.child_rc, PF_NATIVE_OK, "a BOOK child was refused");
    CHECK_EQ_INT(state.child_fills, 1, "the book exit must take both lots in one fill");
    CHECK(state.child_fill_price == ARM_TAKE_PROFIT, "the book exit missed its limit");
    CHECK(fabs(units) < 1e-9, "a BOOK flatten did not close the later add too");

    /* The relation words are refused outside WAIT_FOR_APPLIED, or unknown. */
    {
        pf_native_callbacks_v1 table = blank_callbacks(NULL);
        pf_native_run_spec_v1 spec = twin_spec();
        pf_strategy_t host = strategy_native_host_create_v1(&table);
        pf_native_request_v1 request;
        CHECK(host != NULL, "arm-refusal host create failed");
        if (!host) return;
        CHECK_EQ_INT(strategy_configure_native_v1(host, &spec), 0, "arm-refusal configure");
        CHECK_EQ_INT(PF_NATIVE_REQUEST_V1_SEED_SIZE,
                     (int)offsetof(pf_native_request_v1, reserved2) + 7,
                     "the seed layout does not end where its padding did");
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = 1.0;
        request.arm_scope = PF_NATIVE_ARM_SCOPE_BOOK;
        CHECK_EQ_INT(strategy_native_submit_v1(host, &request, NULL, NULL), PF_NATIVE_E_TAG,
                     "an arm scope outside WAIT_FOR_APPLIED was accepted");
        request.arm_scope = PF_NATIVE_ARM_SCOPE_OWNER_LOT;
        request.arm_first_match = PF_NATIVE_ARM_FIRST_MATCH_AFTER_ARM_PRINT;
        CHECK_EQ_INT(strategy_native_submit_v1(host, &request, NULL, NULL), PF_NATIVE_E_TAG,
                     "a first-match rule outside WAIT_FOR_APPLIED was accepted");
        request.arm_first_match = 9u;
        CHECK_EQ_INT(strategy_native_submit_v1(host, &request, NULL, NULL), PF_NATIVE_E_TAG,
                     "an unknown first-match word was accepted");
        request.arm_first_match = PF_NATIVE_ARM_FIRST_MATCH_AT_ARM_PRINT;
        request.reserved2[3] = 1u;
        CHECK_EQ_INT(strategy_native_submit_v1(host, &request, NULL, NULL), PF_NATIVE_E_TAG,
                     "a non-zero reserved byte was accepted");
        strategy_native_host_free(host);
    }
}

/* ── The batch tail ────────────────────────────────────────────────
 *
 * The second bar opens at 101 and reaches three orders: a sale at a limit of
 * 100, a purchase at a stop of 100.5 and one at a stop of 100.25. The last one
 * names the number of the sale's call. So it trades with the sale, and before
 * it, for it is a stop. A caller that sends the layout before this tail names
 * nothing, and the three go by their calls. */

typedef struct batch_state {
    pf_strategy_t host;
    int           failures;
    uint32_t      struct_size;
    uint64_t      ids[3];
    int           fills;
    int           turns[3];         /* which of the three each fill was */
} batch_state;

static int batch_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    static const double levels[3] = {100.0, 100.5, 100.25};
    batch_state* state = (batch_state*)user;
    uint64_t number = 0;
    int i;
    (void)bar;
    if (at->interval_index != 0) return 0;
    for (i = 0; i < 3; ++i) {
        pf_native_request_v1 request = blank_request();
        pf_native_event_v1 row;
        request.struct_size = state->struct_size;
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = i == 0 ? -1.0 : 1.0;
        request.trigger = i == 0 ? PF_NATIVE_TRIGGER_LIMIT : PF_NATIVE_TRIGGER_STOP;
        request.p1 = levels[i];
        request.batch = i == 2 ? number : 0u;
        LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->ids[i], NULL)
                          == PF_NATIVE_OK,
               "one of the three orders was refused");
        if (i != 0) continue;
        memset(&row, 0, sizeof(row));
        LCHECK(state, strategy_native_events_v1(state->host, at->ordinal, &row, 1) == 1
                          && row.kind == PF_NATIVE_EVENT_ACCEPTED
                          && row.incarnation == state->ids[0],
               "the first call's ACCEPTED event was not the next row");
        number = row.ordinal;
    }
    return 0;
}

static int batch_on_applied(void* user, const pf_native_applied_v1* applied,
                            const pf_native_decision_v1* at) {
    batch_state* state = (batch_state*)user;
    int i;
    (void)at;
    for (i = 0; i < 3; ++i) {
        if (applied->incarnation == state->ids[i] && state->fills < 3) {
            state->turns[state->fills++] = i;
        }
    }
    return 0;
}

static void check_batch_tail(void) {
    static const int wanted[2][3] = {{2, 0, 1}, {0, 1, 2}};
    int layout;
    for (layout = 0; layout < 2; ++layout) {
        pf_native_run_spec_v1 spec = twin_spec();
        pf_native_callbacks_v1 table;
        batch_state state;
        const pf_bar_t* bars;
        int n = 0;
        int i;

        memset(&state, 0, sizeof(state));
        state.struct_size = layout == 0 ? (uint32_t)sizeof(pf_native_request_v1)
                                        : PF_NATIVE_REQUEST_V1_ARM_SIZE;
        table = blank_callbacks(&state);
        table.on_bar = batch_on_bar;
        table.on_applied = batch_on_applied;
        state.host = strategy_native_host_create_v1(&table);
        CHECK(state.host != NULL, "batch host create failed");
        if (!state.host) return;
        spec.session_key = "native-c-api-batch-tail";
        CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0, "the batch spec was refused");
        bars = pf_twin_bars(&n);
        CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, 3, NULL), PF_NATIVE_OK,
                     "the batch run did not complete");
        CHECK_EQ_INT(state.failures, 0, "in-callback batch rows failed");
        CHECK_EQ_INT(state.fills, 3, "the opening did not trade all three orders");
        for (i = 0; i < 3; ++i) {
            CHECK_EQ_INT(state.turns[i], wanted[layout][i], "an order did not have its turn");
        }
        strategy_native_host_free(state.host);
    }
}

/* strategy_native_sized_units_v1: the kernel's own sizing, before a submit. */
typedef struct sized_query_state {
    pf_strategy_t host;
    int           failures;
    int           calculations;
    uint64_t      entry;
    double        filled_units;
} sized_query_state;

static pf_native_request_v1 sized_query_request(double cash) {
    pf_native_request_v1 request = blank_request();
    request.intent = PF_NATIVE_INTENT_SIZED;
    request.side = PF_NATIVE_SIDE_LONG;
    request.size_basis = PF_NATIVE_SIZE_BASIS_CASH;
    request.size_time = PF_NATIVE_SIZE_AT_MATCH;
    request.grid_policy = PF_NATIVE_GRID_EXPLICIT_UNITS;
    request.intent_value = cash;
    request.trigger = PF_NATIVE_TRIGGER_MARKET;
    return request;
}

static int sized_query_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    sized_query_state* state = (sized_query_state*)user;
    (void)bar;
    (void)at;
    if (state->calculations++ == 0) {
        pf_native_request_v1 request = sized_query_request(1000.0);
        LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->entry, NULL)
                          == PF_NATIVE_OK,
               "the sized entry was refused");
    }
    return 0;
}

static int sized_query_on_applied(void* user, const pf_native_applied_v1* applied,
                                  const pf_native_decision_v1* at) {
    sized_query_state* state = (sized_query_state*)user;
    (void)at;
    if (applied->incarnation == state->entry) {
        state->filled_units = applied->opened_units;
    }
    return 0;
}

static void check_sized_units_query(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    sized_query_state state;
    pf_native_request_v1 request;
    const pf_bar_t* bars;
    double units = 0.0;
    int n = 0;

    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = sized_query_on_bar;
    table.on_applied = sized_query_on_applied;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "sized-query host create failed");
    if (!state.host) return;

    /* Before configure there is no spec to size under: the empty. */
    request = sized_query_request(1000.0);
    CHECK_EQ_INT(strategy_native_sized_units_v1(state.host, &request, 100.0, 10000.0, 1.0,
                                                &units),
                 PF_NATIVE_ABSENT, "an unconfigured host sized a request");
    CHECK(units != units, "the empty sizing answer is not NaN");

    spec.session_key = "native-c-api-sized-query";
    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0, "sized-query configure");
    /* cash / (price * point value * fx): 1000 / (125 * 1 * 1) = 8, and 1000 /
     * (100 * 1 * 2) = 5 -- the account rate divides like the price. */
    CHECK_EQ_INT(strategy_native_sized_units_v1(state.host, &request, 125.0, 10000.0, 1.0,
                                                &units),
                 PF_NATIVE_OK, "a cash basis was not sized");
    CHECK(fabs(units - 8.0) < 1e-12, "a cash basis sized to another quantity");
    CHECK_EQ_INT(strategy_native_sized_units_v1(state.host, &request, 100.0, 10000.0, 2.0,
                                                &units),
                 PF_NATIVE_OK, "a cash basis at an account rate was not sized");
    CHECK(fabs(units - 5.0) < 1e-12, "the account rate did not divide the cash");
    /* fraction * equity: 0.25 * 10000 / 125 = 20. */
    request.size_basis = PF_NATIVE_SIZE_BASIS_EQUITY_FRACTION;
    request.intent_value = 0.25;
    CHECK_EQ_INT(strategy_native_sized_units_v1(state.host, &request, 125.0, 10000.0, 1.0,
                                                &units),
                 PF_NATIVE_OK, "an equity fraction was not sized");
    CHECK(fabs(units - 20.0) < 1e-12, "an equity fraction sized to another quantity");
    /* A basis the query cannot resolve is the documented empty. */
    request = sized_query_request(1000.0);
    CHECK_EQ_INT(strategy_native_sized_units_v1(state.host, &request, 0.0, 10000.0, 1.0,
                                                &units),
                 PF_NATIVE_ABSENT, "a zero sizing price answered a quantity");
    /* Only a SIZED request has a sizing block; a bad word is the tag error. */
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = 1.0;
    CHECK_EQ_INT(strategy_native_sized_units_v1(state.host, &request, 100.0, 10000.0, 1.0,
                                                &units),
                 PF_NATIVE_E_ARGUMENT, "a transact request was sized");
    request = sized_query_request(1000.0);
    request.side = 7u;
    CHECK_EQ_INT(strategy_native_sized_units_v1(state.host, &request, 100.0, 10000.0, 1.0,
                                                &units),
                 PF_NATIVE_E_TAG, "an unknown side was sized");
    request = sized_query_request(1000.0);
    request.struct_size = 12u;
    CHECK_EQ_INT(strategy_native_sized_units_v1(state.host, &request, 100.0, 10000.0, 1.0,
                                                &units),
                 PF_NATIVE_E_STRUCT, "a mis-sized request was sized");
    CHECK_EQ_INT(strategy_native_sized_units_v1(state.host, NULL, 100.0, 10000.0, 1.0, &units),
                 PF_NATIVE_E_ARGUMENT, "a NULL request was sized");
    CHECK_EQ_INT(strategy_native_sized_units_v1(state.host, &request, 100.0, 10000.0, 1.0, NULL),
                 PF_NATIVE_E_ARGUMENT, "a NULL answer was accepted");

    /* The query is the function the kernel sizes with: the same request,
     * submitted, opens exactly what the query answers at the call price. */
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, 4, NULL), PF_NATIVE_OK,
                 "the sized-query run did not complete");
    CHECK_EQ_INT(state.failures, 0, "in-callback sized-query rows failed");
    request = sized_query_request(1000.0);
    CHECK(state.filled_units > 0.0, "the sized entry did not fill");
    CHECK_EQ_INT(strategy_native_sized_units_v1(state.host, &request, bars[0].close,
                                                10000.0, 1.0, &units),
                 PF_NATIVE_OK, "the query refused the call price");
    CHECK(units == state.filled_units, "the query and the kernel's own sizing disagree");
    strategy_native_host_free(state.host);
}

/* ── The policy hooks' C routes ──────────────────────────────────
 *
 * The rest of the generic hooks the Pine adapter uses without a C route
 * (audit AUDIT3 §3.1 4) are answering callbacks in the table's third
 * published layout: the price half of resolve_execution_terms
 * (on_execution_terms: price, opening shape, grid policy),
 * resolve_anchored_level (on_anchored_level) and hash_host_extension
 * (on_hash_extension). Each
 * answers DEFAULT to keep the kernel's own, exactly as the C++ default
 * does, or PROVIDED to use its output. */

typedef struct terms_state {
    pf_strategy_t host;
    int           failures;
    int           calculations;
    uint64_t      buy;          /* re-priced by the hook */
    uint64_t      sell;         /* kept at the kernel's price */
    uint64_t      bad;          /* answered an unknown shape word */
    uint64_t      reversal;     /* a SIZED opening answered REVERSE_TO */
    int           buy_views;
    pf_native_terms_view_v1 buy_view;
    int           sell_views;
    pf_native_terms_view_v1 sell_view;
    double        buy_price;
    double        sell_price;
    double        reversal_units;
} terms_state;

static int terms_on_execution_terms(void* user, const pf_native_terms_view_v1* view,
                                    pf_native_terms_v1* out) {
    terms_state* state = (terms_state*)user;
    if (view->incarnation == state->buy) {
        if (state->buy_views++ == 0) state->buy_view = *view;
        out->resolved_price = view->default_resolved_price + 0.25;
        return PF_NATIVE_ANSWER_PROVIDED;
    }
    if (view->incarnation == state->sell) {
        if (state->sell_views++ == 0) state->sell_view = *view;
        out->resolved_price = -1.0;   /* ignored: the answer is DEFAULT */
        return PF_NATIVE_ANSWER_DEFAULT;
    }
    if (view->incarnation == state->bad) {
        out->shape = 9u;
        return PF_NATIVE_ANSWER_PROVIDED;
    }
    if (view->incarnation == state->reversal) {
        out->shape = PF_NATIVE_OPENING_SHAPE_REVERSE_TO;
        return PF_NATIVE_ANSWER_PROVIDED;
    }
    return PF_NATIVE_ANSWER_DEFAULT;
}

static int terms_on_applied(void* user, const pf_native_applied_v1* applied,
                            const pf_native_decision_v1* at) {
    terms_state* state = (terms_state*)user;
    (void)at;
    if (applied->incarnation == state->buy) state->buy_price = applied->resolved_price;
    if (applied->incarnation == state->sell) state->sell_price = applied->resolved_price;
    if (applied->incarnation == state->reversal) state->reversal_units = applied->opened_units;
    return 0;
}

static int terms_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    terms_state* state = (terms_state*)user;
    pf_native_request_v1 request = blank_request();
    uint64_t* slot = NULL;
    (void)bar;
    (void)at;
    ++state->calculations;
    request.trigger = PF_NATIVE_TRIGGER_MARKET;
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    if (state->calculations == 1) {
        request.intent_value = 1.0;
        slot = &state->buy;
    } else if (state->calculations == 3) {
        request.intent_value = -1.0;
        slot = &state->sell;
    } else if (state->calculations == 4) {
        request.intent_value = 1.0;
        slot = &state->bad;
    } else if (state->calculations == 5) {
        request.intent_value = -1.0;   /* short one, so the SIZED long reverses */
    } else if (state->calculations == 6) {
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_SIZED;
        request.side = PF_NATIVE_SIDE_LONG;
        request.size_basis = PF_NATIVE_SIZE_BASIS_CASH;
        request.grid_policy = PF_NATIVE_GRID_EXPLICIT_UNITS;
        request.intent_value = 530.0;  /* 5 units at bar 6's open, 106 */
        request.trigger = PF_NATIVE_TRIGGER_MARKET;
        slot = &state->reversal;
    } else {
        return 0;
    }
    LCHECK(state, strategy_native_submit_v1(state->host, &request, slot, NULL) == PF_NATIVE_OK,
           "a terms-hook request was refused");
    return 0;
}

static void check_execution_terms_hook(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    terms_state state;
    const pf_bar_t* bars;
    static pf_native_event_v1 events[PF_TWIN_MAX_EVENTS];
    double units = 0.0;
    int invalid_terms = 0;
    int n = 0;
    int written, i;

    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = terms_on_bar;
    table.on_applied = terms_on_applied;
    table.on_execution_terms = terms_on_execution_terms;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "terms host create failed");
    if (!state.host) return;
    spec.session_key = "native-c-api-terms-hook";
    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0, "terms configure");
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, 10, NULL), PF_NATIVE_OK,
                 "the terms run did not complete");
    CHECK_EQ_INT(state.failures, 0, "in-callback terms rows failed");

    /* The facts of the buy's candidate: bar 1's open, 101, no slippage. */
    CHECK(state.buy_views > 0, "the terms hook was never consulted");
    CHECK_EQ_INT(state.buy_view.struct_size, (int)sizeof(pf_native_terms_view_v1),
                 "the terms view is another struct");
    CHECK(state.buy_view.raw_price == 101.0 && state.buy_view.default_resolved_price == 101.0,
          "the buy's candidate facts are not bar 1's open");
    CHECK(state.buy_view.is_buy == 1u && state.buy_view.intent == PF_NATIVE_INTENT_TRANSACT
              && state.buy_view.trigger == PF_NATIVE_TRIGGER_MARKET,
          "the buy's candidate is not a market buy");
    CHECK(state.buy_view.price_kind == PF_NATIVE_CANDIDATE_PRICE_POINT_PRICE
              && state.buy_view.quote_kind == PF_NATIVE_QUOTE_MARKET_DECISION
              && state.buy_view.cursor_path_phase == PF_NATIVE_PATH_PHASE_OPEN,
          "the buy's candidate is not the open point's price");
    CHECK(state.buy_view.position_units == 0.0, "the buy's candidate saw a position");
    CHECK(state.sell_views > 0 && state.sell_view.is_buy == 0u
              && state.sell_view.position_units == 1.0,
          "the sell's candidate facts are not the long 1");
    /* PROVIDED re-prices, DEFAULT keeps the kernel's. */
    CHECK(state.buy_price == 101.25, "the answered price was not booked");
    CHECK(state.sell_price == 103.0, "a DEFAULT answer did not keep the kernel's price");
    /* An answer word outside its enumeration is the kernel's InvalidTerms. */
    memset(events, 0, sizeof(events));
    written = strategy_native_events_v1(state.host, 0, events, PF_TWIN_MAX_EVENTS);
    for (i = 0; i < written; ++i) {
        if (events[i].kind == PF_NATIVE_EVENT_MATCH_REJECTED && events[i].incarnation == state.bad
            && events[i].reason == PF_NATIVE_MATCH_REJECT_INVALID_TERMS) {
            ++invalid_terms;
        }
    }
    CHECK(invalid_terms > 0, "an unknown shape word was not refused as INVALID_TERMS");
    /* REVERSE_TO: the SIZED long closes the short 1 and opens its 5 units. */
    CHECK(fabs(state.reversal_units - 5.0) < 1e-9, "the reversal opened another size");
    strategy_native_position_v1(state.host, &units, NULL, NULL);
    CHECK(fabs(units - 5.0) < 1e-9, "a REVERSE_TO opening did not reverse the short");
    strategy_native_host_free(state.host);
}

typedef struct margin_entry_state {
    pf_strategy_t host;
    uint64_t entry;
    int failures;
} margin_entry_state;

static int submit_margin_entry(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    margin_entry_state* state = (margin_entry_state*)user;
    pf_native_request_v1 request = blank_request();
    uint32_t reason = 0;
    (void)bar;
    if (at->interval_index != 0) return 0;
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = 2.0;
    /* expectation corrected: refused at the call -> accepted, and refused at
     * its fill, because a stated size is asked for its money there
     * (docs/pages/native-engine.md, "Opening admission", and 1.16.0). */
    LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->entry, &reason)
                    == PF_NATIVE_OK, "the entry was refused at the call");
    return 0;
}

static void check_initial_margin(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    margin_entry_state state = {0};
    pf_native_callbacks_v1 table = blank_callbacks(&state);
    static pf_native_event_v1 events[PF_TWIN_MAX_EVENTS];
    int n = 0, i, written, refused = 0;
    double units = -1.0;
    const pf_bar_t* bars = pf_twin_bars(&n);
    table.on_bar = submit_margin_entry;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "margin host create failed");
    if (!state.host) return;
    spec.initial_capital = 100.0;
    spec.optional_mask = PF_NATIVE_SPEC_OPTIONAL_INITIAL_MARGIN_FRACTION;
    spec.initial_margin_fraction = 1.0;
    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0, "margin configure");
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, 6, NULL), PF_NATIVE_OK, "margin run");
    CHECK_EQ_INT(state.failures, 0, "margin entry failed in callback");
    CHECK(state.entry != 0, "the accepted entry received no handle");
    written = strategy_native_events_v1(state.host, 0, events, PF_TWIN_MAX_EVENTS);
    for (i = 0; i < written; ++i) {
        if (events[i].kind == PF_NATIVE_EVENT_MATCH_REJECTED
            && events[i].incarnation == state.entry
            && events[i].reason == PF_NATIVE_MATCH_REJECT_INITIAL_MARGIN) ++refused;
        CHECK(events[i].kind != PF_NATIVE_EVENT_APPLIED, "a refused entry filled");
        CHECK(events[i].kind != PF_NATIVE_EVENT_REJECTED, "the entry was refused at the call");
    }
    CHECK_EQ_INT(strategy_native_position_v1(state.host, &units, NULL, NULL), PF_NATIVE_OK,
                 "margin position read");
    CHECK(refused == 1 && fabs(units) < 1e-9,
          "the kernel's own margin gate did not refuse the unaffordable entry");
    strategy_native_host_free(state.host);
}

/* Interface 8 reserves the settlement-admission slot: a table that still
 * fills it loads, the callback is never called, and the order it would have
 * refused fills. 1 was the refusing verdict of interface 7. */
typedef struct reserved_slot_state {
    pf_strategy_t host;
    uint64_t entry;
    int calls;
    int failures;
} reserved_slot_state;

static int reserved_slot_on_precommit(void* user, const pf_native_precommit_view_v1* view,
                                      uint32_t* verdict) {
    (void)view;
    ++((reserved_slot_state*)user)->calls;
    *verdict = 1u;
    return PF_NATIVE_ANSWER_PROVIDED;
}

static int reserved_slot_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    reserved_slot_state* state = (reserved_slot_state*)user;
    pf_native_request_v1 request = blank_request();
    (void)bar;
    (void)at;
    if (state->entry) return 0;
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = 2.0;
    LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->entry, NULL)
                    == PF_NATIVE_OK, "the reserved-slot entry was not submitted");
    return 0;
}

static void check_precommit_slot(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    reserved_slot_state state = {0};
    pf_native_callbacks_v1 table = blank_callbacks(&state);
    int n = 0;
    double units = 0.0;
    const pf_bar_t* bars = pf_twin_bars(&n);
    table.on_bar = reserved_slot_on_bar;
    table.on_precommit = reserved_slot_on_precommit;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "the full table with on_precommit was not accepted");
    if (!state.host) return;
    spec.session_key = "native-c-api-reserved-slot";
    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0, "precommit configure");
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, 6, NULL), PF_NATIVE_OK,
                 "precommit run");
    CHECK_EQ_INT(state.failures, 0, "precommit entry failed in callback");
    CHECK(state.entry != 0, "the precommit entry was never sent");
    /* Host contract (native_c_api.h on_precommit): one call per execution ready to settle. */
    CHECK_EQ_INT(state.calls, 1, "expected one on_precommit call before settlement");
    CHECK_EQ_INT(strategy_native_position_v1(state.host, &units, NULL, NULL), PF_NATIVE_OK,
                 "precommit position read");
    /* Host contract (native_c_api.h on_precommit): a veto rejects the entry without a fill. */
    CHECK(units == 0.0, "the vetoed entry changed the position");
    strategy_native_host_free(state.host);
}

typedef struct anchored_state {
    pf_strategy_t host;
    int           failures;
    int           calculations;
    int           provide;
    uint64_t      parent;
    uint64_t      leg;
    int           views;
    pf_native_anchored_level_view_v1 view;
    double        armed_level;
    double        leg_fill;
} anchored_state;

static int anchored_on_level(void* user, const pf_native_anchored_level_view_v1* view,
                             double* level) {
    anchored_state* state = (anchored_state*)user;
    if (state->views++ == 0) state->view = *view;
    if (!state->provide) return PF_NATIVE_ANSWER_DEFAULT;
    *level = 104.5;
    return PF_NATIVE_ANSWER_PROVIDED;
}

static int anchored_on_applied(void* user, const pf_native_applied_v1* applied,
                               const pf_native_decision_v1* at) {
    anchored_state* state = (anchored_state*)user;
    if (applied->incarnation == state->parent) {
        const int rows = strategy_native_working_len_v1(state->host);
        int i;
        for (i = 0; i < rows; ++i) {
            pf_native_working_v1 row;
            memset(&row, 0, sizeof(row));
            row.struct_size = (uint32_t)sizeof(row);
            if (strategy_native_working_get_v1(state->host, i, &row) == PF_NATIVE_OK
                && row.incarnation == state->leg) {
                state->armed_level = row.p1;
            }
        }
    }
    if (applied->incarnation == state->leg) {
        state->leg_fill = applied->resolved_price;
        /* The parent opened 2. High = 100 + bar + 2: 103 on bar 1,
         * 104 on bar 2, then 105 on bar 3 first reaches the supplied 104.5. */
        LCHECK(state, applied->closed_units == 2.0, "the leg did not sell the parent's two units");
        LCHECK(state, at->interval_index == (state->provide ? 3 : 1), "the leg traded on the wrong bar");
    }
    return 0;
}

static int anchored_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    anchored_state* state = (anchored_state*)user;
    pf_native_request_v1 request;
    (void)bar;
    (void)at;
    if (state->calculations++ != 0) return 0;
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = 2.0;
    request.trigger = PF_NATIVE_TRIGGER_MARKET;
    LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->parent, NULL)
                      == PF_NATIVE_OK,
           "the anchored parent was refused");
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_REDUCE;
    request.reduce_size = PF_NATIVE_REDUCE_OWNER_OPENED;
    request.trigger = PF_NATIVE_TRIGGER_LIMIT;
    request.anchor = PF_NATIVE_ANCHOR_FROM_OWNER_FILL;
    request.anchor_offset = 2.0;
    request.owner = PF_NATIVE_OWNER_WAIT_FOR_APPLIED;
    request.owner_n = 1u;
    request.owner_incarnations = &state->parent;
    LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->leg, NULL)
                      == PF_NATIVE_OK,
           "the anchored leg was refused");
    return 0;
}

static void anchored_run(int provide, anchored_state* state) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    const pf_bar_t* bars;
    int n = 0;

    memset(state, 0, sizeof(*state));
    state->provide = provide;
    table = blank_callbacks(state);
    table.on_bar = anchored_on_bar;
    table.on_applied = anchored_on_applied;
    table.on_anchored_level = anchored_on_level;
    state->host = strategy_native_host_create_v1(&table);
    CHECK(state->host != NULL, "anchored host create failed");
    if (!state->host) return;
    spec.session_key = "native-c-api-anchored-level";
    CHECK_EQ_INT(strategy_configure_native_v1(state->host, &spec), 0, "anchored configure");
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state->host, bars, 6, NULL), PF_NATIVE_OK,
                 "the anchored run did not complete");
    CHECK_EQ_INT(state->failures, 0, "in-callback anchored rows failed");
    strategy_native_host_free(state->host);
}

static void check_anchored_level_hook(void) {
    anchored_state state;

    /* DEFAULT: the kernel's level, fill + offset = 101 + 2 = 103. */
    anchored_run(0, &state);
    CHECK_EQ_INT(state.views, 1, "the level hook was not offered exactly once");
    CHECK_EQ_INT(state.view.struct_size, (int)sizeof(pf_native_anchored_level_view_v1),
                 "the level view is another struct");
    CHECK(state.view.owner == state.parent && state.view.leg == state.leg
              && state.view.owner_lot_incarnation != 0u && state.view.owner_applied_ordinal != 0u,
          "the level view names another owner or leg");
    CHECK(state.view.owner_fill_price == 101.0 && state.view.offset == 2.0
              && state.view.kernel_level == 103.0 && state.view.price_tick == 0.01,
          "the level view's numbers are not the hand-derived ones");
    CHECK(state.view.trigger == PF_NATIVE_ANCHORED_TRIGGER_LIMIT
              && state.view.leg_side == PF_NATIVE_SIDE_SHORT
              && state.view.owner_cursor_path_phase == PF_NATIVE_PATH_PHASE_OPEN,
          "the level view's words are not a selling limit armed at the open");
    CHECK(state.armed_level == 103.0, "a DEFAULT answer did not install the kernel's level");
    CHECK(state.leg_fill == 103.0, "the kernel-level leg filled elsewhere");
    /* PROVIDED: the host's level is the one installed and traded. */
    anchored_run(1, &state);
    CHECK(state.armed_level == 104.5, "the answered level was not installed");
    CHECK(state.leg_fill == 104.5, "the answered level did not trade");
}

typedef struct hash_run_state {
    pf_strategy_t host;
    int           calculations;
    int           provide;
    uint64_t      digest;
    int           calls;
} hash_run_state;

/* A long 1 opened at the fourth calculation and flattened at the twentieth,
 * so the hash folds real book state. It reads nothing past the base layout
 * of the decision, as a caller of any table layout may. */
static int hash_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    hash_run_state* state = (hash_run_state*)user;
    pf_native_request_v1 request = blank_request();
    (void)bar;
    if (at->struct_size < PF_NATIVE_DECISION_V1_BASE_SIZE) return 1;
    ++state->calculations;
    if (state->calculations == 4) {
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = 1.0;
    } else if (state->calculations == 20) {
        request.intent = PF_NATIVE_INTENT_FLATTEN;
    } else {
        return 0;
    }
    return strategy_native_submit_v1(state->host, &request, NULL, NULL) == PF_NATIVE_OK ? 0 : 1;
}

static int hash_on_extension(void* user, uint64_t* digest) {
    hash_run_state* state = (hash_run_state*)user;
    ++state->calls;
    if (!state->provide) return PF_NATIVE_ANSWER_DEFAULT;
    *digest = state->digest;
    return PF_NATIVE_ANSWER_PROVIDED;
}

typedef struct hash_outcome {
    uint64_t final_hash;
    uint64_t rows_digest;
    uint64_t row[TWIN_BARS];
    uint64_t continuation;
    int64_t  rows;
    int      calls;
} hash_outcome;

/* One recorded twin-market run: the final broker hash, a digest of its
 * per-bar rows, and the continuation hash. `table_size` 0 sends the current
 * table; anything else is a caller of that published layout. */
static hash_outcome hash_run(int install, int provide, uint64_t digest, uint32_t table_size) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext;
    pf_native_callbacks_v1 table;
    hash_run_state state;
    hash_outcome out;
    pf_report_t report;
    const pf_bar_t* bars;
    int n = 0;
    int64_t i;

    memset(&state, 0, sizeof(state));
    memset(&out, 0, sizeof(out));
    memset(&report, 0, sizeof(report));
    state.provide = provide;
    state.digest = digest;
    table = blank_callbacks(&state);
    if (table_size) table.struct_size = table_size;
    table.on_bar = hash_on_bar;
    if (install) table.on_hash_extension = hash_on_extension;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "hash host create failed");
    if (!state.host) return out;
    spec.session_key = "native-c-api-hash-extension";
    /* The kernel records the report, so every script bar has a hash row. */
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_REPORT;
    ext.report_policy = PF_NATIVE_REPORT_KERNEL_RECORDED;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(state.host, &spec, &ext), PF_NATIVE_OK,
                 "hash configure");
    strategy_set_broker_state_hash_recording(state.host, 1);
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, &report), PF_NATIVE_OK,
                 "the hash run did not complete");
    out.rows_digest = 1469598103934665603ULL;
    for (i = 0; i < report.broker_state_hash_len; ++i) {
        const uint64_t row = report.broker_state_hash[i];
        int b;
        for (b = 0; b < 8; ++b) {
            out.rows_digest ^= (row >> (8 * b)) & 0xffu;
            out.rows_digest *= 1099511628211ULL;
        }
        if (i < TWIN_BARS) out.row[i] = row;
    }
    out.rows = report.broker_state_hash_len;
    out.final_hash = strategy_broker_state_hash(state.host);
    CHECK_EQ_INT(strategy_native_continuation_hash_v1(state.host, &out.continuation),
                 PF_NATIVE_OK, "the continuation hash was refused");
    out.calls = state.calls;
    strategy_native_report_free_v1(&report);
    strategy_native_host_free(state.host);
    return out;
}

static void check_hash_extension_hook(void) {
    static hash_outcome none, declined, one, again, two, older;
    int64_t i;
    int moved = 0;

    none = hash_run(0, 0, 0u, 0u);
    declined = hash_run(1, 0, 0u, 0u);
    one = hash_run(1, 1, 0x1234u, 0u);
    again = hash_run(1, 1, 0x1234u, 0u);
    two = hash_run(1, 1, 0x5678u, 0u);
    /* A caller of the hooks layout sends a table that ends before the hook:
     * whatever sits past its struct_size is never read. */
    older = hash_run(1, 1, 0x1234u, PF_NATIVE_CALLBACKS_V1_HOOKS_SIZE);

    CHECK(none.rows == TWIN_BARS && one.rows == TWIN_BARS,
          "a hash run did not record one row per twin bar");
    CHECK(declined.calls > 0, "the extension hook was never consulted");
    CHECK(declined.final_hash == none.final_hash && declined.rows_digest == none.rows_digest,
          "a DEFAULT extension moved the broker hash");
    for (i = 0; i < one.rows && i < TWIN_BARS; ++i) moved += one.row[i] != none.row[i];
    CHECK(one.final_hash != none.final_hash && moved == TWIN_BARS,
          "a provided extension did not move every broker hash");
    CHECK(two.final_hash != one.final_hash, "two different extensions folded the same");
    CHECK(again.final_hash == one.final_hash && again.rows_digest == one.rows_digest,
          "the same extension folded differently");
    CHECK(one.continuation == none.continuation,
          "the extension moved the continuation, which is the kernel's alone");
    /* ... and the layout a table was sent at changes nothing of the run. */
    CHECK(older.calls == 0 && older.final_hash == none.final_hash
              && older.continuation == none.continuation,
          "a hook past a hooks-layout table was read");
    CHECK(PF_NATIVE_CALLBACKS_V1_BASE_SIZE < PF_NATIVE_CALLBACKS_V1_HOOKS_SIZE
              && PF_NATIVE_CALLBACKS_V1_HOOKS_SIZE < (uint32_t)sizeof(pf_native_callbacks_v1),
          "the callback table's three layouts are out of order");
}

static void check_policy_hooks(void) {
    check_execution_terms_hook();
    check_initial_margin();
    check_precommit_slot();
    check_anchored_level_hook();
    check_hash_extension_hook();
}

/* ── A decision point's session facts (lane F4, item 5) ────────────
 *
 * A C++ host derives session-day first/last flags from
 * NativeDecisionContext::script_interval and the run's calendar
 * (native_calendar::session_day_ordinal); a C host had neither, and the
 * acid C port hand-coded a fixed UTC offset. pf_native_decision_v1's session
 * tail carries the script interval and the session day of its open and of
 * the next input's open, so the flags are a comparison: a bar is the last of
 * its session day when the next input opens on another day, and the first
 * when the bar before it was the last. The tail is presented only to a host
 * whose callback table is the current layout -- an older table is handed the
 * base layout its own header compiled, so its exact-size check still holds.
 *
 * The tape: a one-hour session, 0900-1000 UTC, on two days, 15-minute bars
 * -- four a day. */

#define SESSION_DAY0_ORDINAL 20458          /* 2026-01-05 */
#define SESSION_DAY_MS       86400000LL
#define SESSION_OPEN_MS      ((int64_t)SESSION_DAY0_ORDINAL * SESSION_DAY_MS + 9LL * 3600000LL)
#define SESSION_BAR_MS       900000LL
#define SESSION_BARS         8

static pf_bar_t session_bars[SESSION_BARS];

static void session_fill(void) {
    int i;
    for (i = 0; i < SESSION_BARS; ++i) {
        const double open = 100.0 + (double)i;
        session_bars[i].open = open;
        session_bars[i].high = open + 1.0;
        session_bars[i].low = open - 1.0;
        session_bars[i].close = open + 0.5;
        session_bars[i].volume = 1.0;
        session_bars[i].timestamp = SESSION_OPEN_MS + (int64_t)(i / 4) * SESSION_DAY_MS
                                    + (int64_t)(i % 4) * SESSION_BAR_MS;
    }
}

typedef struct session_state {
    int      failures;
    int      calculations;
    int      prev_last;
    uint32_t sizes_seen;      /* 1: base length, 2: current length, 4: another */
    int      first[SESSION_BARS];
    int      last[SESSION_BARS];
    int64_t  day[SESSION_BARS];
    int64_t  next_open[SESSION_BARS];
    int      interval_ok;
} session_state;

static int session_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    session_state* state = (session_state*)user;
    const int i = state->calculations++;
    if (at->struct_size == PF_NATIVE_DECISION_V1_BASE_SIZE) {
        state->sizes_seen |= 1u;
        return 0;   /* an older caller's view ends here: nothing past it is read */
    }
    state->sizes_seen |= at->struct_size == (uint32_t)sizeof(*at) ? 2u : 4u;
    if (i >= SESSION_BARS) return 0;
    LCHECK(state, at->has_script_interval == 1u && at->has_session_day == 1u
                      && at->has_next_input_session_day == 1u,
           "a calculation carried no session facts");
    if (at->script_interval_open_ms == bar->timestamp
        && at->script_interval_eligible_open_ms == bar->timestamp
        && at->script_interval_last_traded_close_ms == bar->timestamp + SESSION_BAR_MS
        && at->script_interval_next_period_open_ms == bar->timestamp + SESSION_BAR_MS) {
        ++state->interval_ok;
    }
    state->day[i] = at->session_day_ordinal;
    state->next_open[i] = at->script_interval_next_input_open_ms;
    /* The flags, from the facts alone. */
    state->last[i] = at->next_input_session_day_ordinal != at->session_day_ordinal;
    state->first[i] = i == 0 || state->prev_last;
    state->prev_last = state->last[i];
    return 0;
}

static void session_run(uint32_t table_size, session_state* state) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    pf_strategy_t host;

    memset(state, 0, sizeof(*state));
    table = blank_callbacks(state);
    table.struct_size = table_size;
    table.on_bar = session_on_bar;
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "session host create failed");
    if (!host) return;
    spec.session_key = "native-c-api-session-facts";
    spec.input_tf = "15";
    spec.script_tf = "15";
    spec.session = "0900-1000";
    CHECK_EQ_INT(strategy_configure_native_v1(host, &spec), 0, "the session spec was refused");
    CHECK_EQ_INT(strategy_native_run_v1(host, session_bars, SESSION_BARS, NULL), PF_NATIVE_OK,
                 "the session run did not complete");
    CHECK_EQ_INT(state->failures, 0, "in-callback session rows failed");
    strategy_native_host_free(host);
}

static void check_decision_session_facts(void) {
    session_state state;
    int i;

    session_fill();
    session_run((uint32_t)sizeof(pf_native_callbacks_v1), &state);
    CHECK_EQ_INT(state.calculations, SESSION_BARS, "the session run calculated another count");
    CHECK_EQ_INT(state.sizes_seen, 2, "a current-layout host was not handed the session tail");
    CHECK_EQ_INT(state.interval_ok, SESSION_BARS, "a script interval is not its bar's own");
    for (i = 0; i < SESSION_BARS; ++i) {
        CHECK_EQ_INT(state.day[i], SESSION_DAY0_ORDINAL + i / 4, "a bar sits on another session day");
        CHECK_EQ_INT(state.first[i], i % 4 == 0, "a session-day first flag is wrong");
        CHECK_EQ_INT(state.last[i], i % 4 == 3, "a session-day last flag is wrong");
    }
    /* The next input after a day's last bar is the next day's open, closed
     * time skipped; the tape's final bar still reads the calendar's. */
    CHECK(state.next_open[0] == session_bars[1].timestamp, "the next input is not the next bar");
    CHECK(state.next_open[3] == session_bars[4].timestamp,
          "the next input after a session's end is not the next session's open");
    CHECK(state.next_open[7] == session_bars[7].timestamp + SESSION_DAY_MS - 3 * SESSION_BAR_MS,
          "the last bar's next input is not the calendar's next open");

    /* An older table is handed the base layout its header compiled. */
    session_run(PF_NATIVE_CALLBACKS_V1_HOOKS_SIZE, &state);
    CHECK_EQ_INT(state.sizes_seen, 1, "a hooks-layout host was handed the session tail");
    session_run(PF_NATIVE_CALLBACKS_V1_BASE_SIZE, &state);
    CHECK_EQ_INT(state.sizes_seen, 1, "a base-layout host was handed the session tail");
    CHECK(PF_NATIVE_DECISION_V1_BASE_SIZE < (uint32_t)sizeof(pf_native_decision_v1)
              && PF_NATIVE_DECISION_V1_BASE_SIZE % 8u == 0u,
          "the decision's base length is not an aligned prefix of the current one");
}

/* ── The session day of a dated daily bar (lane XAU-CAL) ────────────
 *
 * A daily feed dates the D bars an intraday input aggregates into
 * (NativeExecutionConsumer::prepare_day_labels): OANDA stamps its XAUUSD days
 * at 17:00 New York, in the break of the 1800-1700 session, and the bar the
 * 18:00 session opens is labelled by that stamp. Only the label moves: the
 * script interval opens at the stamp, its first eligible instant is still the
 * session's open, and the session day is that session's -- the trading date
 * of the bar's first in-session instant, not of the stamp before it.
 *
 * The tape: two sessions, Mon 2026-03-02 18:00 EST to Tue 17:00 (trading
 * date 03-03) and Tue 18:00 to Wed 17:00 (03-04), hourly, with their daily
 * bars stamped 17:00 EST as a declared series' authoritative bars. */

#define DATED_HOUR_MS   3600000LL
#define DATED_STAMP0_MS 1772488800000LL                         /* Mon 03-02 22:00Z = 17:00 EST */
#define DATED_OPEN0_MS  (DATED_STAMP0_MS + DATED_HOUR_MS)        /* 18:00 EST */
#define DATED_DAY_MS    86400000LL
#define DATED_HOURS     23
#define DATED_DAYS      2

typedef struct dated_state {
    int     calculations;
    int64_t label[DATED_DAYS];
    int64_t open[DATED_DAYS];
    int64_t eligible[DATED_DAYS];
    int64_t day[DATED_DAYS];
    int     has_day[DATED_DAYS];
} dated_state;

static int dated_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    dated_state* state = (dated_state*)user;
    const int i = state->calculations++;
    (void)bar;
    if (i >= DATED_DAYS || at->struct_size == PF_NATIVE_DECISION_V1_BASE_SIZE) return 0;
    state->label[i] = at->script_bar_open_ms;
    state->open[i] = at->script_interval_open_ms;
    state->eligible[i] = at->script_interval_eligible_open_ms;
    state->day[i] = at->session_day_ordinal;
    state->has_day[i] = at->has_session_day;
    return 0;
}

static void check_decision_session_day_of_a_dated_bar(void) {
    pf_bar_t hours[DATED_DAYS * DATED_HOURS];
    pf_bar_t days[DATED_DAYS];
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_run_spec_ext_v1 ext;
    pf_native_subscription_v1 series;
    pf_native_callbacks_v1 table;
    dated_state state;
    pf_strategy_t host;
    int d, h;

    for (d = 0; d < DATED_DAYS; ++d) {
        const double base = 5000.0 + 10.0 * (double)d;
        days[d].timestamp = DATED_STAMP0_MS + (int64_t)d * DATED_DAY_MS;
        days[d].open = base;
        days[d].high = base + 3.0;
        days[d].low = base - 2.0;
        days[d].close = base + 1.0;
        days[d].volume = 10.0;
        for (h = 0; h < DATED_HOURS; ++h) {
            pf_bar_t* bar = &hours[d * DATED_HOURS + h];
            bar->timestamp = DATED_OPEN0_MS + (int64_t)d * DATED_DAY_MS + (int64_t)h * DATED_HOUR_MS;
            bar->open = base;
            bar->high = base + 1.0;
            bar->low = base - 1.0;
            bar->close = base + 0.5;
            bar->volume = 1.0;
        }
    }
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = dated_on_bar;
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "dated-day host create failed");
    if (!host) return;
    spec.session_key = "native-c-api-dated-day";
    spec.input_tf = "60";
    spec.script_tf = "1D";
    spec.session = "1800-1700";
    spec.timezone = "America/New_York";
    memset(&series, 0, sizeof(series));
    series.struct_size = (uint32_t)sizeof(series);
    series.tf = "D";
    series.authoritative_bars = days;
    series.authoritative_n = DATED_DAYS;
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_SUBSCRIPTIONS;
    ext.subscriptions = &series;
    ext.subscriptions_n = 1u;
    CHECK_EQ_INT(strategy_configure_native_ext_v1(host, &spec, &ext), PF_NATIVE_OK,
                 "the dated-day spec was refused");
    CHECK_EQ_INT(strategy_native_run_v1(host, hours, DATED_DAYS * DATED_HOURS, NULL),
                 PF_NATIVE_OK, "the dated-day run did not complete");
    CHECK_EQ_INT(state.calculations, DATED_DAYS, "the dated-day run calculated another count");
    for (d = 0; d < DATED_DAYS && d < state.calculations; ++d) {
        const int64_t stamp = DATED_STAMP0_MS + (int64_t)d * DATED_DAY_MS;
        CHECK(state.label[d] == stamp, "a dated day's bar is not labelled by its stamp");
        CHECK(state.open[d] == stamp, "a dated day's interval does not open at its stamp");
        CHECK(state.eligible[d] == stamp + DATED_HOUR_MS,
              "a dated day's first eligible instant is not its session's open");
        CHECK(state.has_day[d] == 1, "a dated day carried no session day");
        CHECK_EQ_INT((int)state.day[d], 20515 + d,
                     "a dated day's session day is the stamp's, not its session's");
    }
    strategy_native_host_free(host);
}

/* A month that begins on a Saturday (February 2025, 0930-1600:23456) opens
 * with its first day that trades, Monday 3 February, and that is the session
 * day of its bar.
 * expectation corrected: the Saturday -> that Monday, because "a bucket of
 * several days, weeks or months shows the opening of its first day that
 * trades" (docs/pages/native-engine.md). */
#define MASKED_HOUR_MS 3600000LL
#define MASKED_DAYS    40

typedef struct masked_state {
    int     calculations;
    int64_t open[4];
    int64_t eligible[4];
    int64_t day[4];
} masked_state;

static int masked_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    masked_state* state = (masked_state*)user;
    const int i = state->calculations++;
    (void)bar;
    if (i >= 4 || at->struct_size == PF_NATIVE_DECISION_V1_BASE_SIZE) return 0;
    state->open[i] = at->script_interval_open_ms;
    state->eligible[i] = at->script_interval_eligible_open_ms;
    state->day[i] = at->has_session_day ? at->session_day_ordinal : -1;
    return 0;
}

static void check_decision_session_day_of_a_masked_month(void) {
    /* Weekdays from Mon 2025-01-27 (ordinal 20115), 09:30 EST = 14:30Z,
     * seven hourly bars a day. */
    pf_bar_t hours[MASKED_DAYS * 7];
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    masked_state state;
    pf_strategy_t host;
    int n = 0, d, h, i;

    for (d = 0; d < MASKED_DAYS; ++d) {
        const int64_t ordinal = 20115 + d;
        const int weekday = (int)((ordinal + 4) % 7);   /* 0 = Sunday */
        if (weekday == 0 || weekday == 6) continue;
        for (h = 0; h < 7; ++h) {
            pf_bar_t* bar = &hours[n++];
            bar->timestamp = ordinal * 86400000LL + 14LL * MASKED_HOUR_MS + 1800000LL
                           + (int64_t)h * MASKED_HOUR_MS;
            bar->open = 100.0 + (double)n;
            bar->high = bar->open + 1.0;
            bar->low = bar->open - 1.0;
            bar->close = bar->open + 0.5;
            bar->volume = 1.0;
        }
    }
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = masked_on_bar;
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "masked-month host create failed");
    if (!host) return;
    spec.session_key = "native-c-api-masked-month";
    spec.input_tf = "60";
    spec.script_tf = "M";
    spec.session = "0930-1600:23456";
    spec.timezone = "America/New_York";
    CHECK_EQ_INT(strategy_configure_native_v1(host, &spec), 0, "the masked-month spec was refused");
    CHECK_EQ_INT(strategy_native_run_v1(host, hours, n, NULL), PF_NATIVE_OK,
                 "the masked-month run did not complete");
    /* January and February; March is still forming when the batch ends. */
    CHECK_EQ_INT(state.calculations, 2, "the masked-month run calculated another count");
    for (i = 0; i < 2 && i < state.calculations; ++i)
        CHECK(state.day[i] >= 0, "a masked month carried no session day");
    CHECK(state.open[1] == 20122LL * 86400000LL + 14LL * MASKED_HOUR_MS + 1800000LL,
          "February does not open with its first day that trades");
    CHECK(state.eligible[1] == state.open[1],
          "February's first session does not begin at its opening");
    CHECK_EQ_INT((int)state.day[1], 20122,
                 "a masked month's session day is not that of its opening");
    strategy_native_host_free(host);
}

/* ── A working row's anchor and owner relation (lane F4, E13 f4) ───
 *
 * pf_native_working_v1 read back a leg's trigger numbers but not how the
 * leg is anchored or whom it waits on: before its owner filled, an anchored
 * limit read p1 = 0 with nothing saying why, and a C host could not rebuild
 * a pending bracket from the book. The readout's second additive tail
 * carries the request's anchor (kind, rounding, offset -- a tick-spelled
 * offset already resolved to price units at acceptance) and its owner
 * relation (the owner handle, how many, the bound cycle, and a
 * WAIT_FOR_APPLIED child's visibility, first-match rule and scope), exactly
 * as NativeWorkingRequest::definition holds them. A caller of either earlier
 * layout is written only as far as the length it sent. */

#define RELATION_SENTINEL 0x5A

typedef struct relation_state {
    pf_strategy_t host;
    int           failures;
    int           calculations;
    uint64_t      parent;
    uint64_t      leg;
    uint64_t      bound;
    int           waiting_read;
    int           armed_read;
    int           bound_read;
    int           older_read;
    double        parent_fill;
} relation_state;

static int relation_row(pf_strategy_t host, uint64_t incarnation, pf_native_working_v1* row) {
    const int rows = strategy_native_working_len_v1(host);
    int i;
    for (i = 0; i < rows; ++i) {
        memset(row, 0, sizeof(*row));
        row->struct_size = (uint32_t)sizeof(*row);
        if (strategy_native_working_get_v1(host, i, row) == PF_NATIVE_OK
            && row->incarnation == incarnation) {
            return i;
        }
    }
    return -1;
}

static int relation_on_applied(void* user, const pf_native_applied_v1* applied,
                               const pf_native_decision_v1* at) {
    relation_state* state = (relation_state*)user;
    pf_native_working_v1 row;
    (void)at;
    if (applied->incarnation != state->parent) return 0;
    state->parent_fill = applied->resolved_price;
    /* Armed by that fill: the level is installed and the anchor is spent. */
    if (relation_row(state->host, state->leg, &row) >= 0) {
        LCHECK(state, row.anchor == PF_NATIVE_ANCHOR_ABSOLUTE && row.anchor_offset == 0.0,
               "an armed leg still reads its anchor");
        LCHECK(state, fabs(row.p1 - (applied->resolved_price + 1.5)) < 1e-9,
               "the armed leg's level is not fill + offset");
        LCHECK(state, row.owner == PF_NATIVE_OWNER_WAIT_FOR_APPLIED
                          && row.owner_handle == state->parent && row.owner_n == 1u
                          && row.arm_first_match == PF_NATIVE_ARM_FIRST_MATCH_AFTER_ARM_PRINT
                          && row.arm_scope == PF_NATIVE_ARM_SCOPE_BOOK,
               "an armed leg lost its owner relation");
        ++state->armed_read;
    }
    return 0;
}

static int relation_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    relation_state* state = (relation_state*)user;
    pf_native_request_v1 request;
    pf_native_working_v1 row;
    (void)bar;
    (void)at;
    ++state->calculations;
    if (state->calculations == 1) {
        /* A parent bid at 102.5, which bar 1's open (101) already fills. */
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = 2.0;
        request.trigger = PF_NATIVE_TRIGGER_LIMIT;
        request.p1 = 102.5;
        LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->parent, NULL)
                          == PF_NATIVE_OK,
               "the relation parent was refused");
        /* Its take-profit: 150 ticks above the fill, rounded HALF_UP, armed
         * after the fill's own print, bound to the whole book. */
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_REDUCE;
        request.reduce_size = PF_NATIVE_REDUCE_OWNER_OPENED;
        request.trigger = PF_NATIVE_TRIGGER_LIMIT;
        request.anchor = PF_NATIVE_ANCHOR_FROM_OWNER_FILL;
        request.anchor_offset = 150.0;
        request.anchor_offset_in_ticks = 1;
        request.anchor_rounding = PF_NATIVE_ANCHOR_ROUNDING_HALF_UP;
        request.owner = PF_NATIVE_OWNER_WAIT_FOR_APPLIED;
        request.owner_n = 1u;
        request.owner_incarnations = &state->parent;
        request.arm_first_match = PF_NATIVE_ARM_FIRST_MATCH_AFTER_ARM_PRINT;
        request.arm_scope = PF_NATIVE_ARM_SCOPE_BOOK;
        LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->leg, NULL)
                          == PF_NATIVE_OK,
               "the relation leg was refused");
        if (relation_row(state->host, state->leg, &row) >= 0) {
            LCHECK(state, row.anchor == PF_NATIVE_ANCHOR_FROM_OWNER_FILL
                              && row.anchor_rounding == PF_NATIVE_ANCHOR_ROUNDING_HALF_UP
                              && row.anchor_offset == 1.5 && row.p1 == 0.0,
                   "a waiting leg does not read back its anchor");
            LCHECK(state, row.owner_handle == state->parent && row.owner_n == 1u
                              && row.owner_cycle == 0
                              && row.visibility == PF_NATIVE_ARM_VISIBILITY_WORKING
                              && row.arm_first_match
                                     == PF_NATIVE_ARM_FIRST_MATCH_AFTER_ARM_PRINT
                              && row.arm_scope == PF_NATIVE_ARM_SCOPE_BOOK,
                   "a waiting leg does not read back its owner relation");
            ++state->waiting_read;
        }
        /* Earlier layouts are served exactly as far as their own length. */
        {
            const uint32_t lengths[2] = {PF_NATIVE_WORKING_V1_BASE_SIZE,
                                         PF_NATIVE_WORKING_V1_ARM_SIZE};
            const int index = relation_row(state->host, state->leg, &row);
            int l;
            for (l = 0; l < 2 && index >= 0; ++l) {
                pf_native_working_v1 older;
                const unsigned char* bytes = (const unsigned char*)&older;
                size_t b;
                int untouched = 1;
                memset(&older, RELATION_SENTINEL, sizeof(older));
                older.struct_size = lengths[l];
                LCHECK(state, strategy_native_working_get_v1(state->host, index, &older)
                                  == PF_NATIVE_OK,
                       "an earlier working-row length was refused");
                for (b = lengths[l]; b < sizeof(older); ++b) {
                    if (bytes[b] != RELATION_SENTINEL) untouched = 0;
                }
                LCHECK(state, untouched && older.incarnation == state->leg,
                       "an earlier-length row was written past its own struct");
                if (untouched) ++state->older_read;
            }
        }
    } else if (state->calculations == 3) {
        /* The bracket closed the parent's book on bar 1; a fresh opening
         * for the bound reduce below, filled at bar 3's open. */
        request = blank_request();
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = 1.0;
        request.trigger = PF_NATIVE_TRIGGER_MARKET;
        LCHECK(state, strategy_native_submit_v1(state->host, &request, NULL, NULL) == PF_NATIVE_OK,
               "the fresh opening was refused");
    } else if (state->calculations == 5) {
        /* A reduce bound to the one live opening, in its cycle. */
        pf_native_open_lot_v1 lot;
        memset(&lot, 0, sizeof(lot));
        lot.struct_size = (uint32_t)sizeof(lot);
        if (strategy_native_open_lot_count_v1(state->host, 100.0) > 0
            && strategy_native_open_lot_get_v1(state->host, 0, &lot) == PF_NATIVE_OK) {
            request = blank_request();
            request.intent = PF_NATIVE_INTENT_REDUCE;
            request.reduce_size = PF_NATIVE_REDUCE_EXPLICIT_UNITS;
            request.intent_value = 1.0;
            request.trigger = PF_NATIVE_TRIGGER_LIMIT;
            request.p1 = 250.0;
            request.owner = PF_NATIVE_OWNER_BIND_OPENING;
            request.owner_n = 1u;
            request.owner_incarnations = &lot.entry_incarnation;
            request.owner_cycle = lot.cycle;
            LCHECK(state, strategy_native_submit_v1(state->host, &request, &state->bound, NULL)
                              == PF_NATIVE_OK,
                   "the bound reduce was refused");
            if (relation_row(state->host, state->bound, &row) >= 0) {
                LCHECK(state, row.owner == PF_NATIVE_OWNER_BIND_OPENING
                                  && row.owner_handle == lot.entry_incarnation
                                  && row.owner_n == 1u && row.owner_cycle == lot.cycle
                                  && row.anchor == PF_NATIVE_ANCHOR_ABSOLUTE
                                  && row.visibility == 0u && row.arm_first_match == 0u
                                  && row.arm_scope == 0u,
                       "a bound reduce does not read back its opening and cycle");
                ++state->bound_read;
            }
        }
    }
    return 0;
}

static void check_working_relation_tail(void) {
    relation_state state;
    pf_native_callbacks_v1 table;
    pf_native_run_spec_v1 spec = twin_spec();
    const pf_bar_t* bars;
    int n = 0;

    CHECK(PF_NATIVE_WORKING_V1_BASE_SIZE < PF_NATIVE_WORKING_V1_ARM_SIZE
              && PF_NATIVE_WORKING_V1_ARM_SIZE < (uint32_t)sizeof(pf_native_working_v1),
          "the working row's three layouts are out of order");
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = relation_on_bar;
    table.on_applied = relation_on_applied;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "relation host create failed");
    if (!state.host) return;
    spec.session_key = "native-c-api-working-relation";
    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0, "relation configure");
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, 8, NULL), PF_NATIVE_OK,
                 "the relation run did not complete");
    CHECK_EQ_INT(state.failures, 0, "in-callback relation rows failed");
    CHECK_EQ_INT(state.waiting_read, 1, "the waiting leg was not read back");
    CHECK_EQ_INT(state.older_read, 2, "the earlier working-row lengths were not served");
    CHECK_EQ_INT(state.armed_read, 1, "the armed leg was not read back");
    CHECK_EQ_INT(state.bound_read, 1, "the bound reduce was not read back");
    strategy_native_host_free(state.host);
}

/* ── Session-day facts (R5 lane F5) ─────────────────────────────── */

/* The audit's acid shape through the C API: a Tokyo session 22:30-05:00 that
 * crosses local midnight, three session days of 26 fifteen-minute bars. The
 * decision's session-day bytes carry the kernel's facts: every bar in session,
 * the days opening at bars 0, 26, 52 and closing at 25, 51, 77, in a batch and
 * in a stream that warms up on day one alike. The four bytes live in what was
 * the struct's tail padding, so its size and every earlier offset are those
 * the frozen v1 caller compiled against; `session_facts` says this runtime
 * wrote the three after it. */

#define DAYFACT_NIGHTS 3
#define DAYFACT_BARS_PER_NIGHT 26
#define DAYFACT_BARS (DAYFACT_NIGHTS * DAYFACT_BARS_PER_NIGHT)

typedef struct dayfact_state {
    int     calculations;
    int     struct_mismatch;
    uint8_t facts[DAYFACT_BARS];
    uint8_t in[DAYFACT_BARS];
    uint8_t opens[DAYFACT_BARS];
    uint8_t closes[DAYFACT_BARS];
} dayfact_state;

static pf_bar_t dayfact_bars[DAYFACT_BARS];

static void dayfact_fill(void) {
    /* 2026-07-06 22:30 JST == 13:30Z. */
    const int64_t first = 1783344600000LL;
    int night;
    int i;
    for (night = 0; night < DAYFACT_NIGHTS; ++night) {
        for (i = 0; i < DAYFACT_BARS_PER_NIGHT; ++i) {
            pf_bar_t* bar = &dayfact_bars[night * DAYFACT_BARS_PER_NIGHT + i];
            const double open = 200.0 + (double)i;
            bar->open = open;
            bar->high = open + 1.0;
            bar->low = open - 1.0;
            bar->close = open + 0.5;
            bar->volume = 10.0;
            bar->timestamp = first + (int64_t)night * 86400000LL + (int64_t)i * 900000LL;
        }
    }
}

static int dayfact_on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    dayfact_state* state = (dayfact_state*)user;
    (void)bar;
    if (at->struct_size != sizeof(pf_native_decision_v1)) state->struct_mismatch = 1;
    if (state->calculations < DAYFACT_BARS) {
        state->facts[state->calculations] = at->session_facts;
        state->in[state->calculations] = at->in_session;
        state->opens[state->calculations] = at->opens_session_day;
        state->closes[state->calculations] = at->closes_session_day;
    }
    ++state->calculations;
    return 0;
}

static pf_strategy_t dayfact_host(dayfact_state* state) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    pf_strategy_t host;
    spec.session_key = "native-c-api-session-day";
    spec.input_tf = "15";
    spec.script_tf = "15";
    spec.timezone = "Asia/Tokyo";
    spec.session = "2230-0500";
    memset(state, 0, sizeof(*state));
    table = blank_callbacks(state);
    table.on_bar = dayfact_on_bar;
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "session-day host create failed");
    if (!host) return NULL;
    CHECK_EQ_INT(strategy_configure_native_v1(host, &spec), 0,
                 "the Tokyo session spec was refused");
    return host;
}

static void check_session_day_marks(const dayfact_state* state, const char* driving) {
    int i;
    CHECK_EQ_INT(state->calculations, DAYFACT_BARS, driving);
    CHECK(!state->struct_mismatch, "a decision arrived at a size this caller did not compile");
    for (i = 0; i < DAYFACT_BARS && i < state->calculations; ++i) {
        const int position = i % DAYFACT_BARS_PER_NIGHT;
        CHECK_EQ_INT(state->facts[i], 1, "the runtime did not write the session-day bytes");
        CHECK_EQ_INT(state->in[i], 1, "a Tokyo session bar read out of session");
        CHECK_EQ_INT(state->opens[i], position == 0 ? 1 : 0,
                     "opens_session_day is not the night's first bar");
        CHECK_EQ_INT(state->closes[i], position == DAYFACT_BARS_PER_NIGHT - 1 ? 1 : 0,
                     "closes_session_day is not the night's last bar");
    }
}

static void check_session_day_tail(void) {
    dayfact_state state;
    pf_report_t report;
    pf_strategy_t host;
    int i;

    /* The bytes fill the former tail padding: nothing before them moved, and
     * they end where the first layout's 80 bytes end, so a later additive tail
     * starts after them at the next 8-byte boundary. */
    CHECK_EQ_INT(offsetof(pf_native_decision_v1, quote_kind) + 1,
                 offsetof(pf_native_decision_v1, session_facts),
                 "the session-day bytes do not follow quote_kind");
    if (sizeof(void*) == 8) {
        CHECK_EQ_INT(offsetof(pf_native_decision_v1, session_facts), 76,
                     "the session-day bytes left the former padding");
        CHECK_EQ_INT(offsetof(pf_native_decision_v1, closes_session_day), 79,
                     "the session-day bytes outgrew the first layout's 80 bytes");
    }

    dayfact_fill();
    host = dayfact_host(&state);
    if (host) {
        memset(&report, 0, sizeof(report));
        CHECK_EQ_INT(strategy_native_run_v1(host, dayfact_bars, DAYFACT_BARS, &report),
                     PF_NATIVE_OK, "the Tokyo session batch did not complete");
        strategy_native_report_free_v1(&report);
        check_session_day_marks(&state, "batch calculations");
        strategy_native_host_free(host);
    }

    host = dayfact_host(&state);
    if (host) {
        CHECK_EQ_INT(strategy_stream_begin(host, dayfact_bars, DAYFACT_BARS_PER_NIGHT, "15", "15"),
                     0, "the Tokyo session stream did not begin");
        for (i = DAYFACT_BARS_PER_NIGHT; i < DAYFACT_BARS; ++i) {
            CHECK_EQ_INT(strategy_stream_push_bar(host, &dayfact_bars[i]), 0,
                         "a Tokyo session realtime bar was refused");
        }
        CHECK_EQ_INT(strategy_stream_end(host, 0), 0, "the Tokyo session stream did not end");
        check_session_day_marks(&state, "stream calculations");
        strategy_native_host_free(host);
    }
}

typedef struct csurface_configure_state {
    pf_strategy_t host;
    pf_native_run_spec_v1 spec;
    int base_rc;
    int ext_rc;
    int fx_rc;
    int state_rc;
    int begin_command_rc;
    int input_command_rc;
    int input_checked;
    uint32_t ext_error;
    uint32_t ext_field;
    pf_native_fx_curve_error_t fx_error;
    uint32_t lifecycle_during_hook;
} csurface_configure_state;

typedef struct csurface_postrun_state {
    pf_strategy_t host;
    pf_native_run_spec_v1 next_spec;
    int saw_completed_hook;
    int typed_rc;
    int base_rc;
    uint32_t typed_error;
    uint32_t typed_field;
} csurface_postrun_state;

typedef struct csurface_failure_state {
    pf_strategy_t host;
    int submit_rc;
    int leg_rc;
    int calculations;
    uint64_t parent;
    uint64_t leg;
} csurface_failure_state;

/* A quantity the settlement cannot book is a typed refusal of its order, and a
 * leg whose level is no finite number ends alone. So this row takes its
 * settlement failure from a trail with a stop beyond every double: the short
 * opens at 2^1023, and the trail follows 2^1023 above its best price. */
static int csurface_nonrepresentable_on_bar(void* user, const pf_bar_t* bar,
                                            const pf_native_decision_v1* at) {
    csurface_failure_state* state = (csurface_failure_state*)user;
    pf_native_request_v1 request;
    (void)bar;
    (void)at;
    if (state->calculations++ != 0) return 0;
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = -1.0;
    request.trigger = PF_NATIVE_TRIGGER_MARKET;
    state->submit_rc = strategy_native_submit_v1(state->host, &request, &state->parent, NULL);
    request = blank_request();
    request.intent = PF_NATIVE_INTENT_REDUCE;
    request.reduce_size = PF_NATIVE_REDUCE_OWNER_OPENED;
    request.trigger = PF_NATIVE_TRIGGER_TRAIL;
    request.p1 = 0x1p1023;
    request.owner = PF_NATIVE_OWNER_WAIT_FOR_APPLIED;
    request.owner_n = 1u;
    request.owner_incarnations = &state->parent;
    state->leg_rc = strategy_native_submit_v1(state->host, &request, &state->leg, NULL);
    return 0;
}

static void check_csurface_failure_discriminator(void) {
    csurface_failure_state state;
    pf_native_callbacks_v1 table;
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_state_v1 result;
    pf_bar_t bars[3];
    int n = 0;
    int i;
    memset(&state, 0, sizeof(state));
    table = blank_callbacks(&state);
    table.on_bar = csurface_nonrepresentable_on_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "discriminator host create failed");
    if (!state.host) return;
    spec.session_key = "csurface-discriminator";
    spec.price_tick = 1.0;
    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0,
                 "discriminator host configure failed");
    for (i = 0; i < 3; ++i) {
        bars[i] = pf_twin_bars(&n)[i];
        bars[i].open = bars[i].high = bars[i].low = bars[i].close = 0x1p1023;
    }
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, 3, NULL), PF_NATIVE_E_RUN_FAILED,
                 "nonrepresentable stop did not fail settlement");
    CHECK_EQ_INT(state.submit_rc, PF_NATIVE_OK,
                 "the trail's owner was rejected at submission");
    CHECK_EQ_INT(state.leg_rc, PF_NATIVE_OK,
                 "the trail was rejected at submission");
    memset(&result, 0, sizeof(result));
    result.struct_size = (uint32_t)sizeof(result);
    CHECK_EQ_INT(strategy_native_state_v1(state.host, &result), PF_NATIVE_OK,
                 "discriminator state read failed");
    CHECK_EQ_INT(result.failure_code, PF_NATIVE_FAILURE_SETTLEMENT_FAILURE,
                 "the failure was not a settlement failure");
    CHECK_EQ_INT(result.failure_operation, PF_NATIVE_OPERATION_SETTLEMENT,
                 "the failure operation was not settlement");
    CHECK(result.failure_discriminator != 0u,
          "the C state dropped the kernel's nonzero failure discriminator");
    strategy_native_host_free(state.host);
}

static int csurface_postrun_hash_hook(void* user, uint64_t* digest) {
    csurface_postrun_state* state = (csurface_postrun_state*)user;
    pf_native_state_v1 lifecycle;
    pf_native_run_spec_ext_v1 ext;
    (void)digest;
    memset(&lifecycle, 0, sizeof(lifecycle));
    lifecycle.struct_size = (uint32_t)sizeof(lifecycle);
    if (strategy_native_state_v1(state->host, &lifecycle) != PF_NATIVE_OK
        || lifecycle.lifecycle != PF_NATIVE_LIFECYCLE_COMPLETED
        || state->saw_completed_hook) {
        return PF_NATIVE_ANSWER_DEFAULT;
    }
    state->saw_completed_hook = 1;
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    state->typed_rc = strategy_configure_native_ext_result_v1(
        state->host, &state->next_spec, &ext, &state->typed_error, &state->typed_field);
    state->base_rc = strategy_configure_native_v1(state->host, &state->next_spec);
    return PF_NATIVE_ANSWER_DEFAULT;
}

static int csurface_configure_in_begin(void* user) {
    csurface_configure_state* state = (csurface_configure_state*)user;
    pf_native_run_spec_ext_v1 ext;
    pf_native_fx_curve_v1 curve;
    pf_native_state_v1 lifecycle;
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    memset(&curve, 0, sizeof(curve));
    curve.struct_size = (uint32_t)sizeof(curve);
    state->base_rc = strategy_configure_native_v1(state->host, &state->spec);
    state->ext_rc = strategy_configure_native_ext_result_v1(
        state->host, &state->spec, &ext, &state->ext_error, &state->ext_field);
    state->fx_rc = strategy_configure_native_fx_curve_ext_v1(
        state->host, &curve, &state->fx_error, NULL);
    memset(&lifecycle, 0, sizeof(lifecycle));
    lifecycle.struct_size = (uint32_t)sizeof(lifecycle);
    state->state_rc = strategy_native_state_v1(state->host, &lifecycle);
    state->lifecycle_during_hook = lifecycle.lifecycle;
    state->begin_command_rc = strategy_native_cancel_all_v1(state->host);
    return 0;
}

static int csurface_command_in_input(void* user, const pf_bar_t* bar, int32_t input_index,
                                     int32_t completes_script_interval) {
    csurface_configure_state* state = (csurface_configure_state*)user;
    (void)bar;
    (void)input_index;
    (void)completes_script_interval;
    if (!state->input_checked) {
        state->input_command_rc = strategy_native_cancel_all_v1(state->host);
        state->input_checked = 1;
    }
    return 0;
}

static void check_csurface_create_and_configure_refusals(void) {
    pf_native_callbacks_v1 table = blank_callbacks(NULL);
    pf_strategy_t host;
    csurface_configure_state state;
    pf_native_state_v1 lifecycle;
    const pf_bar_t* bars;
    int n = 0;

    table.reserved1 = 1u;
    host = strategy_native_host_create_v1(&table);
    CHECK(host == NULL, "a nonzero callback-table reserved1 marker was accepted");
    if (host) strategy_native_host_free(host);

    /* The pre-existing base-ABI Ready misuse still goes to the kernel and
     * latches Contract. Running and Completed hash-hook calls use the new
     * early refusal. */
    table = blank_callbacks(NULL);
    host = strategy_native_host_create_v1(&table);
    CHECK(host != NULL, "Ready-contract host create failed");
    if (host) {
        pf_native_run_spec_v1 ready_spec = twin_spec();
        ready_spec.session_key = "csurface-ready-contract";
        /* The base entry point reads the word on a start with no money too, and
         * it takes the one on still sub-bars. */
        ready_spec.optional_mask |= PF_NATIVE_SPEC_OPTIONAL_ZERO_CAPITAL
                                    | PF_NATIVE_SPEC_OPTIONAL_WALK_STILL_SUB_BARS;
        ready_spec.initial_capital = 0.0;
        CHECK_EQ_INT(strategy_configure_native_v1(host, &ready_spec), 0,
                     "legacy configure refused zero capital");
        memset(&lifecycle, 0, sizeof(lifecycle));
        lifecycle.struct_size = (uint32_t)sizeof(lifecycle);
        CHECK_EQ_INT(strategy_native_state_v1(host, &lifecycle), PF_NATIVE_OK,
                     "legacy zero-capital state read");
        CHECK_EQ_INT(lifecycle.lifecycle, PF_NATIVE_LIFECYCLE_READY, "configured host is not Ready");
        CHECK_EQ_INT(lifecycle.failure_code, PF_NATIVE_FAILURE_NONE, "a Ready host carries a failure");
        CHECK_EQ_INT(strategy_configure_native_v1(host, &ready_spec), -1,
                     "base configure accepted a Ready host");
        memset(&lifecycle, 0, sizeof(lifecycle));
        lifecycle.struct_size = (uint32_t)sizeof(lifecycle);
        CHECK_EQ_INT(strategy_native_state_v1(host, &lifecycle), PF_NATIVE_OK,
                     "Ready-contract state read failed");
        CHECK_EQ_INT(lifecycle.lifecycle, PF_NATIVE_LIFECYCLE_FAILED,
                     "base Ready misuse lost its kernel Contract latch");
        CHECK_EQ_INT(lifecycle.failure_code, PF_NATIVE_FAILURE_CONTRACT,
                     "base Ready misuse latched another failure");
        strategy_native_host_free(host);
    }

    memset(&state, 0, sizeof(state));
    state.spec = twin_spec();
    state.spec.session_key = "csurface-configure-hook";
    table = blank_callbacks(&state);
    table.on_run_begin = csurface_configure_in_begin;
    table.on_input = csurface_command_in_input;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "configure-hook host create failed");
    if (!state.host) return;
    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &state.spec), 0,
                 "configure-hook initial setup failed");
    bars = pf_twin_bars(&n);
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, NULL), PF_NATIVE_OK,
                 "a refused configure inside on_run_begin failed the run");
    CHECK_EQ_INT(state.base_rc, -1, "base configure was accepted inside a hook frame");
    CHECK_EQ_INT(state.ext_rc, PF_NATIVE_E_STATE,
                 "extended configure was accepted inside a hook frame");
    CHECK_EQ_INT(state.ext_error, PF_NATIVE_SPEC_ERROR_WRONG_PHASE,
                 "extended configure did not name WrongPhase");
    CHECK_EQ_INT(state.ext_field, PF_NATIVE_SPEC_FIELD_NONE,
                 "extended configure named a field inside a hook frame");
    CHECK_EQ_INT(state.fx_rc, -1, "FX curve configure was accepted inside a hook frame");
    CHECK_EQ_INT(state.fx_error, PF_NATIVE_FX_CURVE_ERROR_WRONG_PHASE,
                 "FX curve configure did not name WrongPhase");
    CHECK_EQ_INT(state.state_rc, PF_NATIVE_OK, "hook could not read its native state");
    CHECK_EQ_INT(state.lifecycle_during_hook, PF_NATIVE_LIFECYCLE_RUNNING,
                 "a refused configure changed the hook's Running state");
    CHECK(state.begin_command_rc >= 0,
          "on_run_begin refused a command the C++ callback guard allows");
    CHECK(state.input_checked && state.input_command_rc >= 0,
          "on_input refused a command the C++ callback guard allows");
    memset(&lifecycle, 0, sizeof(lifecycle));
    lifecycle.struct_size = (uint32_t)sizeof(lifecycle);
    CHECK_EQ_INT(strategy_native_state_v1(state.host, &lifecycle), PF_NATIVE_OK,
                 "configure-hook final state read failed");
    CHECK_EQ_INT(lifecycle.lifecycle, PF_NATIVE_LIFECYCLE_COMPLETED,
                 "a hook-frame configure refusal failed the host");
    strategy_native_host_free(state.host);

    /* A hash read can call the C hook after the host reached Completed. This
     * frame must also refuse both configure routes and leave the read pure. */
    {
        csurface_postrun_state postrun;
        pf_native_run_spec_v1 first = twin_spec();
        memset(&postrun, 0, sizeof(postrun));
        first.session_key = "csurface-postrun-hook";
        postrun.next_spec = first;
        postrun.next_spec.run_number = 2;
        table = blank_callbacks(&postrun);
        table.on_hash_extension = csurface_postrun_hash_hook;
        postrun.host = strategy_native_host_create_v1(&table);
        CHECK(postrun.host != NULL, "postrun-hook host create failed");
        if (!postrun.host) return;
        CHECK_EQ_INT(strategy_configure_native_v1(postrun.host, &first), 0,
                     "postrun-hook initial setup failed");
        CHECK_EQ_INT(strategy_native_run_v1(postrun.host, bars, n, NULL), PF_NATIVE_OK,
                     "postrun-hook initial run failed");
        (void)strategy_broker_state_hash(postrun.host);
        CHECK(postrun.saw_completed_hook, "the Completed hash read did not call its C hook");
        CHECK_EQ_INT(postrun.typed_rc, PF_NATIVE_E_STATE,
                     "typed configure was accepted from a Completed hash hook");
        CHECK_EQ_INT(postrun.typed_error, PF_NATIVE_SPEC_ERROR_WRONG_PHASE,
                     "Completed hash hook did not name WrongPhase");
        CHECK_EQ_INT(postrun.typed_field, PF_NATIVE_SPEC_FIELD_NONE,
                     "Completed hash hook named a field");
        CHECK_EQ_INT(postrun.base_rc, -1,
                     "base configure was accepted from a Completed hash hook");
        memset(&lifecycle, 0, sizeof(lifecycle));
        lifecycle.struct_size = (uint32_t)sizeof(lifecycle);
        CHECK_EQ_INT(strategy_native_state_v1(postrun.host, &lifecycle), PF_NATIVE_OK,
                     "postrun-hook state read failed");
        CHECK_EQ_INT(lifecycle.lifecycle, PF_NATIVE_LIFECYCLE_COMPLETED,
                     "a hash read mutated the Completed native state");
        strategy_native_host_free(postrun.host);
    }
}

/* ── PX native-attempt characterization (lane px-native-attempt-repro) ─────
 *
 * strategy_native_run_v1 on a handle whose prior run completed, followed by a
 * call the kernel refuses. The header documents PF_NATIVE_OK as "the
 * run reached Completed" and the filled report as the run's own. These rows
 * pin what a refused attempt must answer, one group per refusal cause:
 *
 *   lifecycle      no re-arm between the two calls
 *   bad settings   a refused re-arm: a pre-kernel typed refusal (handle stays
 *                  Completed), a legacy invalid spec (latches Failed) and a
 *                  reused session key (latches Failed)
 *   bad feed       a successfully RE-ARMED (Ready) handle, then a bar array the
 *                  preflight refuses. A feed refused only because the handle is
 *                  not Ready is lifecycle coverage, never feed coverage.
 *   capability     a successfully re-armed handle whose retained intrabar path
 *                  fails its run-time preflight
 *
 * Every attempt records the actual return code, last_run_status, last error
 * text and code, native state and a DEEP COPY of the report's defined fields
 * (never struct bytes, pointers or padding). A scenario whose refusal is not
 * the cause it names prints "PXCAUSE ... NOT-REACHED" and asserts nothing
 * else, so a RED row is always a RED for the cause it states. The "control"
 * groups are behaviour that is already correct (C argument guards, a fresh
 * handle, a successful re-arm, a live stream snapshot) and must stay green
 * under any fix. */

#define PX_TEXT 256
#define PX_MAX_TRADES 8
#define PX_MAX_POINTS 64
#define PX_SENTINEL (-777)
#define PX_NOT_READY_TEXT "native run requires configure_native before each run"
#define PX_SPEC_REJECTED_TEXT "native run spec rejected"
#define PX_KEY_CHANGED_TEXT "native session key cannot change on a reused host"
#define PX_INTRABAR_TEXT "native intrabar path failed validation"

enum { PX_OUT_UNTOUCHED = 0, PX_OUT_EMPTY = 1, PX_OUT_ROWS = 2 };
static const char* const px_out_name[3] = {"untouched", "empty", "rows"};

typedef struct px_trade {
    int64_t entry_time;
    int64_t exit_time;
    double  entry_price;
    double  exit_price;
    double  pnl;
    double  pnl_pct;
    int     is_long;
    double  max_runup;
    double  max_drawdown;
    double  qty;
    double  commission;
    int32_t entry_bar_index;
    int32_t exit_bar_index;
    int32_t open_at_end;
} px_trade;

typedef struct px_point {
    int64_t time_ms;
    double  equity;
    double  open_profit;
} px_point;

/* The defined fields of a pf_report_t, deep-copied out of its heap arrays. */
typedef struct px_report {
    int      out_class;
    int      total_trades;
    int      trades_len;
    double   net_profit;
    int64_t  input_bars;
    int64_t  script_bars;
    int      input_tf_seconds;
    int      script_tf_seconds;
    int      script_tf_ratio;
    int      needs_aggregation;
    int      bar_magnifier_enabled;
    int      all_num_trades;
    int64_t  equity_len;
    int64_t  hash_len;
    int      trades_copied;
    int      points_copied;
    int      hashes_copied;
    px_trade trades[PX_MAX_TRADES];
    px_point points[PX_MAX_POINTS];
    uint64_t hashes[PX_MAX_POINTS];
} px_report;

typedef struct px_state {
    int      rc;
    uint32_t lifecycle;
    uint32_t failure_code;
    uint32_t failure_operation;
    uint32_t failure_discriminator;
    uint32_t completion;
    uint64_t failure_ordinal;
    uint64_t consumed_high_water;
    int64_t  decision_floor_ms;
} px_state;

typedef struct px_attempt {
    const char* tag;
    int         rc;
    int         last_status;
    char        error[PX_TEXT];
    char        error_code[PX_TEXT];
    px_state    st;
    int         hash_rc;
    uint64_t    hash;
    px_report   rep;
} px_attempt;

typedef struct px_fixture {
    pf_strategy_t         host;
    twin_state            cb;
    pf_native_run_spec_v1 spec;
    const pf_bar_t*       bars;
    int                   n;
    px_attempt            first;
} px_fixture;

static void px_expect(int ok, const char* scenario, const char* what) {
    if (!ok) {
        fprintf(stderr, "FAIL px %s: %s\n", scenario, what);
        ++failures;
    }
}

static int px_cause(int reached, const char* scenario, const char* cause) {
    printf("PXCAUSE scenario=%s cause=\"%s\" %s\n", scenario, cause,
           reached ? "REACHED" : "NOT-REACHED");
    fflush(stdout);
    if (!reached) {
        fprintf(stderr, "FAIL px %s: refusal cause not reached (%s); no RED is claimed for this row\n",
                scenario, cause);
        ++failures;
    }
    return reached;
}

static void px_copy_text(char* dst, size_t cap, const char* src) {
    dst[0] = '\0';
    if (!src) return;
    strncpy(dst, src, cap - 1);
    dst[cap - 1] = '\0';
}

/* A report pre-filled so "untouched" is distinguishable from "zero-filled". */
static void px_sentinel(pf_report_t* r) {
    memset(r, 0, sizeof(*r));
    r->total_trades = PX_SENTINEL;
    r->trades_len = PX_SENTINEL;
    r->net_profit = (double)PX_SENTINEL;
    r->input_bars_processed = PX_SENTINEL;
    r->script_bars_processed = PX_SENTINEL;
    r->equity_curve_len = PX_SENTINEL;
    r->broker_state_hash_len = PX_SENTINEL;
}

static int px_out_class(const pf_report_t* r) {
    if (r->total_trades == PX_SENTINEL && r->trades_len == PX_SENTINEL
        && r->net_profit == (double)PX_SENTINEL && r->input_bars_processed == PX_SENTINEL
        && r->script_bars_processed == PX_SENTINEL && r->equity_curve_len == PX_SENTINEL
        && r->broker_state_hash_len == PX_SENTINEL) {
        return PX_OUT_UNTOUCHED;
    }
    if (r->total_trades == 0 && r->trades_len == 0 && r->equity_curve_len == 0
        && r->input_bars_processed == 0 && r->script_bars_processed == 0) {
        return PX_OUT_EMPTY;
    }
    return PX_OUT_ROWS;
}

static void px_release(pf_report_t* r) {
    if (px_out_class(r) != PX_OUT_UNTOUCHED) strategy_native_report_free_v1(r);
}

static void px_snapshot(px_report* d, const pf_report_t* s) {
    int64_t i;
    memset(d, 0, sizeof(*d));
    d->out_class = px_out_class(s);
    d->total_trades = s->total_trades;
    d->trades_len = s->trades_len;
    d->net_profit = s->net_profit;
    d->input_bars = s->input_bars_processed;
    d->script_bars = s->script_bars_processed;
    d->input_tf_seconds = s->input_tf_seconds;
    d->script_tf_seconds = s->script_tf_seconds;
    d->script_tf_ratio = s->script_tf_ratio;
    d->needs_aggregation = s->needs_aggregation;
    d->bar_magnifier_enabled = s->bar_magnifier_enabled;
    d->all_num_trades = (int)s->metrics.all.num_trades;
    d->equity_len = s->equity_curve_len;
    d->hash_len = s->broker_state_hash_len;
    if (s->trades) {
        for (i = 0; i < (int64_t)s->trades_len && i < PX_MAX_TRADES; ++i) {
            const pf_trade_t* t = &s->trades[i];
            px_trade* c = &d->trades[d->trades_copied++];
            c->entry_time = t->entry_time;
            c->exit_time = t->exit_time;
            c->entry_price = t->entry_price;
            c->exit_price = t->exit_price;
            c->pnl = t->pnl;
            c->pnl_pct = t->pnl_pct;
            c->is_long = t->is_long;
            c->max_runup = t->max_runup;
            c->max_drawdown = t->max_drawdown;
            c->qty = t->qty;
            c->commission = t->commission;
            c->entry_bar_index = t->entry_bar_index;
            c->exit_bar_index = t->exit_bar_index;
            c->open_at_end = t->open_at_end;
        }
    }
    if (s->equity_curve) {
        for (i = 0; i < s->equity_curve_len && i < PX_MAX_POINTS; ++i) {
            px_point* c = &d->points[d->points_copied++];
            c->time_ms = s->equity_curve[i].time_ms;
            c->equity = s->equity_curve[i].equity;
            c->open_profit = s->equity_curve[i].open_profit;
        }
    }
    if (s->broker_state_hash) {
        for (i = 0; i < s->broker_state_hash_len && i < PX_MAX_POINTS; ++i) {
            d->hashes[d->hashes_copied++] = s->broker_state_hash[i];
        }
    }
}

static int px_same_double(double a, double b) {
    return a == b || (isnan(a) && isnan(b));
}

static int px_trade_equal(const px_trade* a, const px_trade* b) {
    return a->entry_time == b->entry_time && a->exit_time == b->exit_time
        && px_same_double(a->entry_price, b->entry_price)
        && px_same_double(a->exit_price, b->exit_price)
        && px_same_double(a->pnl, b->pnl) && px_same_double(a->pnl_pct, b->pnl_pct)
        && a->is_long == b->is_long
        && px_same_double(a->max_runup, b->max_runup)
        && px_same_double(a->max_drawdown, b->max_drawdown)
        && px_same_double(a->qty, b->qty) && px_same_double(a->commission, b->commission)
        && a->entry_bar_index == b->entry_bar_index && a->exit_bar_index == b->exit_bar_index
        && a->open_at_end == b->open_at_end;
}

/* Field-by-field equality of two deep copies. include_hash = 0 leaves the
 * per-bar continuation hashes out (they fold the run identity, so two runs
 * under different run numbers legitimately differ there). */
static int px_report_equal(const px_report* a, const px_report* b, int include_hash) {
    int i;
    if (a->total_trades != b->total_trades || a->trades_len != b->trades_len
        || !px_same_double(a->net_profit, b->net_profit)
        || a->input_bars != b->input_bars || a->script_bars != b->script_bars
        || a->input_tf_seconds != b->input_tf_seconds
        || a->script_tf_seconds != b->script_tf_seconds
        || a->script_tf_ratio != b->script_tf_ratio
        || a->needs_aggregation != b->needs_aggregation
        || a->bar_magnifier_enabled != b->bar_magnifier_enabled
        || a->all_num_trades != b->all_num_trades || a->equity_len != b->equity_len
        || a->trades_copied != b->trades_copied || a->points_copied != b->points_copied) {
        return 0;
    }
    for (i = 0; i < a->trades_copied; ++i) {
        if (!px_trade_equal(&a->trades[i], &b->trades[i])) return 0;
    }
    for (i = 0; i < a->points_copied; ++i) {
        if (a->points[i].time_ms != b->points[i].time_ms
            || !px_same_double(a->points[i].equity, b->points[i].equity)
            || !px_same_double(a->points[i].open_profit, b->points[i].open_profit)) {
            return 0;
        }
    }
    if (include_hash) {
        if (a->hash_len != b->hash_len || a->hashes_copied != b->hashes_copied) return 0;
        for (i = 0; i < a->hashes_copied; ++i) {
            if (a->hashes[i] != b->hashes[i]) return 0;
        }
    }
    return 1;
}

static void px_read_state(px_state* s, pf_strategy_t host) {
    pf_native_state_v1 raw;
    memset(s, 0, sizeof(*s));
    memset(&raw, 0, sizeof(raw));
    raw.struct_size = (uint32_t)sizeof(raw);
    s->rc = strategy_native_state_v1(host, &raw);
    if (s->rc != PF_NATIVE_OK) return;
    s->lifecycle = raw.lifecycle;
    s->failure_code = raw.failure_code;
    s->failure_operation = raw.failure_operation;
    s->failure_discriminator = raw.failure_discriminator;
    s->completion = raw.completion;
    s->failure_ordinal = raw.failure_ordinal;
    s->consumed_high_water = raw.consumed_high_water;
    s->decision_floor_ms = raw.decision_floor_ms;
}

/* Reads the presentation channels first: a later accessor may clear them. */
static void px_observe(px_attempt* a, const char* tag, pf_strategy_t host, int rc,
                       const pf_report_t* out) {
    memset(a, 0, sizeof(*a));
    a->tag = tag;
    a->rc = rc;
    a->last_status = strategy_last_run_status(host);
    px_copy_text(a->error, sizeof(a->error), strategy_get_last_error(host));
    px_copy_text(a->error_code, sizeof(a->error_code), strategy_get_last_error_code(host));
    px_read_state(&a->st, host);
    a->hash_rc = strategy_native_continuation_hash_v1(host, &a->hash);
    px_snapshot(&a->rep, out);
}

static void px_print(const px_attempt* a) {
    printf("PXREC tag=%s rc=%d last_status=%d error=\"%s\" error_code=\"%s\" state_rc=%d "
           "lifecycle=%u failure=%u op=%u disc=%u completion=%u hwm=%llu hash_rc=%d hash=%016llx "
           "out=%s total_trades=%d trades_len=%d net_profit=%.17g input_bars=%lld "
           "script_bars=%lld equity_len=%lld hash_len=%lld\n",
           a->tag, a->rc, a->last_status, a->error, a->error_code, a->st.rc,
           (unsigned)a->st.lifecycle, (unsigned)a->st.failure_code,
           (unsigned)a->st.failure_operation, (unsigned)a->st.failure_discriminator,
           (unsigned)a->st.completion, (unsigned long long)a->st.consumed_high_water,
           a->hash_rc, (unsigned long long)a->hash, px_out_name[a->rep.out_class],
           a->rep.total_trades, a->rep.trades_len, a->rep.net_profit,
           (long long)a->rep.input_bars, (long long)a->rep.script_bars,
           (long long)a->rep.equity_len, (long long)a->rep.hash_len);
    fflush(stdout);
}

static void px_print_configure(const char* tag, pf_strategy_t host, int rc, uint32_t error,
                               uint32_t field) {
    char text[PX_TEXT];
    px_state st;
    const int status = strategy_last_run_status(host);
    px_copy_text(text, sizeof(text), strategy_get_last_error(host));
    px_read_state(&st, host);
    printf("PXCFG tag=%s rc=%d error=%u field=%u last_status=%d last_error=\"%s\" "
           "lifecycle=%u failure=%u hwm=%llu\n",
           tag, rc, (unsigned)error, (unsigned)field, status, text, (unsigned)st.lifecycle,
           (unsigned)st.failure_code, (unsigned long long)st.consumed_high_water);
    fflush(stdout);
}

/* One clean first run on a fresh handle: the setup of every refused-attempt
 * row, and itself the "fresh handle" positive control. */
static int px_open(px_fixture* f, const char* scenario, const char* session_key) {
    pf_native_callbacks_v1 table;
    pf_report_t out;
    int rc;
    memset(f, 0, sizeof(*f));
    f->spec = twin_spec();
    f->spec.session_key = session_key;
    table = blank_callbacks(&f->cb);
    table.on_bar = twin_on_bar;
    f->host = strategy_native_host_create_v1(&table);
    if (!f->host) {
        px_expect(0, scenario, "host create failed");
        return 0;
    }
    f->cb.host = f->host;
    f->bars = pf_twin_bars(&f->n);
    if (strategy_configure_native_v1(f->host, &f->spec) != 0) {
        px_expect(0, scenario, "first configure refused");
        strategy_native_host_free(f->host);
        f->host = NULL;
        return 0;
    }
    px_sentinel(&out);
    rc = strategy_native_run_v1(f->host, f->bars, f->n, &out);
    px_observe(&f->first, "first-run", f->host, rc, &out);
    px_release(&out);
    printf("PXSETUP scenario=%s\n", scenario);
    px_print(&f->first);
    if (!px_cause(f->first.rc == PF_NATIVE_OK && f->first.last_status == 0
                      && f->first.error[0] == '\0'
                      && f->first.st.lifecycle == PF_NATIVE_LIFECYCLE_COMPLETED
                      && f->first.st.consumed_high_water == 1u
                      && f->first.rep.out_class == PX_OUT_ROWS && f->first.rep.trades_copied >= 1,
                  scenario, "the first run completed cleanly with rows that could go stale")) {
        strategy_native_host_free(f->host);
        f->host = NULL;
        return 0;
    }
    return 1;
}

/* What every refused attempt must answer. The cause check comes first
 * and gates the rest. A Failed host keeps the text of the refusal that latched
 * it (the run call stops at prepare_public_begin), so for the latch rows the
 * retained text names the settings cause. status_channel = 1 asserts that
 * last_run_status records the refusal (true on every row measured). */
static void px_check_refused(const char* scenario, const px_fixture* f, const px_attempt* a,
                             const char* cause_text, int cause_is_prefix, uint32_t lifecycle,
                             uint32_t failure_code, int status_channel) {
    const size_t len = strlen(cause_text);
    const int text_ok = cause_is_prefix ? strncmp(a->error, cause_text, len) == 0
                                        : strcmp(a->error, cause_text) == 0;
    if (!px_cause(text_ok && a->st.rc == PF_NATIVE_OK && a->st.lifecycle == lifecycle
                      && a->st.failure_code == failure_code,
                  scenario, cause_text)) {
        return;
    }
    if (status_channel) {
        px_expect(a->last_status != 0, scenario,
                  "last_run_status does not record the refused attempt");
    }
    /* The return value is this attempt's status, not the handle's lifecycle. */
    px_expect(a->rc != PF_NATIVE_OK && a->rc < 0, scenario,
              "refused attempt did not return a failure status (current-attempt status)");
    /* The report is this attempt's, never an earlier attempt's. */
    px_expect(a->rep.out_class != PX_OUT_ROWS, scenario,
              "refused attempt published report rows (no-report)");
    px_expect(!(a->rep.out_class == PX_OUT_ROWS && px_report_equal(&a->rep, &f->first.rep, 1)),
              scenario, "refused attempt published the previous run's report, every defined field equal");
}

/* ── Controls: behaviour that is already correct and must stay so ─── */

static void px_control_rearm(void) {
    const char* scenario = "control-successful-rearm";
    px_fixture f;
    px_attempt a;
    pf_report_t out;
    pf_native_run_spec_v1 next;
    int rc;
    if (!px_open(&f, scenario, "px-native-attempt-control-rearm")) return;
    next = f.spec;
    next.run_number = 2;
    rc = strategy_configure_native_v1(f.host, &next);
    px_expect(rc == 0, scenario, "the re-arm configure was refused");
    f.cb.calculations = 0;
    px_sentinel(&out);
    rc = strategy_native_run_v1(f.host, f.bars, f.n, &out);
    px_observe(&a, "control-rearm.second-run", f.host, rc, &out);
    px_release(&out);
    px_print(&a);
    px_expect(a.rc == PF_NATIVE_OK && a.last_status == 0 && a.error[0] == '\0', scenario,
              "a re-armed run is not a clean success");
    px_expect(a.st.lifecycle == PF_NATIVE_LIFECYCLE_COMPLETED && a.st.consumed_high_water == 2u,
              scenario, "a re-armed run did not complete as run 2");
    px_expect(a.rep.out_class == PX_OUT_ROWS && px_report_equal(&a.rep, &f.first.rep, 0), scenario,
              "a re-armed run's report differs from the first run's (same bars, same callbacks)");
    strategy_native_host_free(f.host);
}

static void px_control_c_guards(void) {
    const char* scenario = "control-null-handle-and-fresh-handle";
    pf_native_callbacks_v1 table = blank_callbacks(NULL);
    pf_report_t out;
    px_attempt a;
    pf_strategy_t host;
    const pf_bar_t* bars;
    int n = 0;
    int rc;
    bars = pf_twin_bars(&n);
    px_sentinel(&out);
    rc = strategy_native_run_v1(NULL, bars, n, &out);
    px_expect(rc == PF_NATIVE_E_HANDLE && px_out_class(&out) == PX_OUT_UNTOUCHED, scenario,
              "a NULL handle was not refused with E_HANDLE and an untouched report");
    host = strategy_native_host_create_v1(&table);
    px_expect(host != NULL, scenario, "fresh host create failed");
    if (!host) return;
    px_sentinel(&out);
    rc = strategy_native_run_v1(host, bars, n, &out);
    px_observe(&a, "control-fresh-unconfigured.run", host, rc, &out);
    px_release(&out);
    px_print(&a);
    px_expect(a.rc == PF_NATIVE_E_RUN_FAILED, scenario,
              "a never-configured handle did not answer E_RUN_FAILED");
    px_expect(a.st.lifecycle == PF_NATIVE_LIFECYCLE_UNCONFIGURED, scenario,
              "a never-configured handle left Unconfigured");
    px_expect(a.rep.out_class != PX_OUT_ROWS, scenario,
              "a never-configured handle published report rows");
    strategy_native_host_free(host);
}

static void px_control_stream_snapshot(void) {
    const char* scenario = "control-live-stream-snapshot";
    px_fixture f;
    px_attempt mid;
    px_attempt end;
    pf_native_callbacks_v1 table;
    pf_report_t out;
    int rc;
    int i;
    memset(&f, 0, sizeof(f));
    f.spec = twin_spec();
    f.spec.session_key = "px-native-attempt-control-stream";
    table = blank_callbacks(&f.cb);
    table.on_bar = twin_on_bar;
    f.host = strategy_native_host_create_v1(&table);
    px_expect(f.host != NULL, scenario, "stream host create failed");
    if (!f.host) return;
    f.cb.host = f.host;
    f.bars = pf_twin_bars(&f.n);
    px_expect(strategy_configure_native_v1(f.host, &f.spec) == 0, scenario, "stream configure refused");
    px_expect(strategy_stream_begin(f.host, f.bars, 4, "5", "5") == 0, scenario,
              "the stream warmup did not begin");
    for (i = 4; i < 24; ++i) {
        if (strategy_stream_push_bar(f.host, &f.bars[i]) != 0) {
            px_expect(0, scenario, "a live bar was refused");
            break;
        }
    }
    px_sentinel(&out);
    rc = strategy_stream_fill_report(f.host, &out);
    px_observe(&mid, "control-stream.mid-snapshot", f.host, rc, &out);
    px_release(&out);
    px_print(&mid);
    px_expect(mid.rc == 0 && mid.rep.out_class == PX_OUT_ROWS && mid.rep.script_bars > 0,
              scenario, "a mid-stream snapshot did not return the stream's own rows");
    for (i = 24; i < f.n; ++i) {
        if (strategy_stream_push_bar(f.host, &f.bars[i]) != 0) {
            px_expect(0, scenario, "a later live bar was refused");
            break;
        }
    }
    px_expect(strategy_stream_end(f.host, 0) == 0, scenario, "the stream did not end");
    px_sentinel(&out);
    rc = strategy_stream_fill_report(f.host, &out);
    px_observe(&end, "control-stream.final-snapshot", f.host, rc, &out);
    px_release(&out);
    px_print(&end);
    px_expect(end.rc == 0 && end.rep.out_class == PX_OUT_ROWS
                  && end.rep.script_bars >= mid.rep.script_bars,
              scenario, "the final stream snapshot did not extend the mid-stream one");
    strategy_native_host_free(f.host);
}

/* ── Refused second attempts, one scenario per cause ──────────────── */

static void px_refused_lifecycle(void) {
    const char* scenario = "refused-lifecycle-no-rearm";
    px_fixture f;
    px_attempt a;
    pf_report_t out;
    int rc;
    if (!px_open(&f, scenario, "px-native-attempt-lifecycle")) return;
    /* Negative control: the C argument guard answers before the kernel, even on
     * a Completed handle, and never fills a report. */
    px_sentinel(&out);
    rc = strategy_native_run_v1(f.host, NULL, f.n, &out);
    px_observe(&a, "control-c-guard.completed-null-bars", f.host, rc, &out);
    px_release(&out);
    px_print(&a);
    px_expect(a.rc == PF_NATIVE_E_ARGUMENT && a.rep.out_class == PX_OUT_UNTOUCHED
                  && a.st.lifecycle == PF_NATIVE_LIFECYCLE_COMPLETED,
              scenario, "NULL bars on a Completed handle was not refused by the C guard before any report");
    /* A bad feed on a Completed handle is refused as "not Ready" before the bar
     * preflight runs: that is lifecycle coverage, recorded here, never feed
     * coverage (the feed rows re-arm the handle first). */
    {
        pf_bar_t bad_bars[TWIN_BARS];
        memcpy(bad_bars, f.bars, sizeof(bad_bars));
        bad_bars[20].timestamp = bad_bars[19].timestamp;
        px_sentinel(&out);
        rc = strategy_native_run_v1(f.host, bad_bars, f.n, &out);
        px_observe(&a, "lifecycle.bad-feed-on-completed-handle(not-feed-coverage)", f.host, rc, &out);
        px_release(&out);
        px_print(&a);
    }
    px_sentinel(&out);
    rc = strategy_native_run_v1(f.host, f.bars, f.n, &out);
    px_observe(&a, "lifecycle.second-call", f.host, rc, &out);
    px_release(&out);
    px_print(&a);
    px_expect(a.st.consumed_high_water == f.first.st.consumed_high_water, scenario,
              "the refused second call moved the consumed high-water mark");
    px_check_refused(scenario, &f, &a, PX_NOT_READY_TEXT, 0, PF_NATIVE_LIFECYCLE_COMPLETED,
                     PF_NATIVE_FAILURE_NONE, 1);
    strategy_native_host_free(f.host);
}

static void px_refused_settings_typed(void) {
    const char* scenario = "refused-bad-settings-typed-refusal";
    px_fixture f;
    px_attempt a;
    pf_report_t out;
    pf_native_run_spec_v1 bad;
    pf_native_run_spec_ext_v1 ext;
    uint32_t error = TYPED_UNTOUCHED;
    uint32_t field = TYPED_UNTOUCHED;
    px_state st;
    int cfg;
    int rc;
    if (!px_open(&f, scenario, "px-native-attempt-settings-typed")) return;
    bad = f.spec;
    bad.run_number = 2;
    bad.initial_capital = 0.0;
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    cfg = strategy_configure_native_ext_result_v1(f.host, &bad, &ext, &error, &field);
    px_print_configure("bad-settings-typed.configure", f.host, cfg, error, field);
    px_read_state(&st, f.host);
    if (!px_cause(cfg == PF_NATIVE_E_ARGUMENT && error == PF_NATIVE_SPEC_ERROR_NOT_FINITE_POSITIVE
                      && field == PF_NATIVE_SPEC_FIELD_INITIAL_CAPITAL
                      && st.lifecycle == PF_NATIVE_LIFECYCLE_COMPLETED,
                  scenario, "typed settings refusal named initial_capital and left the handle Completed")) {
        strategy_native_host_free(f.host);
        return;
    }
    px_sentinel(&out);
    rc = strategy_native_run_v1(f.host, f.bars, f.n, &out);
    px_observe(&a, "bad-settings-typed.second-call", f.host, rc, &out);
    px_release(&out);
    px_print(&a);
    px_check_refused(scenario, &f, &a, PX_NOT_READY_TEXT, 0, PF_NATIVE_LIFECYCLE_COMPLETED,
                     PF_NATIVE_FAILURE_NONE, 1);
    strategy_native_host_free(f.host);
}

static void px_refused_settings_latch(void) {
    const char* scenario = "refused-bad-settings-invalid-spec-latch";
    px_fixture f;
    px_attempt a;
    pf_report_t out;
    pf_native_run_spec_v1 bad;
    px_state st;
    int cfg;
    int rc;
    if (!px_open(&f, scenario, "px-native-attempt-settings-latch")) return;
    bad = f.spec;
    bad.run_number = 2;
    bad.initial_capital = 0.0;
    cfg = strategy_configure_native_v1(f.host, &bad);
    px_print_configure("bad-settings-latch.configure", f.host, cfg, 0u, 0u);
    px_read_state(&st, f.host);
    if (!px_cause(cfg == -1 && st.lifecycle == PF_NATIVE_LIFECYCLE_FAILED
                      && st.failure_code == PF_NATIVE_FAILURE_INVALID_SPECIFICATION,
                  scenario, "legacy configure of an invalid spec latched Failed(InvalidSpecification)")) {
        strategy_native_host_free(f.host);
        return;
    }
    px_sentinel(&out);
    rc = strategy_native_run_v1(f.host, f.bars, f.n, &out);
    px_observe(&a, "bad-settings-latch.second-call", f.host, rc, &out);
    px_release(&out);
    px_print(&a);
    px_check_refused(scenario, &f, &a, PX_SPEC_REJECTED_TEXT, 0, PF_NATIVE_LIFECYCLE_FAILED,
                     PF_NATIVE_FAILURE_INVALID_SPECIFICATION, 1);
    strategy_native_host_free(f.host);
}

static void px_refused_settings_reuse(void) {
    const char* scenario = "refused-bad-settings-reused-session-key";
    px_fixture f;
    px_attempt a;
    pf_report_t out;
    pf_native_run_spec_v1 changed;
    pf_native_run_spec_ext_v1 ext;
    uint32_t error = TYPED_UNTOUCHED;
    uint32_t field = TYPED_UNTOUCHED;
    px_state st;
    int cfg;
    int rc;
    if (!px_open(&f, scenario, "px-native-attempt-settings-reuse")) return;
    changed = f.spec;
    changed.session_key = "px-native-attempt-settings-reuse-changed";
    changed.run_number = 2;
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    cfg = strategy_configure_native_ext_result_v1(f.host, &changed, &ext, &error, &field);
    px_print_configure("bad-settings-reuse.configure", f.host, cfg, error, field);
    px_read_state(&st, f.host);
    if (!px_cause(cfg == PF_NATIVE_E_ARGUMENT
                      && error == PF_NATIVE_SPEC_ERROR_SESSION_KEY_CHANGED_ON_REUSE
                      && field == PF_NATIVE_SPEC_FIELD_SESSION_KEY
                      && st.lifecycle == PF_NATIVE_LIFECYCLE_FAILED
                      && st.failure_code == PF_NATIVE_FAILURE_CONTRACT,
                  scenario, "a reused host's changed session key latched Failed(Contract)")) {
        strategy_native_host_free(f.host);
        return;
    }
    px_sentinel(&out);
    rc = strategy_native_run_v1(f.host, f.bars, f.n, &out);
    px_observe(&a, "bad-settings-reuse.second-call", f.host, rc, &out);
    px_release(&out);
    px_print(&a);
    px_check_refused(scenario, &f, &a, PX_KEY_CHANGED_TEXT, 0, PF_NATIVE_LIFECYCLE_FAILED,
                     PF_NATIVE_FAILURE_CONTRACT, 1);
    strategy_native_host_free(f.host);
}

/* The feed cause. The handle is re-armed FIRST, so the refusal that answers is
 * the bar preflight's; the C argument guards on the same Ready handle are the
 * negative controls (they refuse before the kernel and never fill a report). */
static void px_refused_feed(void) {
    const char* scenario = "refused-bad-feed-after-rearm";
    px_fixture f;
    px_attempt a;
    px_attempt guard;
    pf_report_t out;
    pf_native_run_spec_v1 next;
    pf_bar_t bad_bars[TWIN_BARS];
    px_state st;
    int rc;
    if (!px_open(&f, scenario, "px-native-attempt-feed")) return;
    next = f.spec;
    next.run_number = 2;
    rc = strategy_configure_native_v1(f.host, &next);
    px_read_state(&st, f.host);
    if (!px_cause(rc == 0 && st.lifecycle == PF_NATIVE_LIFECYCLE_READY, scenario,
                  "the handle was re-armed to Ready before the bad feed")) {
        strategy_native_host_free(f.host);
        return;
    }

    /* Negative controls: the C argument guards, already correct. */
    px_sentinel(&out);
    rc = strategy_native_run_v1(f.host, NULL, f.n, &out);
    px_observe(&guard, "control-c-guard.null-bars", f.host, rc, &out);
    px_release(&out);
    px_print(&guard);
    px_expect(guard.rc == PF_NATIVE_E_ARGUMENT && guard.rep.out_class == PX_OUT_UNTOUCHED
                  && guard.st.lifecycle == PF_NATIVE_LIFECYCLE_READY,
              scenario, "NULL bars with n > 0 was not refused by the C guard before any report");
    px_sentinel(&out);
    rc = strategy_native_run_v1(f.host, f.bars, -1, &out);
    px_observe(&guard, "control-c-guard.negative-count", f.host, rc, &out);
    px_release(&out);
    px_print(&guard);
    px_expect(guard.rc == PF_NATIVE_E_ARGUMENT && guard.rep.out_class == PX_OUT_UNTOUCHED
                  && guard.st.lifecycle == PF_NATIVE_LIFECYCLE_READY,
              scenario, "a negative count was not refused by the C guard before any report");

    /* The feed refusal: a repeated timestamp, reached through preflight_bars. */
    memcpy(bad_bars, f.bars, sizeof(bad_bars));
    bad_bars[20].timestamp = bad_bars[19].timestamp;
    px_sentinel(&out);
    rc = strategy_native_run_v1(f.host, bad_bars, f.n, &out);
    px_observe(&a, "bad-feed.second-call", f.host, rc, &out);
    px_release(&out);
    px_print(&a);
    px_check_refused(scenario, &f, &a, "bar[", 1, PF_NATIVE_LIFECYCLE_READY,
                     PF_NATIVE_FAILURE_NONE, 1);

    /* Refusals do not consume the arm: the same Ready handle then runs clean. */
    f.cb.calculations = 0;
    px_sentinel(&out);
    rc = strategy_native_run_v1(f.host, f.bars, f.n, &out);
    px_observe(&guard, "control-rearm.valid-run-after-refusals", f.host, rc, &out);
    px_release(&out);
    px_print(&guard);
    px_expect(guard.rc == PF_NATIVE_OK && guard.last_status == 0 && guard.error[0] == '\0'
                  && guard.st.lifecycle == PF_NATIVE_LIFECYCLE_COMPLETED
                  && guard.st.consumed_high_water == 2u
                  && px_report_equal(&guard.rep, &f.first.rep, 0),
              scenario, "the valid run after the refusals was not a clean run 2");
    strategy_native_host_free(f.host);
}

/* The capability cause: a retained intrabar path whose lower feed is refused by
 * the run-time preflight, on a handle that was re-armed with it. */
static pf_bar_t px_bad_lower[TWIN_BARS * SUB_PER_BAR];

static void px_refused_capability(void) {
    const char* scenario = "refused-capability-intrabar-path-after-rearm";
    px_fixture f;
    px_attempt a;
    pf_report_t out;
    pf_native_run_spec_v1 next;
    pf_native_run_spec_ext_v1 ext;
    const pf_bar_t* lower;
    uint32_t error = TYPED_UNTOUCHED;
    uint32_t field = TYPED_UNTOUCHED;
    px_state st;
    int lower_n = 0;
    int cfg;
    int rc;
    if (!px_open(&f, scenario, "px-native-attempt-capability")) return;
    lower = lower_feed(&lower_n);
    memcpy(px_bad_lower, lower, sizeof(px_bad_lower));
    px_bad_lower[3].timestamp = px_bad_lower[2].timestamp;
    next = f.spec;
    next.run_number = 2;
    memset(&ext, 0, sizeof(ext));
    ext.struct_size = (uint32_t)sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_INTRABAR;
    ext.intrabar_kind = PF_NATIVE_INTRABAR_LOWER_TF;
    ext.intrabar_tf = "1";
    ext.intrabar_bars = px_bad_lower;
    ext.intrabar_n = lower_n;
    ext.intrabar_samples = 4;
    ext.intrabar_distribution = PF_MAGNIFIER_ENDPOINTS;
    ext.intrabar_volume_weighted = 0u;
    ext.intrabar_volume_weighted_min_samples = 2;
    ext.intrabar_volume_weighted_max_samples = 64;
    ext.intrabar_sample_eligibility = PF_NATIVE_SAMPLE_CONTINUOUS_SEGMENTS;
    cfg = strategy_configure_native_ext_result_v1(f.host, &next, &ext, &error, &field);
    px_print_configure("capability.configure", f.host, cfg, error, field);
    px_read_state(&st, f.host);
    if (!px_cause(cfg == PF_NATIVE_OK && st.lifecycle == PF_NATIVE_LIFECYCLE_READY, scenario,
                  "the handle was re-armed to Ready with an intrabar path whose lower feed is bad")) {
        strategy_native_host_free(f.host);
        return;
    }
    px_sentinel(&out);
    rc = strategy_native_run_v1(f.host, f.bars, f.n, &out);
    px_observe(&a, "capability.second-call", f.host, rc, &out);
    px_release(&out);
    px_print(&a);
    px_check_refused(scenario, &f, &a, PX_INTRABAR_TEXT, 0, PF_NATIVE_LIFECYCLE_READY,
                     PF_NATIVE_FAILURE_NONE, 1);
    strategy_native_host_free(f.host);
}

static void check_px_native_attempt(void) {
    printf("PXSUITE begin\n");
    px_control_rearm();
    px_control_c_guards();
    px_control_stream_snapshot();
    px_refused_lifecycle();
    px_refused_settings_typed();
    px_refused_settings_latch();
    px_refused_settings_reuse();
    px_refused_feed();
    px_refused_capability();
    printf("PXSUITE end\n");
    fflush(stdout);
}

/* A genuine host that produces a trade and then fails: the twin arm's entry
 * and flatten close one round trip, then the callback refuses five
 * calculations after the exit. With a non-NULL out the failed call keeps its
 * own partial report (the closed trade and the bar counters of the run that
 * began, as before the attempt gate), and the next call on the Failed handle is
 * refused without beginning: E_RUN_FAILED and the empty report, never the failed
 * run's rows. Defined fields only. */
static int partial_trade_then_fail_on_bar(void* user, const pf_bar_t* bar,
                                          const pf_native_decision_v1* at) {
    twin_state* state = (twin_state*)user;
    const int rc = twin_on_bar(user, bar, at);
    if (rc != 0) return rc;
    return state->calculations == PF_TWIN_EXIT_BAR + 5 ? 7 : 0;
}

static void check_started_then_failed_report(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    pf_native_state_v1 native_state;
    twin_state state;
    pf_report_t report;
    pf_report_t reuse;
    const pf_bar_t* bars;
    int n = 0;

    memset(&state, 0, sizeof(state));
    memset(&report, 0, sizeof(report));
    table = blank_callbacks(&state);
    table.on_bar = partial_trade_then_fail_on_bar;
    state.host = strategy_native_host_create_v1(&table);
    CHECK(state.host != NULL, "partial-report host create failed");
    if (!state.host) return;
    CHECK_EQ_INT(strategy_configure_native_v1(state.host, &spec), 0, "partial-report configure");
    bars = pf_twin_bars(&n);
    CHECK(n > PF_TWIN_EXIT_BAR + 5, "the twin bars end before the failing calculation");
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, &report), PF_NATIVE_E_RUN_FAILED,
                 "a callback failure after a trade did not fail the run");
    memset(&native_state, 0, sizeof(native_state));
    native_state.struct_size = (uint32_t)sizeof(native_state);
    CHECK_EQ_INT(strategy_native_state_v1(state.host, &native_state), PF_NATIVE_OK,
                 "failed-state read");
    CHECK_EQ_INT(native_state.lifecycle, PF_NATIVE_LIFECYCLE_FAILED, "lifecycle is not Failed");
    CHECK_EQ_INT(state.command_error, 0, "a command returned an error before the failure");
    CHECK_EQ_INT(report.total_trades, 1, "the partial report lost the closed trade");
    CHECK_EQ_INT(report.trades_len, 1, "the partial report lost the trade row");
    CHECK(report.trades != NULL, "the partial report has no trade array");
    CHECK(report.script_bars_processed > PF_TWIN_EXIT_BAR,
          "the partial report lost the bar counters");
    strategy_native_report_free_v1(&report);

    /* Indeterminate bytes in, the empty report out: overwritten, never freed. */
    memset(&reuse, 0x5a, sizeof(reuse));
    CHECK_EQ_INT(strategy_native_run_v1(state.host, bars, n, &reuse), PF_NATIVE_E_RUN_FAILED,
                 "a Failed handle ran again");
    CHECK_EQ_INT(reuse.total_trades, 0, "the refused call kept the failed run's trade count");
    CHECK_EQ_INT(reuse.trades_len, 0, "the refused call kept the failed run's trade rows");
    CHECK(reuse.trades == NULL, "the refused call handed out the failed run's trade array");
    CHECK_EQ_INT(reuse.script_bars_processed, 0,
                 "the refused call kept the failed run's bar counters");
    strategy_native_report_free_v1(&reuse);
    strategy_native_host_free(state.host);
}

/* A genuine nested call. The twin host drives a second strategy_native_run_v1
 * on its OWN handle from inside the calculation callback, five calculations
 * after the flatten (the round trip is closed by then), over an output that
 * holds indeterminate bytes. The engine refuses a begin while the host runs (a
 * contract failure), so the nested call began nothing: it answers E_RUN_FAILED
 * with the empty report, overwritten and never freed. The outer run did begin.
 * It ends Failed (the nested refusal latched the lifecycle; the lifecycle is
 * read here, never assumed Running) and still publishes its OWN partial rows:
 * the closed trade stays. Two separate effects of the one nested exit are
 * observed: the nested caller's report is empty, and the outer call keeps its
 * right to publish. Defined fields only. */
typedef struct nested_report_state {
    twin_state      twin;       /* the twin callback's own state, first member */
    const pf_bar_t* bars;
    int             n;
    int             fired;      /* the nested call was made */
    int             nested_rc;
    pf_report_t     nested;     /* the nested call's output */
} nested_report_state;

static int nested_run_after_trade_on_bar(void* user, const pf_bar_t* bar,
                                         const pf_native_decision_v1* at) {
    nested_report_state* state = (nested_report_state*)user;
    const int rc = twin_on_bar(&state->twin, bar, at);
    if (rc != 0) return rc;
    if (state->twin.calculations == PF_TWIN_EXIT_BAR + 5 && !state->fired) {
        state->fired = 1;
        memset(&state->nested, 0x5a, sizeof(state->nested));
        state->nested_rc = strategy_native_run_v1(state->twin.host, state->bars, state->n,
                                                  &state->nested);
    }
    return 0;
}

static void check_nested_run_report_ownership(void) {
    pf_native_run_spec_v1 spec = twin_spec();
    pf_native_callbacks_v1 table;
    nested_report_state state;
    pf_report_t report;
    px_state after;
    const pf_bar_t* bars;
    int n = 0;

    memset(&state, 0, sizeof(state));
    memset(&report, 0, sizeof(report));
    table = blank_callbacks(&state);
    table.on_bar = nested_run_after_trade_on_bar;
    state.twin.host = strategy_native_host_create_v1(&table);
    CHECK(state.twin.host != NULL, "nested-report host create failed");
    if (!state.twin.host) return;
    CHECK_EQ_INT(strategy_configure_native_v1(state.twin.host, &spec), 0,
                 "nested-report configure");
    bars = pf_twin_bars(&n);
    CHECK(n > PF_TWIN_EXIT_BAR + 5, "the twin bars end before the nested call");
    state.bars = bars;
    state.n = n;
    CHECK_EQ_INT(strategy_native_run_v1(state.twin.host, bars, n, &report), PF_NATIVE_E_RUN_FAILED,
                 "a run whose callback made a nested run did not fail");
    CHECK_EQ_INT(state.fired, 1, "the nested run was never made");
    CHECK_EQ_INT(state.twin.command_error, 0, "a command returned an error before the nested run");

    /* The nested call: refused without beginning, the empty report. */
    CHECK_EQ_INT(state.nested_rc, PF_NATIVE_E_RUN_FAILED, "the nested run was not refused");
    CHECK_EQ_INT(state.nested.total_trades, 0, "the nested call kept a trade count");
    CHECK_EQ_INT(state.nested.trades_len, 0, "the nested call kept trade rows");
    CHECK(state.nested.trades == NULL, "the nested call handed out a trade array");
    CHECK_EQ_INT(state.nested.input_bars_processed, 0,
                 "the nested call kept the outer run's input counter");
    CHECK_EQ_INT(state.nested.script_bars_processed, 0,
                 "the nested call kept the outer run's bar counters");
    CHECK(state.nested.equity_curve == NULL, "the nested call handed out an equity curve");
    strategy_native_report_free_v1(&state.nested);

    /* The outer call: it began, so its partial rows are its own. */
    px_read_state(&after, state.twin.host);
    CHECK_EQ_INT(after.rc, PF_NATIVE_OK, "outer state read");
    CHECK_EQ_INT(after.lifecycle, PF_NATIVE_LIFECYCLE_FAILED, "the outer lifecycle is not Failed");
    CHECK_EQ_INT(after.failure_code, PF_NATIVE_FAILURE_CONTRACT,
                 "the nested refusal did not latch a contract failure");
    CHECK_EQ_INT(report.total_trades, 1, "the outer report lost the closed trade");
    CHECK_EQ_INT(report.trades_len, 1, "the outer report lost the trade row");
    CHECK(report.trades != NULL, "the outer report has no trade array");
    CHECK(report.script_bars_processed > PF_TWIN_EXIT_BAR,
          "the outer report lost the bar counters");
    strategy_native_report_free_v1(&report);
    strategy_native_host_free(state.twin.host);
}

int pf_native_c_api_checks(void) {
    failures = 0;
    check_csurface_create_and_configure_refusals();
    check_csurface_failure_discriminator();
    check_struct_and_tag_refusals();
    check_spec_extension();
    check_lifecycle_round_trips();
    check_moved_full_close();
    check_market_group_close();
    check_callback_failure_latch();
    check_started_then_failed_report();
    check_nested_run_report_ownership();
    check_event_polling();
    check_event_retention();
    check_unrepresentable_quantity();
    check_unfilled_order_cap_tail();
    check_quiet_interval_word();
    check_unfilled_order_cap_enforced();
    check_reservation_absorbed();
    check_risk_event();
    check_absent_accessors();
    check_live_accessors();
    check_command_spellings();
    check_callback_tail_layouts();
    check_recalculation_hook();
    check_excursion_hook();
    check_entry_bar_mask_declaration();
    check_request_sizing_tail();
    check_trail_best_seed_tail();
    check_scope_basis_tail();
    check_intrabar_and_policies();
    check_walk_still_sub_bars_bit();
    check_period_bits();
    check_exact_waypoint_bit();
    check_series_wait_for_close_bit();
    check_closing_prints_bit();
    check_feed_policies();
    check_cohort_roster();
    check_auxiliary_feed();
    check_fx_roll_margin_point();
    check_account_fx_at_bar_open_word();
    check_margin_call_row();
    check_subscription_delivery_words();
    check_working_arm_presence();
    check_spec_word_layout();
    check_fee_kind_word();
    check_close_execution_word();
    check_open_directions_word();
    check_report_policy_word();
    check_report_options_word();
    check_ten_digit_money_word();
    check_margin_call_cost_word();
    check_order_rules_word();
    check_margin_call_names();
    check_unknown_price_grid();
    check_price_grid_word();
    check_grid_rounding_word();
    check_calc_trigger_word();
    check_open_bar_view_word();
    check_readout_words();
    check_typed_setup_refusals();
    check_typed_configure_refusals();
    check_arm_relation_tail();
    check_batch_tail();
    check_sized_units_query();
    check_policy_hooks();
    check_decision_session_facts();
    check_decision_session_day_of_a_dated_bar();
    check_decision_session_day_of_a_masked_month();
    check_working_relation_tail();
    check_session_day_tail();
    check_px_native_attempt();
    return failures;
}
