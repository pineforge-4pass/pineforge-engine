/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * bar_csv.h - public C ABI for bars out of CSV text, version 1.
 *
 * Declarations only. The runtime supplies the definition.
 *
 * The caller reads the file in pieces and its header row. This function turns the rows behind
 * the header into bars. It opens no file, keeps no memory, needs no strategy and refuses no row:
 * in front of a row that it doesn't know it stops, and the caller reads that row by its own rules.
 *
 * It knows a row whose numbers are decimal numbers (digits, a sign, a point, an exponent) or "nan"
 * and whose times are whole numbers, each with or without quotes around it. Columns that nobody
 * asked for can hold any printable ASCII text without a quote in it. A line ends with a line feed,
 * a carriage return or both. A number becomes the double nearest to its text.
 *
 * Layout: natural C alignment, fixed-width scalars, no struct packing. The caller fills
 * struct_size and version. Expected LP64 size is 120.
 */

#ifndef PINEFORGE_BAR_CSV_H
#define PINEFORGE_BAR_CSV_H

#include <stdint.h>

#include <pineforge/pineforge.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The columns in pf_bar_csv_v1::column. */
#define PF_BAR_CSV_OPEN 0
#define PF_BAR_CSV_HIGH 1
#define PF_BAR_CSV_LOW 2
#define PF_BAR_CSV_CLOSE 3
#define PF_BAR_CSV_VOLUME 4
#define PF_BAR_CSV_TIMESTAMP 5
#define PF_BAR_CSV_TIME_CLOSE 6
#define PF_BAR_CSV_COLUMNS 7

/* What pf_bar_csv_read_v1 returns. */
#define PF_BAR_CSV_READ 0           /* every whole row of the text is read; what is left is the start of one */
#define PF_BAR_CSV_UNKNOWN_ROW 1    /* the next row is one for the caller's own rules */
#define PF_BAR_CSV_NO_ROOM 2        /* there is another row, but no room for it */
#define PF_BAR_CSV_INVALID (-1)     /* the arguments make no sense; nothing is read */

typedef struct pf_bar_csv_v1 {
    uint32_t struct_size, version;           /* sizeof, 1 */
    const char *text;                        /* starts with a row */
    uint64_t text_size;
    int32_t text_ends;                       /* 1: the file ends here, so the last row needs no line end */
    int32_t column[PF_BAR_CSV_COLUMNS];      /* its place in a row, from 0; -1: the file has none. Only the
                                                volume, which is NaN then, and the close time may be missing */
    pf_bar_t *bars;                          /* where the next bar goes */
    int64_t *time_close;                     /* where its close time goes, with that column only */
    uint64_t room;                           /* how many bars fit */
    /* Results: */
    uint64_t rows;                           /* bars read */
    uint64_t lines;                          /* lines gone through, blank ones too */
    uint64_t text_used;                      /* bytes gone through */
    int64_t first_time, last_time;           /* the smallest and the largest timestamp of these bars */
} pf_bar_csv_v1;

PF_API int pf_bar_csv_read_v1(pf_bar_csv_v1 *piece);

#ifdef __cplusplus
}
#endif

#endif /* PINEFORGE_BAR_CSV_H */
