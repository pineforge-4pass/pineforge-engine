/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * result_file.h - read the small binary file that a run can leave, in C99 or in
 * C++17.
 *
 * All of it is in this header: it needs no library and no other header of the
 * engine, and it takes no memory of its own. The file has to lie in memory, read
 * or mapped by the caller, and must not change while it is used. No byte outside
 * of it is read, whatever stands in it.
 *
 *     static double      values[PF_RESULT_MOST_ROWS];
 *     pf_result_file_t   file;
 *     pf_result_column_t pnl;
 *     pf_result_block_t  block = {0};
 *
 *     if (pf_result_open(&file, data, size) != PF_RESULT_OK) {
 *         fprintf(stderr, "byte %llu: %s\n",
 *                 (unsigned long long)file.fault.at, file.fault.what);
 *         return 1;
 *     }
 *     if (pf_result_find_column(&file, "trades", "pnl", &pnl))
 *         while (pf_result_next_rows(&file, "trades", &block))
 *             if (pf_result_read_f64(&file, &block, &pnl, values))
 *                 use(values, block.rows);
 *
 * pf_result_open checks the whole file first and gives nothing from one that isn't
 * whole. docs/pages/result-file.md describes the format.
 */

#ifndef PINEFORGE_RESULT_FILE_H
#define PINEFORGE_RESULT_FILE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __FAST_MATH__
#error "pineforge/result_file.h gives back every bit of a double, which -ffast-math doesn't allow"
#endif

/** Bounds of the format, for arrays of a fixed size. */
enum {
    PF_RESULT_MOST_ROWS   = 65536, /**< Rows in one block. */
    PF_RESULT_MOST_TABLES = 64     /**< Tables in one file. */
};

/** What is wrong with a file. */
enum {
    PF_RESULT_OK      = 0,  /**< Nothing. */
    PF_RESULT_CUT     = 1,  /**< The file ends too early. */
    PF_RESULT_BEHIND  = 2,  /**< Something stands behind its last block. */
    PF_RESULT_FRAME   = 3,  /**< The first bytes of a block, or a length. */
    PF_RESULT_VERSION = 4,  /**< A block of a later version than this one. */
    PF_RESULT_HEAD    = 5,  /**< The first block, which says what is in the file. */
    PF_RESULT_TABLE   = 6,  /**< Rows that don't fit the tables of the head. */
    PF_RESULT_COLUMN  = 7,  /**< The values of a column. */
    PF_RESULT_REPORT  = 8,  /**< The printed report. */
    PF_RESULT_END     = 9,  /**< The counts of an end. */
    PF_RESULT_SUM     = 10  /**< A check sum. */
};

/** What a column holds, and which function reads it. */
enum {
    PF_RESULT_I64   = 1, /**< pf_result_read_i64; INT64_MIN is a missing value. */
    PF_RESULT_U64   = 2, /**< pf_result_read_u64. */
    PF_RESULT_HEX64 = 3, /**< pf_result_read_u64; shown with 16 hexadecimal digits. */
    PF_RESULT_BOOL  = 4, /**< pf_result_read_u64; 0 or 1. */
    PF_RESULT_F64   = 5, /**< pf_result_read_f64; NaN is a missing value. */
    PF_RESULT_STR   = 6  /**< pf_result_read_text. */
};

/** A fault: its number, the byte of the file where it is, and a sentence. */
typedef struct pf_result_fault {
    int32_t     number;
    uint64_t    at;
    const char* what;
} pf_result_fault_t;

/** A text that stands in the file. No zero byte ends it. A missing one has no data. */
typedef struct pf_result_text {
    const char* data;
    size_t      size;
} pf_result_text_t;

/** One block of a file: where it begins and what its first bytes say. */
typedef struct pf_result_block {
    uint64_t at;
    uint64_t length;  /**< The next block begins behind so many bytes. */
    uint64_t rows;
    uint32_t head;    /**< Bytes in front of its content. */
    uint16_t version;
    uint16_t flags;
    char     name[9]; /**< PFRESULT, or PFHWARM and PFHSTATE in a study file. */
    char     kind[9]; /**< Such as trades; empty in a study file. */
} pf_result_block_t;

/** One table that the head of the file names. */
typedef struct pf_result_table {
    char     name[9];
    int32_t  known;   /**< 0 for a table of a later version, whose rows can't be read. */
    uint32_t columns;
    uint64_t rows;
    uint64_t at;      /**< Where the head lists its columns. */
} pf_result_table_t;

/** One column of a table. The names stand here as the head writes them; pf_result_copy_text takes the escapes out. */
typedef struct pf_result_column {
    int32_t          type;     /**< PF_RESULT_I64 and so on. */
    int32_t          optional; /**< 1 if a value can be missing. */
    uint32_t         table;    /**< The place of its table in the file. */
    uint32_t         number;   /**< Its place in the table. */
    pf_result_text_t name;
    int32_t          suffix;   /**< Stands behind the name, as in v0, v1 and v2. Negative without one. */
    pf_result_text_t unit;
} pf_result_column_t;

/** A file that pf_result_open has checked. */
typedef struct pf_result_file {
    const uint8_t*    data;
    size_t            readable; /**< The blocks up to this byte can be read. */
    pf_result_fault_t fault;
    pf_result_text_t  head;     /**< The whole first block, a JSON text. */
    pf_result_text_t  engine;   /**< As the head writes it, like the names of columns. */
    pf_result_text_t  run_id;   /**< As the head writes it. */
    pf_result_text_t  origin;   /**< A JSON text. */
    pf_result_text_t  report;   /**< The printed report, a JSON text. Without one it has no data. */
    char              sha256[65]; /**< The check sum of the first end, which the printed report names. */
    uint32_t          tables;
    pf_result_table_t table[PF_RESULT_MOST_TABLES];
} pf_result_file_t;

/** @cond */
/* Whatever is called pf_rf_ is for this header alone. */

#define PF_RF_LEVELS 512 /* lists and objects in each other in a JSON text */
#define PF_RF_GROUP 128
#define PF_RF_MISSING UINT64_C(0x7FF8000000000000)
#define PF_RF_EXACT (UINT64_C(1) << 53) /* a double holds every whole number below it */

/* Gives 0, so that a check can end with it. */
static inline int pf_rf_fault(pf_result_fault_t* fault, int32_t number, uint64_t at, const char* what)
{
    fault->number = number;
    fault->at = at;
    fault->what = what;
    return 0;
}

