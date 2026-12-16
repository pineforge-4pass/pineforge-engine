// SPDX-License-Identifier: Apache-2.0
#include <pineforge/pineforge.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    pf_bar_t bars[] = {
        {100, 101, 99, 100, 1000, 1743379200000LL},
        {100, 101, 99, 100, 1000, 1743380100000LL}
    };
    pf_strategy_t s = strategy_create(NULL);
    if (!s) return 1;
    strategy_set_syminfo_mintick(s, 0.01);
    strategy_set_input(s, "Trail points", "inf");
    pf_report_t report = {0};
    run_backtest(s, bars, 2, &report);
    const int status = strategy_last_run_status(s);
    const char* error = strategy_get_last_error(s);
    const char* code = strategy_get_last_error_code(s);
    const double position = strategy_position_size(s);
    int failed = 1;
    if (status || *error || *code || position != 1) {
        fprintf(stderr, "NOT COMPARED: status %d/0, error '%s'/'', code '%s'/'', position %g/1\n",
                status, error, code, position);
    } else {
        const int count = strategy_pending_orders_len(s);
        pf_pending_order_v1_t row = {0};
        // 1.16.0 native spec (pineforge.h strategy_pending_orders_len); no TradingView reading possible.
        if (count != 1)
            fprintf(stderr, "FAIL pending_orders_len=%d, expected 1\n", count);
        else if (strategy_pending_order_get(s, 0, &row, sizeof row) != 0
                 || strcmp(row.id, "X") || strcmp(row.from_entry, "L") || row.qty != 1
                 || !isnan(row.stop_price) || !isnan(row.limit_price))
            fprintf(stderr, "FAIL expected the unpriced exit X for L\n");
        else
            failed = 0;
    }
    report_free(&report);
    strategy_free(s);
    return failed;
}
