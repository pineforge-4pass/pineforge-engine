/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * memory_plan.h - public C ABI for the memory one run needs, counted before
 * the run starts, version 1.
 *
 * Declarations only. The runtime supplies the definition.
 *
 * Layout: natural C alignment, fixed-width scalars, no struct packing. Each
 * struct_size must equal sizeof its declaration, and each version must be 1.
 */

#ifndef PINEFORGE_MEMORY_PLAN_H
#define PINEFORGE_MEMORY_PLAN_H

#include <stdint.h>

#include <pineforge/pineforge.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pf_memory_plan_input_v1 {
    uint32_t struct_size, version;      /* sizeof, 1 */
    int64_t chart_bars;                 /* rows that run_backtest_full gets */
    const char *input_tf, *script_tf;   /* as given to run_backtest_full */
    int32_t bar_magnifier, magnifier_samples;
    uint64_t reserved[4];               /* zero */
} pf_memory_plan_input_v1;
typedef struct pf_memory_plan_v1 {
    uint32_t struct_size, version;      /* sizeof, 1 */
    uint64_t store_minimum_bytes;       /* smallest total for the stores of this run */
    uint64_t store_bytes;               /* the total that is set, or the sum of the default sizes */
    uint64_t fixed_bytes;               /* the run's own fixed work space, outside the stores */
    uint64_t feed_bytes;                /* copies of bars, times and columns that the engine keeps */
    uint64_t request_bytes;             /* per request place and requested period */
    uint64_t position_bytes;            /* open lots and their exits, and one fill that closes them all */
    uint64_t order_bytes;               /* waiting orders */
    uint64_t script_bytes;              /* the script's own values outside the stores */
    uint32_t open_places;               /* bit set: this run can reach a place without an upper number */
    uint32_t reserved0;
    uint64_t reserved[6];
} pf_memory_plan_v1;
PF_API int strategy_memory_plan_v1(pf_strategy_t strategy, const pf_memory_plan_input_v1 *input, pf_memory_plan_v1 *plan);

#ifdef __cplusplus
}
#endif

#endif /* PINEFORGE_MEMORY_PLAN_H */
