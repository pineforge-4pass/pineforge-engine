# The result file {#result_file}

@tableofcontents

A run can leave everything that it reports in one small binary file: the account
curve, the trades, the plotted series, the events and the report that it prints.
`pineforge-run` and `docker/run_json.py` write it with
`--report-sink run.pfr --report-sink-format 2`, or into a pipe with
`--report-sink-fd N --report-sink-format 2`.

A run that fails or is stopped leaves a file without its last block. A reader
gives nothing from such a file unless it is asked to. Then it gives the rows of
every block that stands whole in the file. What the writer still held in memory
is missing, up to 4,096 rows of each table, and no check sum covers the rows that
are there.

Under a [report channel](../design/report-channel.md) the file goes through
`docker/pineforge_sink_finalize.py` before it is handed over. That program checks
one block after the other and needs no more memory for a long run than for a
short one. If anything in the file isn't right, none of it is handed over.

## The two readers {#result_file_readers}

`docker/pineforge_result_file.py` reads the file in Python 3.9 or later, with the
standard library alone. `cmake --install` puts it beside `pineforge-run`, and the
image has it in `/opt/pineforge/bin`. With neither, take it from this repository.
`include/pineforge/result_file.h` reads it in C99 or C++17. All of that reader is
in the one header: it needs no library and takes no memory of its own, and the
file has to lie in memory, read or mapped.

| To | in Python | in C |
| --- | --- | --- |
| check a file | `ResultFile("run.pfr")` | `pf_result_open` |
| see what is in it | `engine`, `run_id`, `origin`, `tables`, `counts` | `pf_result_file_t`, `pf_result_find_table`, `pf_result_get_column` |
| read a table | `rows("trades")` gives a dict for each row, `columns("trades")` for each block a dict of lists | `pf_result_next_rows` goes from block to block, `pf_result_read_i64`, `_u64`, `_f64` and `_text` read a column of the block |
| read the printed report | `report`, or `report_text` as it was printed | `report` in `pf_result_file_t` |
| read a file that was cut off | `ResultFile("run.pfr", check=False)` | `pf_result_open_cut` |
| walk over the blocks | `blocks("run.pfr")` | `pf_result_next_block` |

Both check the whole file before they give a value. If it isn't right they say at
which byte, and what is wrong there. Asked to read a file that was cut off, they
say how many rows of each table they give and at which byte the file ends:
`counts` and `fault` in Python, `rows` of each table and `fault` in C.

They refuse the same files at the same byte, with one exception: if the JSON text
of the head or of the report is broken, each may name another byte of that block.
The reader in C takes JSON whose lists and objects are nested at most 512 deep,
the one in Python goes as deep as Python's own `json` does.

The reader in Python is a program as well:

```bash
python3 docker/pineforge_result_file.py run.pfr           # checks the file and says what is in it
python3 docker/pineforge_result_file.py run.pfr trades    # prints that table as CSV
```

With the image it needs no Python of your own. The image runs as a user of its own,
so the file has to be readable for everybody (`chmod a+r run.pfr`):

```bash
docker run --rm -v "$PWD/run.pfr:/in/run.pfr:ro" \
  --entrypoint python3 ghcr.io/pineforge-4pass/pineforge-release:latest \
  /opt/pineforge/bin/pineforge_result_file.py /in/run.pfr
```

The rest of this page, up to the two examples at its end, is for whoever writes a
reader of their own. `tests/fixtures/result_file/` has small files to try it on,
and beside each the values that have to come out.

## Blocks {#result_file_blocks}

All numbers are little-endian. `u8`, `u16`, `u32` and `u64` are whole numbers
without a sign, with so many bits. The file is a row of blocks, and nothing stands
between them. Every block begins like this:

| At byte | Size | What |
| --- | --- | --- |
| 0 | 8 bytes | `PFRESULT` |
| 8 | u16 | the version of this kind of block, 1 today |
| 10 | u16 | flags, 0 today |
| 12 | u32 | `head`: how many bytes stand in front of the content |
| 16 | u64 | `length`: how many bytes the whole block has; the next one begins behind them |
| 24 | u64 | `rows`, from 1 to 65,536 |
| 32 | 8 bytes | `kind`: one to eight small letters from `a` to `z`, filled up with zero bytes |
| 40 | u32 | `columns` |
| 44 | u32 | 0 |
| 48 | u32 for each column | how many bytes it has |

So `head` is 48 + 4 × `columns`. Then come the columns, one behind the other. Their
bytes add up to `length` − `head`.

