/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * memory_plan.h - public C ABI for the bytes a run needs, read before the run,
 * and for what happens when it finds no more, version 1.
 *
 * Declarations only. The runtime supplies the definition.
 *
 * Layout: natural C alignment, fixed-width scalars, no struct packing. The
 * caller fills struct_size and version of both structs; the reserved words of
 * the input are zero. Expected LP64 sizes are 72 (input) and 128 (plan).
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
    uint64_t store_bytes;               /* the total that is set, or the most that a run can use of one:
                                           the default sizes and 256 MiB for orders and lots */
    uint64_t fixed_bytes;               /* the run's own fixed work space, outside the stores */
    uint64_t feed_bytes;                /* copies of bars, times and columns that the engine keeps */
    uint64_t request_bytes;             /* the periods that each request place reads ahead */
    uint64_t position_bytes;            /* open lots and their exits, and one fill that closes them all */
    uint64_t order_bytes;               /* waiting orders. The tables of both count here up to 64 MiB, with half
                                           of what they have above 256 MiB, and never with more than 256 MiB.
                                           The rest is in live_file_bytes */
    uint64_t script_bytes;              /* the script's own values outside the stores */
    uint32_t open_places;               /* bit set: in one place this run can go above what is counted */
    uint32_t open_lots;                 /* the most lots that are open at one moment */
    uint64_t list_bytes;                /* the lists that the script keeps, each filled to its end */
    /* For each of the chart_bars of a run with calc_on_every_history_tick, else 0. No memory: */
    uint64_t chart_bar_text_bytes;      /* the longest text that one chart bar adds to the run's warnings */
    uint64_t chart_bar_row_bytes;       /* what the engine keeps in work files for it, its text included */
    /* The most that waiting orders, open lots, their exits and the fill that closes them all hold in
       work files at one moment, and what the names of one closed trade leave there beside its row:
       0 for short names that are written in the script. */
    uint64_t live_file_bytes, trade_name_bytes;
    /* What of a closed trade's row and names a run with a report sink gives back when it has published
       the row: 0 for a script that reads its closed trades. A run without a sink keeps them all. */
    uint32_t trade_returned_bytes;
    uint32_t reserved;
} pf_memory_plan_v1;
PF_API int strategy_memory_plan_v1(pf_strategy_t strategy, const pf_memory_plan_input_v1 *input, pf_memory_plan_v1 *plan);

/* When the private memory of this process is used up (its soft RLIMIT_DATA), its heap can go into files and
   the run goes on. 1 where that works with files in this directory, else 0. The only thread asks, before or
   behind the limit. "" names the folder where the work files usually lie. With NULL the answer is 0, and
   only the rest is read, each of it when its pointer is not NULL: what has gone to files so far, in bytes
   and in steps, and whether the limit of the next function is gone. */
PF_API int pf_heap_files_v1(const char *directory, uint64_t *moved_bytes, uint64_t *moves, int *lifted);
/* Right behind a soft RLIMIT_DATA that the program has set for itself: the former one. When nothing can go
   to files, and not for a full disk, it comes back, once, and the program goes on without its own. Behind a
   run the program takes its limit back by itself: next to no room is made there for code that asks malloc. */
PF_API void pf_heap_files_own_limit_v1(uint64_t former);

#ifdef __cplusplus
}
#endif

#endif /* PINEFORGE_MEMORY_PLAN_H */
