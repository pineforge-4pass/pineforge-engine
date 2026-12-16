/* 1.16.0 native spec */
#include <pineforge/pineforge.h>

#include <stdio.h>

struct probe {
    pf_strategy_t host;
    uint64_t cohort, limit, stop;
    int bars;
};

#define REQUIRE(expr) do {                                                      \
    if (!(expr)) {                                                              \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);         \
        return 1;                                                               \
    }                                                                           \
} while (0)

static int on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    struct probe* p = user;
    double units;
    uint64_t lots;
    int count, i, seen_limit = 0, seen_stop = 0;
    (void)bar;
    (void)at;
    REQUIRE(strategy_native_position_v1(p->host, &units, NULL, &lots) == PF_NATIVE_OK);
    REQUIRE(units == 0 && lots == 0);
    if (p->bars == 0) {
        /* A named close binds to a roster, with one request per priced leg. */
        pf_native_request_v1 leg = {0};
        REQUIRE(strategy_native_working_len_v1(p->host) == 0);
        REQUIRE(strategy_native_cohort_open_v1(p->host, &p->cohort) == PF_NATIVE_OK);
        leg.struct_size = sizeof leg;
        leg.version = PF_NATIVE_API_VERSION;
        leg.intent = PF_NATIVE_INTENT_HOST_SIZED;
        leg.owner = PF_NATIVE_OWNER_BIND_COHORT;
        leg.cohort = p->cohort;
        leg.label = "";
        leg.group_kind = PF_NATIVE_GROUP_MEMBER;
        leg.group_effect = PF_NATIVE_GROUP_CANCEL;
        leg.group_id = 1;
        leg.group_cohort = 1;
        leg.trigger = PF_NATIVE_TRIGGER_LIMIT;
        leg.p1 = 105;
        REQUIRE(strategy_native_submit_v1(p->host, &leg, &p->limit, NULL) == PF_NATIVE_OK);
        leg.group_cohort = 2;
        leg.trigger = PF_NATIVE_TRIGGER_STOP;
        leg.p1 = 95;
        REQUIRE(strategy_native_submit_v1(p->host, &leg, &p->stop, NULL) == PF_NATIVE_OK);
        REQUIRE(p->limit && p->stop && p->limit != p->stop);
    }

    /* Inspect the book at submission and after both levels have been crossed. */
    count = strategy_native_working_len_v1(p->host);
    if (count != 2) {
        fprintf(stderr, "FAIL bar %d: working %d/2; legs NOT COMPARED\n", p->bars, count);
        return 1;
    }
    for (i = 0; i < count; ++i) {
        pf_native_working_v1 row = {0};
        row.struct_size = sizeof row;
        REQUIRE(strategy_native_working_get_v1(p->host, i, &row) == PF_NATIVE_OK);
        REQUIRE(row.label && row.label[0] == '\0');
        REQUIRE(row.owner == PF_NATIVE_OWNER_BIND_COHORT && row.owner_handle == p->cohort);
        REQUIRE(row.group_kind == PF_NATIVE_GROUP_MEMBER && row.group_id == 1);
        REQUIRE(row.remaining_kind == PF_NATIVE_REMAINING_NO_TARGET);
        seen_limit |= row.incarnation == p->limit && row.trigger == PF_NATIVE_TRIGGER_LIMIT && row.p1 == 105;
        seen_stop |= row.incarnation == p->stop && row.trigger == PF_NATIVE_TRIGGER_STOP && row.p1 == 95;
    }
    REQUIRE(seen_limit && seen_stop);
    ++p->bars;
    return 0;
}

int main(void) {
    const pf_bar_t bars[] = {{100, 100, 100, 100, 1, 0}, {100, 106, 94, 100, 1, 300000}};
    struct probe p = {0};
    const pf_native_callbacks_v1 callbacks = {
        .struct_size = sizeof callbacks, .version = PF_NATIVE_API_VERSION, .user = &p, .on_bar = on_bar
    };
    const pf_native_run_spec_v1 spec = {
        .struct_size = sizeof spec, .session_key = "empty-exit-id", .run_number = 1,
        .input_tf = "5", .script_tf = "5", .ticker = "MOCK", .tickerid = "TEST:MOCK",
        .type = "crypto", .currency = "USDT", .basecurrency = "ETH", .description = "",
        .volumetype = "", .timezone = "UTC", .session = "24x7", .chart_timezone = "",
        .initial_capital = 10000, .point_value = 1, .account_fx = 1, .price_tick = 0.01,
        .fee_kind = PF_NATIVE_FEE_PERCENT, .close_execution = PF_NATIVE_CLOSE_EXECUTION_NEXT_ELIGIBLE_POINT,
        .allowed_open_directions = PF_NATIVE_OPEN_DIRECTIONS_BOTH
    };
    int result;
    p.host = strategy_native_host_create_v1(&callbacks);
    REQUIRE(p.host);
    result = strategy_configure_native_v1(p.host, &spec);
    if (result == PF_NATIVE_OK) result = strategy_native_run_v1(p.host, bars, 2, NULL);
    strategy_native_host_free(p.host);
    if (result != PF_NATIVE_OK || p.bars != 2) {
        fprintf(stderr, "NOT COMPARED: native status %d/%d, completed bars %d/2\n",
                result, PF_NATIVE_OK, p.bars);
        return 1;
    }
    return 0;
}
