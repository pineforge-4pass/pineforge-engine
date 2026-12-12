/* Exercise the public declaration with a C compiler and a source host. */
#include <pineforge/pineforge.h>

#include <stdio.h>
#include <string.h>

int check_aux_security_feed_slots(pf_strategy_t host) {
#ifndef PINEFORGE_HAS_AUX_SECURITY_FEED_AT_V1
    (void)host;
    fprintf(stderr, "FAIL: strategy_set_aux_security_feed_at is unavailable\n");
    return 1;
#else
    const pf_bar_t bar = {8, 9, 7, 8, 1, 900000};
#define REQUIRE(expr) do {                                                    \
    if (!(expr)) {                                                            \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);               \
        return 1;                                                             \
    }                                                                         \
} while (0)
    /* Derived, not measured: no TradingView recording pins these results.
     * They follow from the slot rule declared with
     * strategy_set_aux_security_feed_at in pineforge.h: slot 0 is the
     * auxiliary feed, a slot needs its predecessor, each feed is strictly
     * finer than the one before and divides its period, and clearing a
     * slot clears every finer slot. */
    REQUIRE(strategy_set_aux_security_feed(host, &bar, 1, "1") == 0);
    REQUIRE(strategy_set_aux_security_feed_at(host, 2, &bar, 1, "5S") == -1);
    REQUIRE(strcmp(strategy_get_last_error_code(host), "security_feed_refused") == 0);
    REQUIRE(strcmp(strategy_get_last_error_args(host), "{\"reason\":\"aux_feed_shape\"}") == 0);
    REQUIRE(strategy_set_aux_security_feed_at(host, 1, &bar, 1, "15S") == 0);
    REQUIRE(strategy_set_aux_security_feed_at(host, 2, &bar, 1, "5S") == 0);
    REQUIRE(strategy_set_aux_security_feed_at(host, 3, &bar, 1, "1S") == 0);
    REQUIRE(strategy_set_aux_security_feed_at(host, 2, NULL, 0, NULL) == 0);
    REQUIRE(strategy_set_aux_security_feed_at(host, 3, &bar, 1, "1S") == -1);
    REQUIRE(strategy_set_aux_security_feed_at(host, 2, &bar, 1, "5S") == 0);
    REQUIRE(strategy_set_aux_security_finer_feed(host, NULL, 0, NULL) == 0);
    REQUIRE(strategy_set_aux_security_feed_at(host, 2, &bar, 1, "5S") == -1);
    REQUIRE(strategy_set_aux_security_feed_at(host, 0, &bar, 1, "1") == -1);
    REQUIRE(strategy_set_aux_security_feed_at(host, 1, NULL, 1, "15S") == -1);
    REQUIRE(strcmp(strategy_get_last_error_code(host), "security_feed_refused") == 0);
    REQUIRE(strategy_set_aux_security_finer_feed(host, &bar, 1, "15S") == 0);
    REQUIRE(strategy_set_aux_security_feed(host, NULL, 0, NULL) == 0);
    REQUIRE(strategy_set_aux_security_feed(host, &bar, 1, "1") == 0);
    REQUIRE(strategy_set_aux_security_feed_at(host, 2, &bar, 1, "5S") == -1);
#undef REQUIRE
    return 0;
#endif
}
