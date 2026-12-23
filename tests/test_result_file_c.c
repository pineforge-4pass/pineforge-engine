/* SPDX-License-Identifier: Apache-2.0
 *
 * The reader in C of a run's result file, used from C99. It prints what the reader gives from a file as one line of
 * JSON: a double by the digits of its pattern, a text by those of its bytes, so that nothing is lost on the way.
 * test_result_file_readers.py compares the line with the reader in Python. */
#include <pineforge/result_file.h>

#include <inttypes.h>
#include <stdio.h>

#if !defined(__STDC_VERSION__) || __STDC_VERSION__ != 199901L
#error "this half of the test shows that the header is C99"
#endif

void print_result_file(const void* data, size_t size);

static void print_bytes(pf_result_text_t text)
{
    static const char digits[] = "0123456789abcdef";
    size_t            i;
    if (text.data == NULL) {
        printf("null");
        return;
    }
    putchar('"');
    for (i = 0; i < text.size; ++i) {
        putchar(digits[(uint8_t)text.data[i] >> 4]);
        putchar(digits[(uint8_t)text.data[i] & 15]);
    }
    putchar('"');
}

/* A text of the head still has its escapes, so it is JSON again between two quotation marks. */
static void print_word(pf_result_text_t text, int32_t suffix)
{
    if (text.data == NULL) {
        printf("null");
        return;
    }
    putchar('"');
    fwrite(text.data, 1, text.size, stdout);
    if (suffix >= 0) printf("%" PRId32, suffix);
    putchar('"');
}

static void print_values(const pf_result_file_t* file, const pf_result_block_t* block, const pf_result_column_t* column)
{
    static int64_t          whole[PF_RESULT_MOST_ROWS];
    static uint64_t         others[PF_RESULT_MOST_ROWS];
    static double           doubles[PF_RESULT_MOST_ROWS];
    static pf_result_text_t texts[PF_RESULT_MOST_ROWS + 1];
    static uint32_t         numbers[PF_RESULT_MOST_ROWS];
    uint64_t                row, pattern;
    int                     given;

    switch (column->type) {
        case PF_RESULT_I64: given = pf_result_read_i64(file, block, column, whole); break;
        case PF_RESULT_F64: given = pf_result_read_f64(file, block, column, doubles); break;
        case PF_RESULT_STR: given = pf_result_read_text(file, block, column, texts, numbers); break;
        default: given = pf_result_read_u64(file, block, column, others); break;
    }
    if (!given) {
        printf("null");
        return;
    }
    putchar('[');
    for (row = 0; row < block->rows; ++row) {
        if (row > 0) putchar(',');
        switch (column->type) {
            case PF_RESULT_I64:
                if (column->optional && whole[row] == INT64_MIN)
                    printf("null");
                else
                    printf("%" PRId64, whole[row]);
                break;
            case PF_RESULT_U64: printf("%" PRIu64, others[row]); break;
            case PF_RESULT_HEX64: printf("\"%016" PRIx64 "\"", others[row]); break;
            case PF_RESULT_BOOL: printf("%s", others[row] != 0 ? "true" : "false"); break;
            case PF_RESULT_F64:
                memcpy(&pattern, &doubles[row], sizeof pattern);
                if (pattern == UINT64_C(0x7FF8000000000000))
                    printf("null");
                else
                    printf("\"%016" PRIx64 "\"", pattern);
                break;
            default: print_bytes(texts[numbers[row]]); break;
        }
    }
    putchar(']');
}

static void print_table(const pf_result_file_t* file, const pf_result_table_t* table)
{
    static const char* const types[7] = {"", "i64", "u64", "hex64", "bool", "f64", "str"};
    pf_result_block_t        block;
    pf_result_column_t       column;
    uint32_t                 number;
    int                      more = 0;

    printf("[\"%s\",%" PRIu64 ",[", table->name, table->rows);
    for (number = 0; pf_result_get_column(file, table->name, number, &column); ++number) {
        printf("%s[", number > 0 ? "," : "");
        print_word(column.name, column.suffix);
        printf(",\"%s%s\",", types[column.type], column.optional ? "?" : "");
        print_word(column.unit, -1);
        putchar(']');
    }
    printf("],[");
    memset(&block, 0, sizeof block);
    for (; pf_result_next_rows(file, table->name, &block); more = 1) {
        printf("%s[", more ? "," : "");
        for (number = 0; pf_result_get_column(file, table->name, number, &column); ++number) {
            if (number > 0) putchar(',');
            print_values(file, &block, &column);
        }
        putchar(']');
    }
    printf("]]");
}

void print_result_file(const void* data, size_t size)
{
    static pf_result_file_t file;
    pf_result_block_t       block;
    pf_result_fault_t       fault;
    uint32_t                table;
    int                     more = 0;

    printf("{\"blocks\":[");
    memset(&block, 0, sizeof block);
    for (; pf_result_next_block(data, size, &block, &fault); more = 1)
        printf("%s[%" PRIu64 ",\"%s\",\"%s\",%u,%u,%" PRIu32 ",%" PRIu64 ",%" PRIu64 "]", more ? "," : "", block.at,
               block.name, block.kind, (unsigned)block.version, (unsigned)block.flags, block.head, block.length, block.rows);
    printf("],\"walked\":[\"%s\",%" PRIu64 "]", pf_result_fault_name(fault.number), fault.at);

    pf_result_open(&file, data, size);
    printf(",\"opened\":[\"%s\",%" PRIu64 ",%" PRIu64 "]", pf_result_fault_name(file.fault.number), file.fault.at,
           (uint64_t)file.readable);
    pf_result_open_cut(&file, data, size);
    printf(",\"fault\":[\"%s\",%" PRIu64 "]", pf_result_fault_name(file.fault.number), file.fault.at);

    printf(",\"engine\":");
    print_word(file.engine, -1);
    printf(",\"run_id\":");
    print_word(file.run_id, -1);
    printf(",\"origin\":");
    print_bytes(file.origin);
    printf(",\"report\":");
    print_bytes(file.report);
    printf(",\"sha256\":\"%s\",\"tables\":[", file.sha256);
    more = 0;
    for (table = 0; table < file.tables; ++table) {
        if (!file.table[table].known) continue;
        if (more) putchar(',');
        print_table(&file, &file.table[table]);
        more = 1;
    }
    printf("]}\n");
}