static inline uint32_t pf_rf_u32(const uint8_t* bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static inline uint64_t pf_rf_u64(const uint8_t* bytes)
{
    return (uint64_t)pf_rf_u32(bytes) | (uint64_t)pf_rf_u32(bytes + 4) << 32;
}

static inline double pf_rf_double(uint64_t pattern)
{
    double value;
    memcpy(&value, &pattern, sizeof value);
    return value;
}

static inline uint64_t pf_rf_pattern(double value)
{
    uint64_t pattern;
    memcpy(&pattern, &value, sizeof pattern);
    return pattern;
}

static inline int pf_rf_finite(uint64_t pattern)
{
    return ((pattern >> 52) & 0x7FF) != 0x7FF;
}

/* ---- the check sum ---- */

static inline uint32_t pf_rf_turn(uint32_t word, uint32_t places)
{
    return (word >> places) | (word << (32 - places));
}

static inline void pf_rf_sha256_part(uint32_t state[8], const uint8_t* bytes)
{
    static const uint32_t constants[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t words[64];
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    uint32_t i;

    for (i = 0; i < 16; ++i) {
        const uint8_t* const four = bytes + 4 * (size_t)i;
        words[i] = (uint32_t)four[0] << 24 | (uint32_t)four[1] << 16 | (uint32_t)four[2] << 8 | (uint32_t)four[3];
    }
    for (; i < 64; ++i) {
        const uint32_t x = words[i - 15], y = words[i - 2];
        words[i] = words[i - 16] + (pf_rf_turn(x, 7) ^ pf_rf_turn(x, 18) ^ (x >> 3)) + words[i - 7]
                   + (pf_rf_turn(y, 17) ^ pf_rf_turn(y, 19) ^ (y >> 10));
    }
    for (i = 0; i < 64; ++i) {
        const uint32_t one = h + (pf_rf_turn(e, 6) ^ pf_rf_turn(e, 11) ^ pf_rf_turn(e, 25)) + ((e & f) ^ (~e & g))
                             + constants[i] + words[i];
        const uint32_t two = (pf_rf_turn(a, 2) ^ pf_rf_turn(a, 13) ^ pf_rf_turn(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g;
        g = f;
        f = e;
        e = d + one;
        d = c;
        c = b;
        b = a;
        a = one + two;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

static inline void pf_rf_sha256(const uint8_t* bytes, size_t size, uint8_t out[32])
{
    uint32_t state[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint8_t  last[128];
    const uint64_t bits = (uint64_t)size * 8;
    size_t   left = size, end, i;

    for (; left >= 64; left -= 64, bytes += 64) pf_rf_sha256_part(state, bytes);
    memset(last, 0, sizeof last);
    if (left > 0) memcpy(last, bytes, left);
    last[left] = 0x80;
    end = left < 56 ? 64 : 128;
    for (i = 0; i < 8; ++i) last[end - 1 - i] = (uint8_t)(bits >> (8 * i));
    for (i = 0; i < end; i += 64) pf_rf_sha256_part(state, last + i);
    for (i = 0; i < 32; ++i) out[i] = (uint8_t)(state[i / 4] >> (24 - 8 * (i % 4)));
}

/* ---- texts and JSON ---- */

/* Where the first character begins that isn't UTF-8, or the size. */
static inline size_t pf_rf_utf8(const uint8_t* text, size_t size)
{
    size_t at = 0;
    while (at < size) {
        const uint8_t first = text[at];
        uint8_t       low = 0x80, high = 0xBF; /* what the second byte can be */
        size_t        more, i;
        if (first < 0x80) {
            ++at;
            continue;
        }
        if (first >= 0xC2 && first <= 0xDF) {
            more = 1;
        } else if (first >= 0xE0 && first <= 0xEF) {
            more = 2;
            if (first == 0xE0) low = 0xA0;
            if (first == 0xED) high = 0x9F;
        } else if (first >= 0xF0 && first <= 0xF4) {
            more = 3;
            if (first == 0xF0) low = 0x90;
            if (first == 0xF4) high = 0x8F;
        } else {
            return at;
        }
        if (size - at <= more || text[at + 1] < low || text[at + 1] > high) return at;
        for (i = 2; i <= more; ++i)
            if (text[at + i] < 0x80 || text[at + i] > 0xBF) return at;
        at += more + 1;
    }
    return size;
}

static inline size_t pf_rf_blank(const uint8_t* text, size_t end, size_t at)
{
    while (at < end && (text[at] == ' ' || text[at] == '\t' || text[at] == '\n' || text[at] == '\r')) ++at;
    return at;
}

static inline size_t pf_rf_digits(const uint8_t* text, size_t end, size_t at)
{
    while (at < end && text[at] >= '0' && text[at] <= '9') ++at;
    return at;
}

/* The value of a hexadecimal digit, 16 for every other letter. */
static inline uint32_t pf_rf_hex(uint8_t letter)
{
    if (letter >= '0' && letter <= '9') return (uint32_t)(letter - '0');
    if (letter >= 'a' && letter <= 'f') return (uint32_t)(letter - 'a' + 10);
    if (letter >= 'A' && letter <= 'F') return (uint32_t)(letter - 'A' + 10);
    return 16;
}

/* The next functions go over a part of a JSON text that ends at `end`. They give 1 and leave *at behind the part, or
 * they give 0 and leave *at where it is wrong. */

static inline int pf_rf_string(const uint8_t* text, size_t end, size_t* at)
{
    size_t i = *at;
    if (i < end && text[i] == '"') {
        for (++i; i < end && text[i] >= 0x20; ++i) {
            if (text[i] == '"') {
                *at = i + 1;
                return 1;
            }
            if (text[i] != '\\') continue;
            ++i;
            if (i < end && text[i] == 'u') {
                const size_t last = i + 4;
                while (i < last && i + 1 < end && pf_rf_hex(text[i + 1]) < 16) ++i;
                if (i < last) break;
            } else if (i == end || memchr("\"\\/bfnrt", text[i], 8) == NULL) {
                break;
            }
        }
    }
    *at = i;
    return 0;
}

static inline int pf_rf_number(const uint8_t* text, size_t end, size_t* at)
{
    size_t first = *at < end && text[*at] == '-' ? *at + 1 : *at;
    size_t i = pf_rf_digits(text, end, first);
    int    right = i > first && (i == first + 1 || text[first] != '0');
    if (right && i < end && text[i] == '.') {
        first = i + 1;
        i = pf_rf_digits(text, end, first);
        right = i > first;
    }
    if (right && i < end && (text[i] == 'e' || text[i] == 'E')) {
        first = i + 1;
        if (first < end && (text[first] == '+' || text[first] == '-')) ++first;
        i = pf_rf_digits(text, end, first);
        right = i > first;
    }
    *at = i;
    return right;
}

static inline int pf_rf_word(const uint8_t* text, size_t end, size_t* at, const char* word)
{
    const size_t size = strlen(word);
    if (end - *at < size || memcmp(text + *at, word, size) != 0) return 0;
    *at += size;
    return 1;
}

/* The name of a member of an object, and the colon behind it. */
static inline int pf_rf_key(const uint8_t* text, size_t end, size_t* at)
{
    *at = pf_rf_blank(text, end, *at);
    if (!pf_rf_string(text, end, at)) return 0;
    *at = pf_rf_blank(text, end, *at);
    if (*at == end || text[*at] != ':') return 0;
    ++*at;
    return 1;
}

/* One value, and the blanks on both sides of it. */
static inline int pf_rf_value(const uint8_t* text, size_t end, size_t* at)
{
    uint32_t objects[PF_RF_LEVELS / 32]; /* a bit for each level: an object, not a list */
    uint32_t level = 0;
    memset(objects, 0, sizeof objects);
    for (;;) {
        int object;
        *at = pf_rf_blank(text, end, *at);
        if (*at < end && (text[*at] == '{' || text[*at] == '[')) {
            const uint32_t bit = (uint32_t)1 << (level % 32);
            if (level == PF_RF_LEVELS) return 0;
            object = text[*at] == '{';
            objects[level / 32] = object ? (objects[level / 32] | bit) : (objects[level / 32] & ~bit);
            ++level;
            *at = pf_rf_blank(text, end, *at + 1);
            if (*at < end && text[*at] != (object ? '}' : ']')) {
                if (object && !pf_rf_key(text, end, at)) return 0;
                continue;
            }
        } else if (*at < end && text[*at] == '"') {
            if (!pf_rf_string(text, end, at)) return 0;
        } else if (!pf_rf_word(text, end, at, "true") && !pf_rf_word(text, end, at, "false")
                   && !pf_rf_word(text, end, at, "null") && !pf_rf_number(text, end, at)) {
            return 0;
        }
        for (;;) { /* up, as long as the list or the object of this value ends here */
            *at = pf_rf_blank(text, end, *at);
            if (level == 0) return 1;
            if (*at == end) return 0;
            object = (int)((objects[(level - 1) / 32] >> ((level - 1) % 32)) & 1);
            if (text[*at] != (object ? '}' : ']')) break;
            --level;
            ++*at;
        }
        if (text[*at] != ',') return 0;
        ++*at;
        if (object && !pf_rf_key(text, end, at)) return 0;
    }
}

/* The letters between the quotation marks of the string that begins at `at`. Without a string it has no data. */
static inline pf_result_text_t pf_rf_quoted(const uint8_t* text, size_t end, size_t at)
{
    pf_result_text_t out = {NULL, 0};
    size_t           behind = at;
    if (pf_rf_string(text, end, &behind)) {
        out.data = (const char*)text + at + 1;
        out.size = behind - at - 2;
    }
    return out;
}

/* The members of a list or of an object, one after the other. The text has been checked before. */
typedef struct pf_rf_list {
    const uint8_t*   text;
    size_t           end, at;
    int              object;
    pf_result_text_t key;   /* the name of the member, in an object */
    size_t           value; /* where its value begins */
} pf_rf_list_t;

static inline int pf_rf_open_list(const uint8_t* text, size_t end, size_t at, pf_rf_list_t* list)
{
    memset(list, 0, sizeof *list);
    if (at >= end || (text[at] != '{' && text[at] != '[')) return 0;
    list->text = text;
    list->end = end;
    list->at = at + 1;
    list->object = text[at] == '{';
    return 1;
}

static inline int pf_rf_next_member(pf_rf_list_t* list)
{
    size_t at = pf_rf_blank(list->text, list->end, list->at);
    if (at < list->end && list->text[at] == ',') at = pf_rf_blank(list->text, list->end, at + 1);
    if (at >= list->end || list->text[at] == '}' || list->text[at] == ']') return 0;
    if (list->object) {
        list->key = pf_rf_quoted(list->text, list->end, at);
        if (!pf_rf_key(list->text, list->end, &at)) return 0;
        at = pf_rf_blank(list->text, list->end, at);
    }
    list->value = at;
    list->at = at;
    return pf_rf_value(list->text, list->end, &list->at);
}

static inline uint32_t pf_rf_four(pf_result_text_t text, size_t* at)
{
    uint32_t value = 0, i;
    for (i = 0; i < 4 && *at < text.size; ++i, ++*at)
        value = (value << 4) | (pf_rf_hex((uint8_t)text.data[*at]) & 15);
    return value;
}

/* The next character of a text of the head, its escapes taken out, as UTF-8. Gives its bytes, 0 at the end. */
static inline size_t pf_rf_char(pf_result_text_t text, size_t* at, char out[4])
{
    uint32_t letter;
    if (*at >= text.size) return 0;
    out[0] = text.data[(*at)++];
    if (out[0] != '\\' || *at >= text.size) {
        size_t size = 1;
        while (size < 4 && *at < text.size && ((uint8_t)text.data[*at] & 0xC0) == 0x80) out[size++] = text.data[(*at)++];
        return size;
    }
    out[0] = text.data[(*at)++];
    switch (out[0]) {
        case 'b': out[0] = '\b'; return 1;
        case 'f': out[0] = '\f'; return 1;
        case 'n': out[0] = '\n'; return 1;
        case 'r': out[0] = '\r'; return 1;
        case 't': out[0] = '\t'; return 1;
        case 'u': break;
        default: return 1;
    }
    letter = pf_rf_four(text, at);
    if (letter >= 0xD800 && letter < 0xDC00 && text.size - *at >= 6 && text.data[*at] == '\\'
        && text.data[*at + 1] == 'u') { /* two escapes for one character */
        size_t         behind = *at + 2;
        const uint32_t second = pf_rf_four(text, &behind);
        if (second >= 0xDC00 && second < 0xE000) {
            letter = 0x10000 + ((letter - 0xD800) << 10) + (second - 0xDC00);
            *at = behind;
        }
    }
    if (letter >= 0xD800 && letter < 0xE000) letter = 0xFFFD; /* half a character: the sign for an unknown one */
    if (letter < 0x80) {
        out[0] = (char)letter;
        return 1;
    }
    if (letter < 0x800) {
        out[0] = (char)(0xC0 | (letter >> 6));
        out[1] = (char)(0x80 | (letter & 0x3F));
        return 2;
    }
    if (letter < 0x10000) {
        out[0] = (char)(0xE0 | (letter >> 12));
        out[1] = (char)(0x80 | ((letter >> 6) & 0x3F));
        out[2] = (char)(0x80 | (letter & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (letter >> 18));
    out[1] = (char)(0x80 | ((letter >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((letter >> 6) & 0x3F));
    out[3] = (char)(0x80 | (letter & 0x3F));
    return 4;
}

/* What stands in `word` behind this text of the head. NULL if `word` doesn't begin with the text. */
static inline const char* pf_rf_behind(pf_result_text_t text, const char* word)
{
    char   letter[4];
    size_t at = 0, size;
    while ((size = pf_rf_char(text, &at, letter)) > 0) {
        if (letter[0] == '\0' || strncmp(word, letter, size) != 0) return NULL;
        word += size;
    }
    return word;
}

static inline int pf_rf_same(pf_result_text_t text, const char* word)
{
    const char* const rest = pf_rf_behind(text, word);
    return rest != NULL && *rest == '\0';
}

/* ---- the columns that the head names ---- */

/* A whole number from 0 to 65,536 in the JSON. */
static inline int pf_rf_count(const uint8_t* text, size_t end, size_t at, uint32_t* out)
{
    const int    minus = at < end && text[at] == '-';
    const size_t first = minus ? at + 1 : at;
    uint32_t     value = 0;
    for (at = first; at < end && text[at] >= '0' && text[at] <= '9'; ++at) {
        value = 10 * value + (uint32_t)(text[at] - '0');
        if (value > 65536) return 0;
    }
    *out = value;
    return at > first && !(minus && value > 0) && (at == end || (text[at] != '.' && text[at] != 'e' && text[at] != 'E'));
}

/* One entry in the list of a table: name, type, unit and, for several columns, how many. */
static inline int pf_rf_entry(const uint8_t* text, size_t end, size_t at, pf_result_column_t* column, uint32_t* many)
{
    static const char* const words[9] = {"i64", "i64?", "u64", "hex64", "bool", "f64", "f64?", "str", "str?"};
    static const int32_t     types[9] = {PF_RESULT_I64,  PF_RESULT_I64, PF_RESULT_U64, PF_RESULT_HEX64, PF_RESULT_BOOL,
                                         PF_RESULT_F64, PF_RESULT_F64, PF_RESULT_STR, PF_RESULT_STR};
    pf_result_text_t type = {NULL, 0};
    pf_rf_list_t     members;
    uint32_t         member = 0, i;

    if (!pf_rf_open_list(text, end, at, &members) || members.object) return 0;
    column->suffix = -1;
    *many = 1;
    for (; pf_rf_next_member(&members); ++member) {
        const pf_result_text_t word = pf_rf_quoted(text, end, members.value);
        if (member > 3 || (member < 3 && word.data == NULL)) return 0;
        if (member == 0) column->name = word;
        if (member == 1) type = word;
        if (member == 2) column->unit = word;
        if (member == 3) {
            column->suffix = 0;
            if (!pf_rf_count(text, end, members.value, many)) return 0;
        }
    }
    for (i = 0; i < 9; ++i) {
        if (!pf_rf_same(type, words[i])) continue;
        column->type = types[i];
        column->optional = strchr(words[i], '?') != NULL;
        return member >= 3;
    }
    return 0;
}

/* The columns of a table, one after the other. */
typedef struct pf_rf_columns {
    pf_rf_list_t       entries;
    pf_result_column_t column; /* the one that comes now */
    uint32_t           left;   /* columns of its entry behind it */
    uint32_t           next;   /* the number of the next one */
} pf_rf_columns_t;

static inline void pf_rf_open_columns(const pf_result_file_t* file, uint32_t table, pf_rf_columns_t* out)
{
    memset(out, 0, sizeof *out);
    out->column.table = table;
    (void)pf_rf_open_list(file->data, 48 + file->head.size, (size_t)file->table[table].at, &out->entries);
}

static inline int pf_rf_next_column(pf_rf_columns_t* columns)
{
    if (columns->left > 0) {
        ++columns->column.suffix;
    } else {
        do {
            if (!pf_rf_next_member(&columns->entries)
                || !pf_rf_entry(columns->entries.text, columns->entries.end, columns->entries.value, &columns->column,
                                &columns->left))
                return 0;
        } while (columns->left == 0);
    }
    --columns->left;
    columns->column.number = columns->next++;
    return 1;
}

static inline int pf_rf_column_at(const pf_result_file_t* file, uint32_t table, uint32_t number, pf_result_column_t* out)
{
    pf_rf_columns_t columns;
    pf_rf_open_columns(file, table, &columns);
    while (pf_rf_next_column(&columns)) {
        const uint32_t further = number - columns.column.number;
        if (further > columns.left) { /* to the next entry */
            columns.next += columns.left;
            columns.left = 0;
            continue;
        }
        *out = columns.column;
        out->number = number;
        if (further > 0) out->suffix += (int32_t)further;
        return 1;
    }
    return 0;
}

/* ---- the numbers of a column ---- */

/* The bytes of a column that haven't been read yet. */
typedef struct pf_rf_part {
    const uint8_t*     file;
    size_t             at, end;
    pf_result_fault_t* fault;
} pf_rf_part_t;

static inline int pf_rf_wrong(pf_rf_part_t* part, size_t at, const char* what)
{
    return pf_rf_fault(part->fault, PF_RESULT_COLUMN, at, what);
}

static inline const uint8_t* pf_rf_take(pf_rf_part_t* part, uint64_t size)
{
    const uint8_t* const bytes = part->file + part->at;
    if (size > part->end - part->at) {
        pf_rf_wrong(part, part->at, "a column is shorter than what it says");
        return NULL;
    }
    part->at += (size_t)size;
    return bytes;
}

static inline int pf_rf_used_up(pf_rf_part_t* part)
{
    return part->at == part->end || pf_rf_wrong(part, part->at, "bytes behind the last value of a column");
}

/* Where a column of a block stands. */
static inline void pf_rf_place(const uint8_t* file, const pf_result_block_t* block, uint32_t number, pf_rf_part_t* part)
{
    const uint8_t* const sizes = file + (size_t)block->at + 48;
    size_t               at = (size_t)block->at + block->head;
    uint32_t             i;
    for (i = 0; i < number; ++i) at += pf_rf_u32(sizes + 4 * (size_t)i);
    part->file = file;
    part->at = at;
    part->end = at + pf_rf_u32(sizes + 4 * (size_t)number);
}

/* Whole numbers in groups of 128. All numbers of a group have the same width. */
typedef struct pf_rf_packed {
    const uint8_t* next;  /* the next group */
    const uint8_t* bytes; /* the numbers of this one */
    uint32_t       left;  /* numbers in the groups from the next one on */
    uint32_t       count, place, width;
} pf_rf_packed_t;

/* Checks such a list and goes behind it. Then its numbers can be asked for, no more than there are. */
static inline int pf_rf_open_packed(pf_rf_part_t* part, uint32_t count, pf_rf_packed_t* out)
{
    memset(out, 0, sizeof *out);
    out->next = part->file + part->at;
    out->left = count;
    while (count > 0) {
        const uint32_t many = count < PF_RF_GROUP ? count : PF_RF_GROUP;
        const size_t   at = part->at;
        const uint8_t* bytes = pf_rf_take(part, 1);
        uint32_t       bits;
        if (bytes == NULL) return 0;
        if (bytes[0] > 64) return pf_rf_wrong(part, at, "numbers of more than 64 bits");
        bits = many * bytes[0];
        bytes = pf_rf_take(part, (bits + 7) / 8);
        if (bytes == NULL) return 0;
        if (bits % 8 != 0 && (bytes[bits / 8] >> (bits % 8)) != 0)
            return pf_rf_wrong(part, part->at - 1, "set bits behind the last number of a group");
        count -= many;
    }
    return 1;
}

static inline uint64_t pf_rf_next_packed(pf_rf_packed_t* list)
{
    const uint8_t* bytes;
    uint64_t       value = 0;
    uint32_t       bit, many, i;
    if (list->place == list->count) {
        list->count = list->left < PF_RF_GROUP ? list->left : PF_RF_GROUP;
        list->left -= list->count;
        list->place = 0;
        list->width = list->next[0];
        list->bytes = list->next + 1;
        list->next = list->bytes + (list->count * list->width + 7) / 8;
    }
    bit = list->place++ * list->width;
    if (list->width == 0) return 0;
    bytes = list->bytes + bit / 8;
    bit %= 8;
    many = (bit + list->width + 7) / 8; /* the bytes that have a part of the number, up to nine */
    for (i = 0; i < many && i < 8; ++i) value |= (uint64_t)bytes[i] << (8 * i);
    value >>= bit;
    if (many > 8) value |= (uint64_t)bytes[8] << (64 - bit);
    return value & (~(uint64_t)0 >> (64 - list->width));
}

/* The same for numbers that can be negative: 0, -1, 1, -2, 2 stand there as 0, 1, 2, 3, 4. */
static inline uint64_t pf_rf_next_signed(pf_rf_packed_t* list)
{
    const uint64_t number = pf_rf_next_packed(list);
    return (number >> 1) ^ ((uint64_t)0 - (number & 1));
}

/* A list of whole numbers. Sums begin again behind 2^64 - 1. */
typedef struct pf_rf_integers {
    uint32_t       encoding, row;
    const uint8_t* plain;
    uint64_t       value, step;
    pf_rf_packed_t packed;
} pf_rf_integers_t;

static inline int pf_rf_open_integers(pf_rf_part_t* part, uint32_t count, int plain, pf_rf_integers_t* out)
{
    const size_t   at = part->at;
    const uint8_t* bytes;
    memset(out, 0, sizeof *out);
    if (count == 0) return 1;
    if ((bytes = pf_rf_take(part, 1)) == NULL) return 0;
    out->encoding = bytes[0];
    if (out->encoding > 3 || (out->encoding == 0 && !plain))
        return pf_rf_wrong(part, at, "an encoding that these whole numbers can't have");
    if (out->encoding == 0) {
        out->plain = pf_rf_take(part, 8 * (uint64_t)count);
        return out->plain != NULL;
    }
    if ((bytes = pf_rf_take(part, 8)) == NULL) return 0;
    out->value = pf_rf_u64(bytes);
    if (out->encoding == 1) return pf_rf_open_packed(part, count, &out->packed);
    if ((bytes = pf_rf_take(part, 8)) == NULL) return 0;
    out->step = pf_rf_u64(bytes);
    if (out->encoding == 2) return pf_rf_open_packed(part, count - 1, &out->packed);
    if (count == 1 && out->step != 0) return pf_rf_wrong(part, part->at - 8, "a step without a second value");
    return pf_rf_open_packed(part, count > 2 ? count - 2 : 0, &out->packed);
}

static inline uint64_t pf_rf_next_integer(pf_rf_integers_t* list)
{
    const uint32_t row = list->row++;
    if (list->encoding == 0) return pf_rf_u64(list->plain + 8 * (size_t)row);
    if (list->encoding == 1) return list->value + pf_rf_next_packed(&list->packed);
    if (list->encoding == 2) {
        if (row > 0) list->value += list->step + pf_rf_next_packed(&list->packed);
        return list->value;
    }
    if (row > 1) list->step += pf_rf_next_signed(&list->packed);
    if (row > 0) list->value += list->step;
    return list->value;
}

/* A list of doubles, here as their patterns: plain ones, or whole numbers that were divided by a power of ten. */
typedef struct pf_rf_doubles {
    uint32_t         encoding;
    uint32_t         missing; /* how many are missing */
    const uint8_t*   plain;
    double           ten;
    pf_rf_packed_t   gone;   /* 1 for each missing one */
    pf_rf_integers_t whole;  /* these lists have only those that aren't missing */
    pf_rf_packed_t   beside; /* what is added to the pattern */
    uint32_t         place;
    uint32_t         odds;   /* values that stand in full, each behind its place */
    const uint8_t*   odd;
} pf_rf_doubles_t;

static inline uint64_t pf_rf_next_decimal(pf_rf_doubles_t* list)
{
    const int64_t whole = (int64_t)pf_rf_next_integer(&list->whole);
    uint64_t      pattern = pf_rf_pattern((double)whole / list->ten) + pf_rf_next_signed(&list->beside);
    if (list->odds > 0 && pf_rf_u32(list->odd) == list->place) {
        pattern = pf_rf_u64(list->odd + 4);
        list->odd += 12;
        --list->odds;
    }
    ++list->place;
    return pattern;
}

static inline uint64_t pf_rf_next_double(pf_rf_doubles_t* list)
{
    if (list->encoding == 0) return pf_rf_u64(list->plain + 8 * (size_t)list->place++);
    if (list->missing > 0 && pf_rf_next_packed(&list->gone) != 0) return PF_RF_MISSING;
    return pf_rf_next_decimal(list);
}

static inline int pf_rf_open_doubles(pf_rf_part_t* part, uint32_t count, pf_rf_doubles_t* out)
{
    static const double tens[23] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
                                    1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
    const size_t     begin = part->at;
    const uint8_t*   bytes;
    pf_rf_doubles_t  list;
    pf_rf_integers_t whole;
    uint32_t         there, before = 0, i;
    size_t           at;

    memset(out, 0, sizeof *out);
    if (count == 0) return 1;
    if ((bytes = pf_rf_take(part, 1)) == NULL) return 0;
    out->encoding = bytes[0];
    if (out->encoding == 0) {
        if ((out->plain = pf_rf_take(part, 8 * (uint64_t)count)) == NULL) return 0;
        for (i = 0; i < count; ++i) {
            const uint64_t pattern = pf_rf_u64(out->plain + 8 * (size_t)i);
            if (pattern == PF_RF_MISSING)
                ++out->missing;
            else if (!pf_rf_finite(pattern))
                return pf_rf_wrong(part, begin + 1 + 8 * (size_t)i, "a value that isn't finite");
        }
        return 1;
    }
    if (out->encoding != 4) return pf_rf_wrong(part, begin, "an encoding that these doubles can't have");
    if ((bytes = pf_rf_take(part, 1)) == NULL) return 0;
    if (bytes[0] > 22) return pf_rf_wrong(part, begin + 1, "a division by more than 10^22");
    out->ten = tens[bytes[0]];
    if ((bytes = pf_rf_take(part, 4)) == NULL) return 0;
    out->missing = pf_rf_u32(bytes);
    if (out->missing > 0) {
        uint32_t marks = 0;
        int      right = 1;
        if (!pf_rf_open_packed(part, count, &out->gone)) return 0;
        list = *out;
        for (i = 0; i < count; ++i) {
            const uint64_t mark = pf_rf_next_packed(&list.gone);
            right = right && mark <= 1;
            marks += mark == 1;
        }
        if (!right || marks != out->missing)
            return pf_rf_wrong(part, begin + 2, "marks for missing rows that don't fit their number");
    }
    there = count - out->missing;

    at = part->at;
    if (!pf_rf_open_integers(part, there, 0, &out->whole)) return 0;
    whole = out->whole;
    for (i = 0; i < there; ++i)
        if (pf_rf_next_integer(&whole) + (PF_RF_EXACT - 1) > 2 * (PF_RF_EXACT - 1))
            return pf_rf_wrong(part, at, "a whole number of more than 53 bits in front of its division");
    if (!pf_rf_open_packed(part, there, &out->beside)) return 0;
    if ((bytes = pf_rf_take(part, 4)) == NULL) return 0;
    out->odds = pf_rf_u32(bytes);
    out->odd = part->file + part->at;
    for (i = 0; i < out->odds; ++i) {
        const size_t here = part->at;
        uint32_t     place;
        if ((bytes = pf_rf_take(part, 4)) == NULL) return 0;
        place = pf_rf_u32(bytes);
        if (place >= there || (i > 0 && place <= before))
            return pf_rf_wrong(part, here, "a value whose place isn't behind the one before, or isn't in the column");
        if (pf_rf_take(part, 8) == NULL) return 0;
        before = place;
    }
    list = *out;
    for (i = 0; i < there; ++i)
        if (!pf_rf_finite(pf_rf_next_decimal(&list))) return pf_rf_wrong(part, at, "a value that isn't finite");
    return 1;
}

/* ---- the values of a column of any type ---- */

typedef struct pf_rf_values {
    pf_rf_integers_t integers; /* whole numbers, or the lengths of the texts */
    pf_rf_doubles_t  doubles;  /* doubles, in a sum those of the other column */
    pf_rf_packed_t   packed;   /* the number of each row's text, in a sum what is added to the pattern */
    uint32_t         texts;
    size_t           text;     /* where the first text begins */
    uint32_t         runs;     /* of a sum: the runs that haven't begun yet, 0 for a column that isn't one ... */
    int              sum;
    pf_rf_integers_t starts;   /* ... the first row of each ... */
    pf_rf_doubles_t  bases;    /* ... and its base */
    uint32_t         row, start; /* the row that comes now, and the first one of the next run */
    double           base;
} pf_rf_values_t;

static inline uint64_t pf_rf_next_value(pf_rf_values_t* values)
{
    const uint64_t pattern = pf_rf_next_double(&values->doubles);
    if (!values->sum) return pattern;
    if (values->runs > 0 && values->row == values->start) {
        values->base = pf_rf_double(pf_rf_next_double(&values->bases));
        if (--values->runs > 0) values->start = (uint32_t)pf_rf_next_integer(&values->starts);
    }
    ++values->row;
    if (pattern == PF_RF_MISSING) return pattern;
    return pf_rf_pattern(values->base + pf_rf_double(pattern)) + pf_rf_next_signed(&values->packed);
}

/* Doubles that are the base of a run and the value of another column, except for the last bits. */
static inline int pf_rf_open_sum(const pf_result_file_t* file, const pf_result_block_t* block, uint32_t table,
                                 pf_rf_part_t* part, pf_rf_values_t* out)
{
    const uint32_t     rows = (uint32_t)block->rows;
    const size_t       begin = part->at;
    const uint8_t*     bytes;
    pf_result_column_t column;
    pf_rf_part_t       other = *part;
    pf_rf_integers_t   starts;
    pf_rf_values_t     values;
    uint64_t           before = 0;
    uint32_t           number, gone = 0, i;
    size_t             at;

    if (pf_rf_take(part, 1) == NULL) return 0;
    if ((bytes = pf_rf_take(part, 4)) == NULL) return 0;
    number = pf_rf_u32(bytes);
    if ((bytes = pf_rf_take(part, 4)) == NULL) return 0;
    out->runs = pf_rf_u32(bytes);
    out->sum = 1;
    if (!pf_rf_column_at(file, table, number, &column) || column.type != PF_RESULT_F64)
        return pf_rf_wrong(part, begin + 1, "a sum with a column that can't be a part of one");
    pf_rf_place(file->data, block, number, &other);
    if (other.at == other.end || (file->data[other.at] != 0 && file->data[other.at] != 4))
        return pf_rf_wrong(part, begin + 1, "a sum with a column that can't be a part of one");
    if (out->runs < 1 || out->runs > rows) return pf_rf_wrong(part, begin + 5, "no runs, or more runs than rows");

    at = part->at;
    if (!pf_rf_open_integers(part, out->runs, 1, &out->starts)) return 0;
    starts = out->starts;
    for (i = 0; i < out->runs; ++i) {
        const uint64_t start = pf_rf_next_integer(&starts);
        if (start >= rows || (i == 0 ? start != 0 : start <= before))
            return pf_rf_wrong(part, at, "runs that don't begin one behind the other, the first at row 0");
        before = start;
    }
    out->start = (uint32_t)pf_rf_next_integer(&out->starts);
    at = part->at;
    if (!pf_rf_open_doubles(part, out->runs, &out->bases)) return 0;
    if (out->bases.missing > 0) return pf_rf_wrong(part, at, "a run without a base");

    at = other.at;
    if (!pf_rf_open_doubles(&other, rows, &out->doubles)) return 0;
    if (!column.optional && out->doubles.missing > 0)
        return pf_rf_wrong(part, at, "a missing value in a column that can't miss one");
    if (!pf_rf_used_up(&other)) return 0;

    at = part->at;
    if (!pf_rf_open_packed(part, rows - out->doubles.missing, &out->packed)) return 0;
    values = *out;
    for (i = 0; i < rows; ++i) {
        const uint64_t pattern = pf_rf_next_value(&values);
        if (pattern == PF_RF_MISSING)
            ++gone;
        else if (!pf_rf_finite(pattern))
            return pf_rf_wrong(part, at, "a value that isn't finite");
    }
    return gone == out->doubles.missing || pf_rf_wrong(part, at, "a value that isn't finite");
}

static inline int pf_rf_open_texts(pf_rf_part_t* part, uint32_t rows, int optional, pf_rf_values_t* out)
{
    const size_t     begin = part->at;
    const uint8_t*   bytes;
    pf_rf_integers_t sizes;
    pf_rf_packed_t   numbers;
    int              right = 1, gone = 0;
    uint32_t         i;
    size_t           at;

    if ((bytes = pf_rf_take(part, 1)) == NULL) return 0;
    if (bytes[0] != 6) return pf_rf_wrong(part, begin, "an encoding that texts can't have");
    if ((bytes = pf_rf_take(part, 4)) == NULL) return 0;
    out->texts = pf_rf_u32(bytes);
    if (out->texts > rows) return pf_rf_wrong(part, begin + 1, "more texts than rows");
    if (!pf_rf_open_integers(part, out->texts, 1, &out->integers)) return 0;
    sizes = out->integers;
    out->text = part->at;
    for (i = 0; i < out->texts; ++i) {
        const uint64_t size = pf_rf_next_integer(&sizes);
        size_t         letters;
        at = part->at;
        if ((bytes = pf_rf_take(part, size)) == NULL) return 0;
        letters = pf_rf_utf8(bytes, (size_t)size);
        if (letters != size) return pf_rf_wrong(part, at + letters, "a text that isn't UTF-8");
    }
    at = part->at;
    if (!pf_rf_open_packed(part, rows, &out->packed)) return 0;
    numbers = out->packed;
    for (i = 0; i < rows; ++i) {
        const uint64_t number = pf_rf_next_packed(&numbers);
        right = right && number <= out->texts;
        gone = gone || number == 0;
    }
    if (!right) return pf_rf_wrong(part, at, "a row with a text that isn't there");
    return optional || !gone || pf_rf_wrong(part, begin, "a missing value in a column that can't miss one");
}

/* Checks a column. Then its values can be asked for, one for each row. */
static inline int pf_rf_open_values(const pf_result_file_t* file, const pf_result_block_t* block,
                                    const pf_result_column_t* column, pf_rf_part_t* part, pf_rf_values_t* out)
{
    const uint32_t rows = (uint32_t)block->rows;
    const size_t   begin = part->at;
    memset(out, 0, sizeof *out);
    if (column->type == PF_RESULT_F64) {
        if (begin < part->end && part->file[begin] == 5) {
            if (!pf_rf_open_sum(file, block, column->table, part, out)) return 0;
        } else if (!pf_rf_open_doubles(part, rows, &out->doubles)) {
            return 0;
        }
        if (!column->optional && out->doubles.missing > 0)
            return pf_rf_wrong(part, begin, "a missing value in a column that can't miss one");
    } else if (column->type == PF_RESULT_STR) {
        if (!pf_rf_open_texts(part, rows, column->optional, out)) return 0;
    } else {
        if (!pf_rf_open_integers(part, rows, 1, &out->integers)) return 0;
        if (column->type == PF_RESULT_BOOL) {
            pf_rf_integers_t list = out->integers;
            uint32_t         i;
            for (i = 0; i < rows; ++i)
                if (pf_rf_next_integer(&list) > 1)
                    return pf_rf_wrong(part, begin, "a value that is neither true nor false");
        }
    }
    return pf_rf_used_up(part);
}

/* The same for a column of a block that has been checked with its file. */
static inline int pf_rf_read(const pf_result_file_t* file, const pf_result_block_t* block,
                             const pf_result_column_t* column, pf_rf_values_t* out)
{
    pf_result_fault_t fault;
    pf_rf_part_t      part;
    if (block->at > file->readable || block->length > file->readable - block->at || column->table >= file->tables
        || strcmp(block->kind, file->table[column->table].name) != 0
        || column->number >= file->table[column->table].columns)
        return 0;
    pf_rf_place(file->data, block, column->number, &part);
    part.fault = &fault;
    return pf_rf_open_values(file, block, column, &part, out);
}

/** @endcond */

/** One word for the number of a fault, such as cut or column. */
static inline const char* pf_result_fault_name(int32_t number)
{
    static const char* const names[11] = {"ok",    "cut",    "behind", "frame", "version", "head",
                                          "table", "column", "report", "end",   "sum"};
    return number >= 0 && number < 11 ? names[number] : "unknown";
}

/** Goes to the next block of a result file, or of a study file of the optimizer.
 *
 *  Begin with a block that is all zero; each call puts the next one in its place and gives 1. Only the first bytes and
 *  the length of the block are looked at, not what stands in it. At the end of the file the call gives 0 and
 *  PF_RESULT_OK as the fault, and where no block can be read it gives 0 and what is wrong there. */
static inline int pf_result_next_block(const void* data, size_t size, pf_result_block_t* block, pf_result_fault_t* fault)
{
    const uint64_t    at = block->at + block->length;
    const uint8_t*    start;
    pf_result_block_t next;
    uint64_t          left;
    uint32_t          same = 0, letters = 0, i;

    pf_rf_fault(fault, PF_RESULT_OK, at, "");
    if (at >= size) return 0;
    start = (const uint8_t*)data + (size_t)at;
    left = size - at;
    if (left >= 8) { /* how many bytes are the same in each block with this name */
        if (memcmp(start, "PFRESULT", 8) == 0) same = 40;
        if (memcmp(start, "PFHWARM\0", 8) == 0) same = 32;
        if (memcmp(start, "PFHSTATE", 8) == 0) same = 16;
        if (same == 0)
            return pf_rf_fault(fault, PF_RESULT_FRAME, at, "no block of a result file or of a study file begins here");
    }
    if (left < 8 || left < same) return pf_rf_fault(fault, PF_RESULT_CUT, size, "the file ends here, in the head of a block");

    memset(&next, 0, sizeof next);
    next.at = at;
    memcpy(next.name, start, 8);
    if (same == 16) {
        const uint64_t content = pf_rf_u64(start + 8);
        if (content > left - 16) return pf_rf_fault(fault, PF_RESULT_CUT, size, "the file ends here, inside of a block");
        next.head = 16;
        next.length = 16 + content;
        *block = next;
        return 1;
    }
    next.version = (uint16_t)(start[8] | (start[9] << 8));
    next.flags = (uint16_t)(start[10] | (start[11] << 8));
    next.head = pf_rf_u32(start + 12);
    next.length = pf_rf_u64(start + 16);
    next.rows = pf_rf_u64(start + 24);
    if (same == 40) {
        while (letters < 8 && start[32 + letters] >= 'a' && start[32 + letters] <= 'z') ++letters;
        for (i = letters; i < 8; ++i)
            if (start[32 + i] != 0) letters = 0;
        if (letters == 0)
            return pf_rf_fault(fault, PF_RESULT_FRAME, at + 32, "the name of a kind has only small letters");
        memcpy(next.kind, start + 32, letters);
        if (next.rows > PF_RESULT_MOST_ROWS)
            return pf_rf_fault(fault, PF_RESULT_FRAME, at + 24, "a block of more than 65,536 rows");
    }
    if (next.rows == 0) return pf_rf_fault(fault, PF_RESULT_FRAME, at + 24, "a block without rows");
    if (next.head < same || next.head > next.length)
        return pf_rf_fault(fault, PF_RESULT_FRAME, at + 12, "a head that doesn't fit its block");
    if (next.length > left) return pf_rf_fault(fault, PF_RESULT_CUT, size, "the file ends here, inside of a block");
    *block = next;
    return 1;
}

/** The table with this name, with its rows and the number of its columns. NULL if the file has none. */
static inline const pf_result_table_t* pf_result_find_table(const pf_result_file_t* file, const char* name)
{
    uint32_t i;
    for (i = 0; i < file->tables; ++i)
        if (strcmp(file->table[i].name, name) == 0) return &file->table[i];
    return NULL;
}

/** @cond */

/* ---- the check of a whole file ---- */

/* Whether this is one of the tables whose columns can be read here. */
static inline int pf_rf_known(const char* kind)
{
    static const char* const kinds[] = {"equity", "trades", "series", "events", "constant", "trace", "hashes", "trials"};
    size_t                   i;
    for (i = 0; i < sizeof kinds / sizeof kinds[0]; ++i)
        if (strcmp(kind, kinds[i]) == 0) return 1;
    return 0;
}

static inline int pf_rf_open_json(pf_result_file_t* file, size_t at, size_t end, int32_t number)
{
    const size_t letters = pf_rf_utf8(file->data + at, end - at);
    if (letters != end - at) return pf_rf_fault(&file->fault, number, at + letters, "a text that isn't UTF-8");
    if (!pf_rf_value(file->data, end, &at) || at != end)
        return pf_rf_fault(&file->fault, number, at, "a text that isn't JSON");
    return 1;
}

/* A name of one to eight small letters, `out` was all zero before. */
static inline int pf_rf_table_name(pf_result_text_t text, char out[9])
{
    char   letter[4];
    size_t at = 0, size = 0;
    while (pf_rf_char(text, &at, letter) > 0) {
        if (size == 8 || letter[0] < 'a' || letter[0] > 'z') return 0;
        out[size++] = letter[0];
    }
    return size > 0 && strcmp(out, "head") != 0 && strcmp(out, "report") != 0 && strcmp(out, "end") != 0;
}

static inline int pf_rf_add_table(pf_result_file_t* file, size_t end, const pf_rf_list_t* member)
{
    pf_result_table_t* const table = &file->table[file->tables];
    pf_result_column_t       column;
    pf_rf_list_t             entries;
    uint32_t                 many;

    if (!pf_rf_table_name(member->key, table->name) || pf_result_find_table(file, table->name) != NULL)
        return pf_rf_fault(&file->fault, PF_RESULT_HEAD, 48, "a table with a name that can't be, or that stands twice");
    table->at = member->value;
    table->known = pf_rf_known(table->name);
    ++file->tables;
    if (!table->known) return 1; /* its columns may be of types that nobody knows yet */
    if (!pf_rf_open_list(file->data, end, member->value, &entries) || entries.object)
        return pf_rf_fault(&file->fault, PF_RESULT_HEAD, 48, "a table whose columns are no list");
    while (pf_rf_next_member(&entries)) {
        if (!pf_rf_entry(file->data, end, entries.value, &column, &many))
            return pf_rf_fault(&file->fault, PF_RESULT_HEAD, 48, "a column that isn't given as name, type and unit");
        if (many > 65536 - table->columns)
            return pf_rf_fault(&file->fault, PF_RESULT_HEAD, 48, "a table of more than 65,536 columns");
        table->columns += many;
    }
    return 1;
}

static inline int pf_rf_add_head(pf_result_file_t* file, size_t end)
{
    static const char* const keys[6] = {"schema", "version", "run_id", "engine", "tables", "origin"};
    const uint8_t* const     text = file->data;
    pf_rf_list_t             members;
    size_t                   values[6] = {0, 0, 0, 0, 0, 0};
    size_t                   behind, last = 0; /* the end of the last of the six */
    uint32_t                 count = 0, i;

    if (!pf_rf_open_json(file, 48, end, PF_RESULT_HEAD)) return 0;
    if (pf_rf_open_list(text, end, pf_rf_blank(text, end, 48), &members) && members.object) {
        while (pf_rf_next_member(&members)) {
            if (count < 6) {
                if (!pf_rf_same(members.key, keys[count])) break;
                values[count++] = members.value;
                last = members.at;
                continue;
            }
            for (i = 0; i < 6; ++i)
                if (pf_rf_same(members.key, keys[i])) count = 0;
            if (count == 0) break;
        }
    }
    if (count < 6)
        return pf_rf_fault(&file->fault, PF_RESULT_HEAD, 48,
                           "a head has to begin with schema, version, run_id, engine, tables and origin, and to name each "
                           "of them once");
    behind = pf_rf_digits(text, end, values[1]);
    if (!pf_rf_same(pf_rf_quoted(text, end, values[0]), "pineforge-result") || behind != values[1] + 1
        || text[values[1]] != '1' || (behind < end && (text[behind] == '.' || text[behind] == 'e' || text[behind] == 'E')))
        return pf_rf_fault(&file->fault, PF_RESULT_HEAD, 48, "a head of another schema or of another version");
    file->run_id = pf_rf_quoted(text, end, values[2]);
    file->engine = pf_rf_quoted(text, end, values[3]);
    if (file->run_id.data == NULL || file->engine.data == NULL)
        return pf_rf_fault(&file->fault, PF_RESULT_HEAD, 48, "a run_id or an engine that is no text");
    if (text[values[5]] != '{') return pf_rf_fault(&file->fault, PF_RESULT_HEAD, 48, "an origin that is no object");
    while (text[last - 1] != '}') --last; /* without the blanks behind it */
    file->origin.data = (const char*)text + values[5];
    file->origin.size = last - values[5];

    if (!pf_rf_open_list(text, end, values[4], &members) || !members.object)
        return pf_rf_fault(&file->fault, PF_RESULT_HEAD, 48, "tables that are no object");
    while (pf_rf_next_member(&members)) {
        if (file->tables == PF_RESULT_MOST_TABLES)
            return pf_rf_fault(&file->fault, PF_RESULT_HEAD, 48, "more than 64 tables");
        if (!pf_rf_add_table(file, end, &members)) return 0;
    }
    file->head.data = (const char*)text + 48;
    file->head.size = end - 48;
    return 1;
}

static inline int pf_rf_add_rows(pf_result_file_t* file, const pf_result_block_t* block, uint32_t columns)
{
    const uint8_t* const sizes = file->data + (size_t)block->at + 48;
    pf_rf_columns_t      list;
    pf_rf_values_t       values;
    pf_rf_part_t         part;
    uint64_t             length = block->head;
    uint32_t             table = 0, i;

    while (table < file->tables && strcmp(file->table[table].name, block->kind) != 0) ++table;
    if (table == file->tables)
        return pf_rf_fault(&file->fault, PF_RESULT_TABLE, block->at + 32, "rows of a table that the head doesn't name");
    if (columns != file->table[table].columns)
        return pf_rf_fault(&file->fault, PF_RESULT_TABLE, block->at + 40, "not as many columns as the head names");
    for (i = 0; i < columns; ++i) length += pf_rf_u32(sizes + 4 * (size_t)i);
    if (length != block->length)
        return pf_rf_fault(&file->fault, PF_RESULT_FRAME, block->at + 48, "columns that don't end where their block ends");

    part.file = file->data;
    part.fault = &file->fault;
    part.end = (size_t)block->at + block->head;
    pf_rf_open_columns(file, table, &list);
    while (pf_rf_next_column(&list)) {
        part.at = part.end;
        part.end += pf_rf_u32(sizes + 4 * (size_t)list.column.number);
        if (!pf_rf_open_values(file, block, &list.column, &part, &values)) return 0;
    }
    file->table[table].rows += block->rows;
    return 1;
}

/* `since` is the place of the check sum before, or the beginning of the file: what the next one covers begins there. */
static inline int pf_rf_add_end(pf_result_file_t* file, size_t at, size_t end, size_t* since, int* more)
{
    static const char digits[17] = "0123456789abcdef";
    const uint8_t* const data = file->data;
    uint8_t              sum[32];
    uint32_t             i;

    if (end - at != 88 + 16 * (size_t)file->tables)
        return pf_rf_fault(&file->fault, PF_RESULT_END, at + 16, "an end with another length than its tables need");
    if (pf_rf_u32(data + at + 48) > 1 || pf_rf_u32(data + at + 52) != file->tables)
        return pf_rf_fault(&file->fault, PF_RESULT_END, at + 48, "an end with a wrong mark or another number of tables");
    for (i = 0; i < file->tables; ++i) {
        const size_t place = at + 56 + 16 * (size_t)i;
        if (memcmp(data + place, file->table[i].name, 8) != 0)
            return pf_rf_fault(&file->fault, PF_RESULT_END, place, "an end that doesn't name the tables of the head");
        if (pf_rf_u64(data + place + 8) != file->table[i].rows)
            return pf_rf_fault(&file->fault, PF_RESULT_END, place + 8, "an end that counts other rows than there are");
    }
    pf_rf_sha256(data + *since, end - 32 - *since, sum);
    if (memcmp(sum, data + end - 32, 32) != 0)
        return pf_rf_fault(&file->fault, PF_RESULT_SUM, end - 32, "the check sum isn't that of the bytes in front of it");
    *since = end - 32;
    *more = pf_rf_u32(data + at + 48) != 0;
    if (file->sha256[0] == '\0') {
        for (i = 0; i < 32; ++i) {
            file->sha256[2 * i] = digits[sum[i] >> 4];
            file->sha256[2 * i + 1] = digits[sum[i] & 15];
        }
    }
    return 1;
}

static inline int pf_rf_add_block(pf_result_file_t* file, const pf_result_block_t* block, size_t* since, int* more)
{
    const uint8_t* const data = file->data;
    const size_t         at = (size_t)block->at, end = at + (size_t)block->length;
    const int            head = strcmp(block->kind, "head") == 0;
    const int            report = strcmp(block->kind, "report") == 0;
    const int            last = strcmp(block->kind, "end") == 0;
    const int            known = pf_rf_known(block->kind);
    uint32_t             columns, i;

    if (strcmp(block->name, "PFRESULT") != 0)
        return pf_rf_fault(&file->fault, PF_RESULT_FRAME, at, "a block of a study file, not of a result file");
    if (head != (file->head.data == NULL))
        return pf_rf_fault(&file->fault, PF_RESULT_HEAD, at + 32,
                           "the head has to be the first block, and to stand there once");
    if (!head && !report && !last && !known) { /* a later version made it: only its rows are counted */
        for (i = 0; i < file->tables; ++i)
            if (strcmp(file->table[i].name, block->kind) == 0) file->table[i].rows += block->rows;
        return 1;
    }
    if (block->version != 1 || block->flags != 0)
        return pf_rf_fault(&file->fault, PF_RESULT_VERSION, at + 8, "a block of a later version");
    if (block->head < 48) return pf_rf_fault(&file->fault, PF_RESULT_FRAME, at + 12, "a head of less than 48 bytes");
    columns = pf_rf_u32(data + at + 40);
    if (pf_rf_u32(data + at + 44) != 0 || block->head != 48 + 4 * (uint64_t)columns)
        return pf_rf_fault(&file->fault, PF_RESULT_FRAME, at + 40, "columns that don't fit the head of their block");
    if (known) return pf_rf_add_rows(file, block, columns);
    if (columns != 0 || block->rows != 1)
        return pf_rf_fault(&file->fault, PF_RESULT_FRAME, at + 24, "a head, a report or an end with columns or more rows");
    if (head) return pf_rf_add_head(file, end);
    if (last) return pf_rf_add_end(file, at, end, since, more);
    if (file->report.data != NULL || *more != 1)
        return pf_rf_fault(&file->fault, PF_RESULT_REPORT, at + 32,
                           "a report stands once, behind an end that says that more follows");
    if (!pf_rf_open_json(file, at + 48, end, PF_RESULT_REPORT)) return 0;
    file->report.data = (const char*)data + at + 48;
    file->report.size = end - at - 48;
    return 1;
}

static inline void pf_rf_check(pf_result_file_t* file, const void* data, size_t size)
{
    pf_result_block_t block;
    size_t            since = 0;
    int               more = -1; /* what the last end says: whether something follows. Negative before the first one. */

    memset(file, 0, sizeof *file);
    memset(&block, 0, sizeof block);
    file->data = (const uint8_t*)data;
    while (more != 0) {
        if (!pf_result_next_block(data, size, &block, &file->fault)) {
            if (file->fault.number == PF_RESULT_OK)
                pf_rf_fault(&file->fault, PF_RESULT_CUT, size, "the file ends here without its last block");
            return;
        }
        if (!pf_rf_add_block(file, &block, &since, &more)) return;
        file->readable = (size_t)(block.at + block.length);
    }
    if (file->readable < size)
        pf_rf_fault(&file->fault, PF_RESULT_BEHIND, file->readable, "something stands behind the last block of the file");
    else
        pf_rf_fault(&file->fault, PF_RESULT_OK, size, "");
}

/** @endcond */

/** Checks the whole file that lies in memory from `data` on.
 *
 *  Gives PF_RESULT_OK, and then its tables can be read; or the number of what is wrong, and then `fault` has the byte
 *  and a sentence, and nothing can be read. `data` has to stay as long as `file` is used. */
static inline int32_t pf_result_open(pf_result_file_t* file, const void* data, size_t size)
{
    pf_result_fault_t fault;
    pf_rf_check(file, data, size);
    fault = file->fault;
    if (fault.number != PF_RESULT_OK) {
        memset(file, 0, sizeof *file);
        file->fault = fault;
    }
    return fault.number;
}

/** The same for a file that was cut off: what stands right in front of the fault can be read.
 *
 *  `fault` says where that ends, and each table counts the rows up to there. No check sum covers them. */
static inline int32_t pf_result_open_cut(pf_result_file_t* file, const void* data, size_t size)
{
    pf_result_fault_t fault;
    pf_rf_check(file, data, size);
    fault = file->fault;
    if (file->readable == 0) { /* not even the head is right */
        memset(file, 0, sizeof *file);
        file->fault = fault;
    }
    return fault.number;
}

/** Goes to the next block with rows of this table and gives 1, or 0 behind the last one.
 *
 *  Begin with a block that is all zero. A block has up to PF_RESULT_MOST_ROWS rows. */
static inline int pf_result_next_rows(const pf_result_file_t* file, const char* table, pf_result_block_t* block)
{
    const pf_result_table_t* const found = pf_result_find_table(file, table);
    pf_result_fault_t              fault;
    if (found == NULL || !found->known) return 0;
    while (pf_result_next_block(file->data, file->readable, block, &fault))
        if (strcmp(block->kind, table) == 0) return 1;
    return 0;
}

/** Column `number` of a table, counted from 0. Gives 0 if there is none. */
static inline int pf_result_get_column(const pf_result_file_t* file, const char* table, uint32_t number,
                                       pf_result_column_t* out)
{
    const pf_result_table_t* const found = pf_result_find_table(file, table);
    return found != NULL && found->known && pf_rf_column_at(file, (uint32_t)(found - file->table), number, out);
}

/** The column of a table with this name, such as pnl or v0. Gives 0 if there is none. */
static inline int pf_result_find_column(const pf_result_file_t* file, const char* table, const char* name,
                                        pf_result_column_t* out)
{
    const pf_result_table_t* const found = pf_result_find_table(file, table);
    pf_rf_columns_t                columns;
    if (found == NULL || !found->known) return 0;
    pf_rf_open_columns(file, (uint32_t)(found - file->table), &columns);
    while (pf_rf_next_column(&columns)) {
        const char* const rest = pf_rf_behind(columns.column.name, name);
        char              digits[12];
        size_t            at = sizeof digits - 1;
        int32_t           suffix = columns.column.suffix;
        if (rest == NULL) continue;
        digits[at] = '\0';
        for (; suffix > 0 || (suffix == 0 && digits[at] == '\0'); suffix /= 10) digits[--at] = (char)('0' + suffix % 10);
        if (strcmp(rest, digits + at) != 0) continue;
        *out = columns.column;
        return 1;
    }
    return 0;
}

/** Reads a column of type PF_RESULT_I64. `out` needs room for the rows of the block.
 *
 *  This function and the next ones give 1, or 0 if the column isn't of that type or not one of this block. */
static inline int pf_result_read_i64(const pf_result_file_t* file, const pf_result_block_t* block,
                                     const pf_result_column_t* column, int64_t* out)
{
    pf_rf_values_t values;
    size_t         i;
    if (column->type != PF_RESULT_I64 || !pf_rf_read(file, block, column, &values)) return 0;
    for (i = 0; i < block->rows; ++i) out[i] = (int64_t)pf_rf_next_integer(&values.integers);
    return 1;
}

/** Reads a column of type PF_RESULT_U64, PF_RESULT_HEX64 or PF_RESULT_BOOL. */
static inline int pf_result_read_u64(const pf_result_file_t* file, const pf_result_block_t* block,
                                     const pf_result_column_t* column, uint64_t* out)
{
    pf_rf_values_t values;
    size_t         i;
    if (column->type != PF_RESULT_U64 && column->type != PF_RESULT_HEX64 && column->type != PF_RESULT_BOOL) return 0;
    if (!pf_rf_read(file, block, column, &values)) return 0;
    for (i = 0; i < block->rows; ++i) out[i] = pf_rf_next_integer(&values.integers);
    return 1;
}

/** Reads a column of type PF_RESULT_F64, bit for bit as the run had it. */
static inline int pf_result_read_f64(const pf_result_file_t* file, const pf_result_block_t* block,
                                     const pf_result_column_t* column, double* out)
{
    pf_rf_values_t values;
    size_t         i;
    if (column->type != PF_RESULT_F64 || !pf_rf_read(file, block, column, &values)) return 0;
    for (i = 0; i < block->rows; ++i) out[i] = pf_rf_double(pf_rf_next_value(&values));
    return 1;
}

/** Reads a column of type PF_RESULT_STR. The text of row r is texts[numbers[r]], and texts[0] is the missing one.
 *
 *  `texts` needs room for one more than the rows of the block, `numbers` for its rows. The texts themselves stay in the
 *  file. */
static inline int pf_result_read_text(const pf_result_file_t* file, const pf_result_block_t* block,
                                      const pf_result_column_t* column, pf_result_text_t* texts, uint32_t* numbers)
{
    pf_rf_values_t values;
    size_t         at, i;
    if (column->type != PF_RESULT_STR || !pf_rf_read(file, block, column, &values)) return 0;
    texts[0].data = NULL;
    texts[0].size = 0;
    at = values.text;
    for (i = 1; i <= values.texts; ++i) {
        texts[i].data = (const char*)file->data + at;
        texts[i].size = (size_t)pf_rf_next_integer(&values.integers);
        at += texts[i].size;
    }
    for (i = 0; i < block->rows; ++i) numbers[i] = (uint32_t)pf_rf_next_packed(&values.packed);
    return 1;
}

/** Copies a text of the head, for example the name of a column or `engine`, without the escapes of JSON.
 *
 *  `out` gets as many whole characters as fit in `room` bytes and a zero byte behind them. Gives how many bytes the text
 *  has without the zero byte. */
static inline size_t pf_result_copy_text(pf_result_text_t text, char* out, size_t room)
{
    char   letter[4];
    size_t at = 0, used = 0, whole = 0, size;
    while ((size = pf_rf_char(text, &at, letter)) > 0) {
        if (used == whole && room > size && used < room - size) {
            memcpy(out + used, letter, size);
            used += size;
        }
        whole += size;
    }
    if (room > 0) out[used] = '\0';
    return whole;
}

#undef PF_RF_LEVELS
#undef PF_RF_GROUP
#undef PF_RF_MISSING
#undef PF_RF_EXACT

#endif /* PINEFORGE_RESULT_FILE_H */