| `kind` | What the block holds |
| --- | --- |
| `head` | a JSON text that says what is in the file; the first block, and only that one |
| `equity`, `trades`, `series`, `events`, `constant`, `trace`, `hashes`, `trials` | rows of [that table](#result_file_tables) |
| `report` | the report byte for byte as it was printed, a JSON text; at most once, behind an `end` that says that something follows |
| `end` | how many rows there are, and [a check sum](#result_file_end) |

A `head`, a `report` and an `end` have no columns, and `rows` is 1.

**A reader walks over a kind that it doesn't know**, whatever its version and its
flags are. Only the first 40 bytes mean the same in every block, so it looks at no
more than these. There `head` can be anything from 40 to `length`, and `length`
says where the next block begins. A kind that it does know it refuses in another
version or with other flags. So a new kind of block breaks no reader, and a kind
that changes gets a new version.

The optimizer also has study files whose blocks begin with `PFHWARM` and a zero
byte, and with version 2. The fields up to byte 32 are the same. Both readers walk
over these blocks too, and `StudyFile` in Python reads the trials in them.

## The head {#result_file_head}

The head is a JSON text in UTF-8. This is the one of a run with every table that a
run can have; the file has it in one line and without blanks:

```json
{"schema":"pineforge-result","version":1,"run_id":"whole","engine":"2.0.0",
 "tables":{
  "equity":[["time_ms","i64","unix_ms"],["equity","f64?","account_ccy"],["open_profit","f64?","account_ccy"]],
  "trades":[["n","i64",""],["side","str",""],["entry_time","i64","unix_ms"],["exit_time","i64","unix_ms"],
   ["entry_price","f64?","quote_ccy"],["exit_price","f64?","quote_ccy"],["qty","f64?","qty"],
   ["pnl","f64?","account_ccy"],["pnl_pct","f64?","percent"],["max_runup","f64?","account_ccy"],
   ["max_drawdown","f64?","account_ccy"],["commission","f64?","account_ccy"],["entry_bar_index","i64","script_bar"],
   ["exit_bar_index","i64","script_bar"],["open_at_end","bool",""],["entry_incarnation","u64",""],
   ["close_cause","i64",""],["entry_id","str",""],["exit_id","str",""],["exit_comment","str",""],
   ["entry_commission","f64?","account_ccy"]],
  "series":[["row","i64",""],["open_ms","i64?","unix_ms"],["close_ms","i64?","unix_ms"],["v","f64?","",4]],
  "events":[["sequence","u64",""],["output_index","i64",""],["bar_index","i64",""],["bar_open_ms","i64?","unix_ms"],
   ["bar_close_ms","i64?","unix_ms"],["ordinal_in_bar","i64",""],["phase","i64",""],["confirmed","i64",""],
   ["value","f64?",""],["message_hash64","hex64",""],["message","str?",""]],
  "constant":[["c","f64?","",3]],
  "trace":[["timestamp","i64","unix_ms"],["bar_index","i64",""],["name","str",""],["value","f64?",""]],
  "hashes":[["hash","hex64",""]]},
 "origin":{
  "codegen":{"version":"2.0.0",
   "generated_cpp_sha256":"abababababababababababababababababababababababababababababababab",
   "transpiled_from_pine":true},
  "feed":{"canonicalization":"pf-ohlcv-barc-le-v1",
   "source_values_sha256":"cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd"}}}
```

The six keys stand at its beginning, in this order. None of them stands in the
head twice, and no table is named twice. A later version may put more keys behind
the six, and a reader passes over those. It doesn't judge what stands in them or
in `origin`, as long as it is JSON.

- `run_id` is the text of `--run-id`, and `engine` the version of the engine.
- `tables` has the tables of this run, at most 64, and for each column its name,
  its type and its unit. An entry with a fourth member n stands for n columns:
  `["v","f64?","",4]` is `v0`, `v1`, `v2` and `v3`. A table has at most 65,536
  columns. No table is called `head`, `report` or `end`.
- `origin` is an object from the program that ran the strategy; the engine's
  library copies the text and doesn't look into it. `codegen` has the version of
  the converter, the SHA-256 of the strategy's C++ code and whether that came from
  Pine Script, `feed` the SHA-256 of the bars. Without such a program it is `{}`.

| Type | A value is |
| --- | --- |
| `i64` | a whole number with a sign, 64 bits |
| `u64` | a whole number without a sign, 64 bits |
| `hex64` | the same, shown with 16 hexadecimal digits |
| `bool` | 0 or 1 |
| `f64` | a double |
| `str` | a text |

`i64?`, `f64?` and `str?` can miss a value, the others can't.

If the head names a table that a reader doesn't know, the reader says its name and
walks over its blocks. It counts their rows, since the `end` counts them too, and
it doesn't judge how the head describes the columns.

## The tables {#result_file_tables}

| Table | What it has |
| --- | --- |
| `equity` | the points of the account curve |
| `trades` | the trades; those that are still open when the run ends stand last and have `open_at_end`. Most columns are fields of `pf_trade_t`, which the [report schema](@ref report_schema) explains |
| `series` | the values of the plotted series, a row for each bar; `v0` is the first series |
| `events` | the events that the script recorded, with their texts |
| `constant` | one row: the values that hold for the whole run |
| `trace` | the values that the run was asked to trace |
| `hashes` | the state of the broker at each point of the report, as a hash |
| `trials` | the finished trials of a study of the optimizer; the columns are the study's own |

`equity` and `trades` are in the file of every run, even if they have no row.
`series`, `events` and `constant` are there with `--outputs` (`docs/outputs.md`
says what their columns mean), `trace` and `hashes` if the run records them. A
file with `trials` has no other table and no report.

**What isn't kept.** Each table keeps the order of its rows. How the rows of
different tables followed each other in the run isn't kept. The text form,
`--report-sink-format 1`, has them mixed as they came.

## The end and its check sum {#result_file_end}

The content of an `end`:

| Size | What |
| --- | --- |
| u32 | `more`: 1 if something follows, else 0 |
| u32 | how many tables the head names |
| 16 bytes for each table, in the order of the head | its name in 8 bytes, as in `kind`, and a u64: its rows in the file so far |
| 32 bytes | the check sum |

The check sum is a SHA-256. It is taken over the check sum of the `end` before, if
there is one, and then over every byte behind that one up to its own place. So it
covers the counts of its own block too.

The engine's library writes the head, the rows and an `end`. The program that ran
it adds the `report` and a second `end`. The printed report names the check sum of
the first one. A program that uses the library alone gets a file without a report,
whose only `end` has `more` = 0.

**A file is whole** if its last block is an `end` with `more` = 0, nothing stands
behind it, every check sum is right and the counts are those of the rows.

## Columns {#result_file_columns}

A column is a list of values, and the first byte of a list says how it is encoded.
The writer takes the encoding with the fewest bytes, a reader has to take each of
them. Some encodings hold lists themselves, each with a first byte of its own.
**A list of nothing takes no bytes, not even the first one.**

Every sum and every difference of whole numbers below is taken modulo 2^64.

### Packed numbers {#result_file_packed}

Most encodings use them: whole numbers from 0 to 2^64 − 1 in groups of 128; the
last group may be shorter. A group is one byte `w`, from 0 to 64, and then its
numbers with `w` bits each. The first number begins at the lowest bit of the first
byte, and zero bits fill up the last byte. If `bits` are the bytes behind `w`,
number i of the group, counted from 0, is in Python
`(int.from_bytes(bits, "little") >> (i * w)) & ((1 << w) - 1)`. A group with `w` = 0
is that one byte, and all its numbers are 0. No numbers take no bytes.

**Zigzag** makes a number without a sign from one with a sign: 2x if x is 0 or
more, else −2x − 1. So 0, −1, 1 and −2 become 0, 1, 2 and 3.

### Whole numbers {#result_file_integers}

`i64`, `u64`, `hex64` and `bool`. A missing `i64?` is −2^63.

| First byte | What follows |
| --- | --- |
| 0, plain | 8 bytes for each value |
| 1, offset | 8 bytes: `base`; packed: (value − `base`) of each value |
| 2, steps | 8 bytes: the first value; 8 bytes: `base`; packed: (step − `base`) of each step from one value to the next, one less than there are values |
| 3, steps of steps | 8 bytes: the first value; 8 bytes: the first step, 0 if there is only one value; packed: the zigzag of (step − the step before it) for each further step, two less than there are values |

### Doubles {#result_file_doubles}

A missing `f64?` has the bits `7ff8000000000000`. A value that isn't finite is
missing too, as the text form writes `null` for it.

| First byte | What follows |
| --- | --- |
| 0, plain | 8 bytes for each value |
| 4, decimal | a whole number and a power of ten for each value |
| 5, sum | the value of another column and a base that seldom changes |

**Decimal** is for prices, quantities and other numbers with few digits:

1. u8 `k`, from 0 to 22.
2. u32: how many values are missing. If that isn't 0, packed: for each row 1 if its
   value is missing, else 0. All that follows is for the other rows alone.
3. A list of whole numbers with a sign, encoded as 1, 2 or 3: `s` of each row, more
   than −2^53 and less than 2^53.
4. Packed: the zigzag of (the bits of the value − the bits of `s` / 10^k), both
   taken as whole numbers with a sign. A reader divides `s` by 10^k and adds this
   difference to the bits of the result.
5. u32: how many odd values there are, and for each a u32: its place among the rows
   of step 3, counted from 0, and 8 bytes: the value. The places rise. At such a
   place this value counts, not the one of steps 3 and 4.

**Nothing is rounded here.** Each value is stored bit for bit: `s` and 10^k are
doubles without an error, so every machine gets the same double from the division,
and step 4 has the difference between that one and the value. A file that is read
back gives the same doubles as the report.

**Sum** is for the equity, which is the open profit and a base. That base changes
only where a trade fills:

1. u32: the number of the other column in this block, counted from 0. That one is
   plain or decimal.
2. u32: how many times a base begins, at least 1 and at most `rows`.
3. A list of whole numbers: the rows at which a base begins. The first is 0, and
   they rise.
4. A list of doubles, plain or decimal: these bases. None is missing.
5. Packed, for each row in which the other column has a value: the zigzag of (the
   bits of the value − the bits of the sum), as in step 4 above. The sum is one
   addition of two doubles, the base and the other column's value.

A value is missing exactly where it is missing in the other column.

### Texts {#result_file_texts}

UTF-8, always with the first byte 6. Then:

1. u32 `n`: how many texts follow, at most `rows`.
2. A list of whole numbers: how many bytes each text has.
3. The texts, one behind the other.
4. Packed, for each row: 0 if its text is missing, else the number of its text,
   counted from 1.

## What a reader refuses {#result_file_refusals}

Everything that isn't exactly as this page says:

- a file without a head or with a second one, a block of a table that the head
  doesn't name, a byte behind the last `end`;
- a length that goes beyond the file, 0 rows or more than 65,536, columns that don't
  add up to their block, a byte that is left over in a column;
- an encoding that is unknown or doesn't fit the type, a `w` above 64, set bits
  where zero bits have to fill up a group, a place or a number out of its range;
- a missing value in a column that can't miss one, a `bool` above 1, a double that
  isn't finite, a text that isn't UTF-8;
- counts that aren't those of the rows, and a wrong check sum.

It says at which byte of the file that is. It never gives a value from a file that
isn't whole, unless it is asked to.

## Two programs that print the trades {#result_file_examples}

Both open `run.pfr` and print for each trade its side, its quantity, the prices at
which it began and ended, and its profit. For `small.pfr` from the folder above that
is:

```text
long 2, 101.25 to 103.5: 4.3362
short 0.137, 103.5 to 104: -0.079871
```

In Python, with the reader beside the program or its folder in `PYTHONPATH`:

```python
import sys

from pineforge_result_file import ResultFile, ResultFormatError

try:
    result = ResultFile("run.pfr")  # checks the whole file
except ResultFormatError as fault:
    sys.exit(f"run.pfr, {fault}")

with result:
    for trade in result.rows("trades"):
        print(f"{trade['side']} {trade['qty']:g}, {trade['entry_price']:g} to {trade['exit_price']:g}: "
              f"{trade['pnl']:g}")
    if result.report:  # what the run printed; a file that the library wrote alone has none
        print("net profit", result.report["summary"]["net_pnl"])
```

In C, built with `cc -std=c99 -I include trades.c -o trades`:

```c
#include <pineforge/result_file.h>
#include <stdio.h>
#include <stdlib.h>

int main(void)
{
    static const char* const  names[4] = {"qty", "entry_price", "exit_price", "pnl"};
    static double             values[4][PF_RESULT_MOST_ROWS]; /* room for one block of rows */
    static pf_result_text_t   texts[PF_RESULT_MOST_ROWS + 1];
    static uint32_t           sides[PF_RESULT_MOST_ROWS];
    static pf_result_column_t side, columns[4];
    static pf_result_block_t  block; /* all zero in front of the first one */
    static pf_result_file_t   file;
    FILE* const               stream = fopen("run.pfr", "rb");

    if (stream == NULL || fseek(stream, 0, SEEK_END) != 0) return 1;
    const size_t size = (size_t)ftell(stream);
    void* const  data = malloc(size);
    rewind(stream);
    if (data == NULL || fread(data, 1, size, stream) != size) return 1;
    if (pf_result_open(&file, data, size) != PF_RESULT_OK) { /* checks the whole file */
        fprintf(stderr, "run.pfr, byte %llu: %s\n", (unsigned long long)file.fault.at, file.fault.what);
        return 1;
    }
    int good = pf_result_find_column(&file, "trades", "side", &side);
    for (int i = 0; i < 4; ++i) good &= pf_result_find_column(&file, "trades", names[i], &columns[i]);
    while (good && pf_result_next_rows(&file, "trades", &block)) {
        good &= pf_result_read_text(&file, &block, &side, texts, sides);
        for (int i = 0; i < 4; ++i) good &= pf_result_read_f64(&file, &block, &columns[i], values[i]);
        for (uint64_t row = 0; good && row < block.rows; ++row)
            printf("%.*s %g, %g to %g: %g\n", (int)texts[sides[row]].size, texts[sides[row]].data, values[0][row],
                   values[1][row], values[2][row], values[3][row]);
    }
    return good ? 0 : 1;
}
```
