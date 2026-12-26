# Binary bar input

This page describes the `run_json.py` input contract, implemented by
`load_bars_bin` docker/run_json.py:1773 and `convert_csv` docker/pf_bars.py:296.

## 1. Record layout, companions and verification

The format name is `pf_bar_t/v1` (`FORMAT` docker/pf_bars.py:27). A bar file
is **headerless**: there is **no file header, magic, embedded version or count**.
The writer packs only successive records using `BAR_RECORD`
docker/pf_bars.py:28 and `bars.append` docker/pf_bars.py:348; the loader
reads the first timestamp at byte 40 (`first_ts` docker/run_json.py:1792).
The sidecar carries the versioned format identifier (`FORMAT`
docker/pf_bars.py:147).

Each record is exactly **48 bytes**, Python struct format `<5dq`: five
little-endian IEEE-754 binary64 values followed by one little-endian signed
64-bit integer. Widths and offsets below follow `BAR_RECORD`
docker/pf_bars.py:28; the ctypes mirror is `BarC` docker/run_json.py:1152.

| Field order | C field / type | Width (bytes) | Offset within record (bytes) | C declaration |
|---|---|---:|---:|---|
| 1 | `open`, `double` | 8 | 0 | `open` include/pineforge/pineforge.h:151 |
| 2 | `high`, `double` | 8 | 8 | `high` include/pineforge/pineforge.h:152 |
| 3 | `low`, `double` | 8 | 16 | `low` include/pineforge/pineforge.h:153 |
| 4 | `close`, `double` | 8 | 24 | `close` include/pineforge/pineforge.h:154 |
| 5 | `volume`, `double` | 8 | 32 | `volume` include/pineforge/pineforge.h:155 |
| 6 | `timestamp`, `int64_t`, bar open Unix milliseconds | 8 | 40 | `timestamp` include/pineforge/pineforge.h:156 |

There is no on-disk padding: record `i` starts at byte `48*i`, and every
field boundary is a multiple of 8 (`BAR_RECORD` docker/pf_bars.py:28).
The reader maps the whole file at offset zero (`mmap.mmap`
docker/run_json.py:1695), then constructs the native ctypes array at that
offset (`from_buffer` docker/run_json.py:1803). Its host-layout gate requires
little-endian byte order and `sizeof(BarC) == 48`; it **refuses a big-endian
host**, rather than swapping bytes (`byteorder` docker/run_json.py:1787).
That gate checks size and byte order, not a separate numeric alignment value;
the mirror uses the normal ctypes structure layout (`_fields_`
docker/run_json.py:1153).

The authoritative count is `fstat(file).st_size / 48`, checked before
mapping (`bar_count` docker/run_json.py:1691; `count` docker/pf_bars.py:105).
The size must be a multiple of 48, count must be nonzero, and the maximum is
`2**31 - 1` (`BAR_RECORD` docker/pf_bars.py:103; `count`
docker/pf_bars.py:106; `MAX_COUNT` docker/pf_bars.py:30).
The sidecar count must agree; it does not determine the mapping's length
(`check_sidecar` docker/run_json.py:1794).

| File for bars named `feed.bin` | Contents and requirement | Source |
|---|---|---|
| `feed.bin` | The 48-byte records above; a regular file is required. | `S_ISREG` docker/run_json.py:1688 |
| `feed.close.bin` | Required for a binary extra feed, unused for a binary chart. Headerless `<q>` records: one signed little-endian int64 close time in Unix milliseconds per bar, at byte `8*i`. Total size must equal `8*count`. | `close_path` docker/pf_bars.py:76; `CLOSE_RECORD` docker/pf_bars.py:29; `check_close_size` docker/pf_bars.py:113; `close_map` docker/run_json.py:1795 |
| `feed.bin.json` | Required UTF-8 JSON object for both chart and feed. The writer emits sorted keys, compact separators, ASCII escapes and one trailing LF. | `sidecar_path` docker/pf_bars.py:72; `read_sidecar` docker/pf_bars.py:126; `sidecar_bytes` docker/pf_bars.py:169 |

Naming is exact: the sidecar name **appends** `.json` (`sidecar_path`
docker/pf_bars.py:72); the close name **replaces the last suffix** with
`.close.bin` (`with_suffix` docker/pf_bars.py:77). For example,
`feed.1.bin` has `feed.1.bin.json` and `feed.1.close.bin`.

These are all keys emitted by the converter (`metadata`
docker/pf_bars.py:364; `close_sha256` docker/pf_bars.py:368). The reader
checks the following contract:

| Sidecar key | JSON type / writer value | Reader check and source |
|---|---|---|
| `format` | String, `"pf_bar_t/v1"` | Exact equality to `FORMAT` docker/pf_bars.py:147. |
| `record_size` | Integer, `48` | Actual `int`, excluding boolean, equal to `BAR_RECORD.size`: `record_size` docker/pf_bars.py:148; `BAR_RECORD` docker/pf_bars.py:149. |
| `symbol` | String, exact `--symbol` text | String only; no comparison to chart or feed-index identity: `symbol` docker/pf_bars.py:150. |
| `tf` | String, canonical timeframe | Must match the canonical regex, but is not compared to the index timeframe or `--input-tf`: `tf` docker/pf_bars.py:151; `_TF_RE` docker/pf_bars.py:152. |
| `count` | Integer, number of bars | Actual `int`, excluding boolean, equal to the size-derived count: `count` docker/pf_bars.py:154; `type` docker/pf_bars.py:153. |
| `first_ts` | Integer, first bar's open timestamp | Actual `int`, excluding boolean, equal to the timestamp read at byte 40: `first_ts` docker/run_json.py:1792; `first_ts` docker/pf_bars.py:154. |
| `last_ts` | Integer, last bar's open timestamp | Actual `int`, excluding boolean, equal to the timestamp at `48*(count-1)+40`: `last_ts` docker/run_json.py:1793; `last_ts` docker/pf_bars.py:155. |
| `sha256` | String, 64 lowercase hexadecimal characters | Shape checked in both modes; byte digest compared in full mode: `_SHA_RE` docker/pf_bars.py:45; `sha256` docker/pf_bars.py:156; `sha256` docker/pf_bars.py:162. |
| `close_sha256` | String, 64 lowercase hexadecimal characters; emitted only for feeds | Required and shape checked for feeds in both modes; compared in full mode: `close_sha256` docker/pf_bars.py:159; `close_sha256` docker/pf_bars.py:164. |

Extra sidecar keys are not rejected, and `symbol` may be an empty string;
`check_sidecar` checks the listed values without an exact-key-set or
nonempty-symbol test (docker/pf_bars.py:137). A chart does not require or
check `close_sha256` (`feed` docker/pf_bars.py:158).

Let `B[i]` be the exact 48 bytes of bar `i`, and `C[i]` its exact 8 close
bytes. The `+` below means byte concatenation in file/record order:

| Digest | Exact SHA-256 input | Source |
|---|---|---|
| Sidecar `sha256` | Entire bar file, `B[0] + ... + B[count-1]`, with **no prefix**, CSV bytes, metadata or count added. | `hasher` docker/pf_bars.py:235; `hasher.update` docker/pf_bars.py:246; `plain.update` docker/run_json.py:1735 |
| Sidecar `close_sha256` | Entire close file, `C[0] + ... + C[count-1]`, with no prefix. | `closes.append` docker/pf_bars.py:350; `close_hash.update` docker/run_json.py:1740 |
| Chart `source_values_sha256` provenance | ASCII bytes `pineforge:ohlcv:barc-le:v1`, then one NUL byte, then the entire bar file. | `SOURCE_VALUES_PREFIX` docker/pf_bars.py:33; `source` docker/run_json.py:1721; `source.update` docker/run_json.py:1737 |
| Feed `source_values_sha256` provenance | ASCII bytes `pineforge:symbol-feed:barc-close-le:v1`, then one NUL byte, then `B[0] + C[0] + B[1] + C[1] + ...`. This is interleaved, not bar-file bytes followed by close-file bytes. | `SYMBOL_VALUES_PREFIX` docker/pf_bars.py:34; `source.update` docker/run_json.py:1762; `source.update` docker/run_json.py:1763 |

| `--verify-bin` value | Behavior | Source |
|---|---|---|
| `full` (default) | Checks sidecar metadata, bar-file digest and, for feeds, close-file digest. | `ap` docker/run_json.py:5296; `plain` docker/run_json.py:1722; `close_hash` docker/run_json.py:1723; `check_sidecar` docker/run_json.py:1797-1798 |
| `sidecar` | Checks metadata and digest-string shapes, but skips both digest comparisons. Still maps and scans every record and computes provenance. | `_scan_bar_maps` docker/run_json.py:1712; `sha256` docker/pf_bars.py:161; `close_sha256` docker/pf_bars.py:163 |

Both modes require finite OHLC prices, volume that is nonnegative or NaN
(infinity refused), and strictly increasing open timestamps (`isfinite`
docker/run_json.py:1743-1744; `check_order` docker/run_json.py:1748;
`timestamp` docker/run_json.py:1756).
A feed additionally requires both times within inclusive
`[-9007199254740991, 9007199254740991]`, `open[i] < close[i]`, and,
except for the last bar, `close[i] <= open[i+1]` (`STAMP_MAX`
docker/pf_bars.py:31; `abs` docker/run_json.py:1752; `previous_close`
docker/run_json.py:1758; `previous_close` docker/run_json.py:1768).
Chart timestamps go down to the int64 minimum; the chart branch does not
apply the feed's safe-integer bound (`check_order` docker/run_json.py:1747-1748).
Neither takes times in another unit than milliseconds: one behind the year
2099, or all of them where they are seconds (`check_stamps`
docker/pf_bars.py:457).

## 2. Multi-feed index (`--symbol-feeds`)

The following example uses the keys read by `_read_symbol_index`
docker/run_json.py:3348, `_index_chart_path` docker/run_json.py:3375 and
`_load_index_feeds` docker/run_json.py:3435:

```json
{
  "chart": {
    "symbol": "EXAMPLE:CHART",
    "tf": "1",
    "file": "chart.EXAMPLE_CHART.1.bin"
  },
  "symbols": {
    "EXAMPLE:FEED": {
      "syminfo": {"mintick": 0.01},
      "feeds": {
        "1": "feed.EXAMPLE_FEED.1.bin",
        "1D": "feed.EXAMPLE_FEED.1D.csv"
      }
    }
  }
}
```

| Location | Exact shape / interpretation | Source |
|---|---|---|
| Root | JSON object with required `symbols` object; `{}` is a valid symbols object. Duplicate JSON keys at any nesting level are refused. `chart` and `own_feeds` are read too (below); other root keys are not rejected by the parser. | `symbols` docker/run_json.py:3348-3351; `unique` docker/run_json.py:3330-3337; `json.loads` docker/run_json.py:3339 |
| `chart` | Optional object with **exactly** `symbol`, `tf`, `file`. `symbol` must be a string; `tf` must be accepted by the converter's timeframe validator; `file` must be a nonempty filename ending in lowercase `.bin`. | `chart` docker/run_json.py:3358-3361; `endswith` docker/run_json.py:3362; `canonical_timeframe` docker/run_json.py:3367 |
| `chart.symbol`, `chart.tf` | The parser checks the types and spelling above and returns only the file path. It does not use these fields to set chart syminfo or `--input-tf`, or compare them with the sidecar. | `_index_chart_path` docker/run_json.py:3355; `index_path` docker/run_json.py:3370; `input_tf` docker/run_json.py:5393 |
| `symbols.<symbol>` | Object allowing only `syminfo` and `feeds`; both optional. `feeds` defaults to `{}` and must be an object. Symbol keys are exact UTF-8 text: nonempty, at most 256 characters, no characters below U+0020. | `entry` docker/run_json.py:3458; `feeds` docker/run_json.py:3462; `load_group` docker/run_json.py:3422-3425; `_symbol_text` docker/run_json.py:3118-3125; `_SYMBOL_KEY_MAX` docker/run_json.py:3079 |
| `symbols.<symbol>.feeds` | Object mapping timeframe strings to nonempty filename strings. Two keys canonicalizing to the same timeframe are refused. | `symbol_timeframe` docker/run_json.py:3133; `canonical` docker/run_json.py:3434-3438; `_file_name_ok` docker/run_json.py:3439 |
| `symbols.<symbol>.syminfo` | Omitted or null means no facts. The object can be flat or wrapped in `{"syminfo": {...}}`. Checked text keys are `tickerid` (installed as `canonical`), `type`, `country`, `timezone`, `session`, `regular_hours`, `extended_hours`, `currency` and `pro_name`. `session` is the local hours; their kind goes into `session_kind`. `regular_hours` and `extended_hours` are the hours behind the two words of `time()`. Each of the three may have up to 65536 characters, every other checked text up to 256. `mintick` and `pointvalue` each take a positive finite JSON number, excluding booleans. After these comes every other text and finite number of the object, and of a `syminfo_metadata` object in it, each under its own name. A fact that is missing, null or an empty string is skipped, and so is a boolean, a list or an object under a name that is not checked. If present, `session_corrections` and `session_holidays` must be arrays. | `_symbol_facts` docker/run_json.py:3281; `si` docker/run_json.py:3287; `_SYMBOL_FACT_KEYS` docker/run_json.py:3082-3086; `_SYMBOL_HOURS_MAX` docker/run_json.py:3080; `value` docker/run_json.py:3293-3295; `ok` docker/run_json.py:3298-3299; `_session_rows` docker/run_json.py:3263-3267 |
| `own_feeds` | Optional root object, new in 2.0.0: timeframe strings to filenames for the chart instrument's own higher-timeframe bars, with no symbol and no `syminfo`. Its files follow the rules of `symbols.<symbol>.feeds` (`.bin` or CSV) and count toward `--max-symbol-feeds`. When their bars close isn't asked, so a week may be shorter behind a day off. Bars of another timeframe are refused, such as hours under the name `1D`. Requests on the chart's instrument at those timeframes take these bars instead of the aggregate of the chart's bars, and the report records them. | `own_feeds` docker/run_json.py:3463; `load_group` docker/run_json.py:3464; `other_timeframe` docker/pf_bars.py:1016; `strategy_set_native_security_feed` docker/run_json.py:3552 |
| Limits | Default no limit. `--max-symbol-feeds N` bounds both symbols and total extra feeds; unset or `0` is unlimited, positive integers set a limit, and other values are usage errors. Inventory bytes are independently set by `--max-inventory-bytes N`. | `max_symbol_feeds` docker/run_json.py:3417; `total` docker/run_json.py:3428-3429 |

Relative chart and feed filenames resolve against the **index's directory**,
not the current working directory (`index_path` docker/run_json.py:3390;
`index_path` docker/run_json.py:3463). Absolute filenames and `..` are not
prohibited by those joins. Filename validation rejects NUL and names that
`os.fsencode` cannot encode; it imposes no basename-only rule or symbol-name
escaping convention (`_file_name_ok` docker/run_json.py:3125-3135).

Timeframe spelling is a string matching
`[1-9][0-9]{0,4}` (1..99999 whole minutes), or
`[1-9][0-9]{0,3}[DWMS]` (1..9999 days/weeks/months/seconds).
Bare `D`, `W`, `M`, `S` canonicalize to `1D`, `1W`, `1M`, `1S`.
No leading zero, lowercase unit or surrounding whitespace is accepted
(`_SYMBOL_TF_RE` docker/run_json.py:3098; `symbol_timeframe`
docker/run_json.py:3153-3163; `canonical_timeframe` docker/pf_bars.py:57).
The sidecar must already use the canonical spelling (`_TF_RE`
docker/pf_bars.py:152).

If an index chart and `--ohlcv-bin` are both supplied, they must name the
same file: resolved path equality is tried first, then `os.path.samefile`
(`same` docker/run_json.py:3400; `samefile` docker/run_json.py:3403).
The loader accepts CSV and binary feed paths, choosing the binary reader by
`suffix` docker/run_json.py:3467.
The example above `SYMBOL_FEED_CANONICALIZATION` docker/run_json.py:3092-3096
shows only CSV feeds, and the invalid-path error says “CSV file”
(`SymbolFeedsError` docker/run_json.py:3460-3462). The loader checks for
a lowercase `.bin` suffix (`suffix` docker/run_json.py:3467) and maps
those feeds with `load_bars_bin` docker/run_json.py:3468.

## 3. CSV/binary selection and mixed requests

| Input location | Selection rule | Source |
|---|---|---|
| Explicit chart `--ohlcv PATH` | **Flag**, not extension detection: calls the CSV loader even if PATH ends in `.bin`. | `ohlcv` docker/run_json.py:5221; `load_bars` docker/run_json.py:4763 |
| Explicit chart `--ohlcv-bin PATH` | **Flag**, not extension detection: calls the binary loader without requiring a particular suffix on PATH. Companion names still follow section 1. | `ap` docker/run_json.py:5294; `load_bars_bin` docker/run_json.py:4761 |
| Index `chart.file` | **Extension restriction**: must end with case-sensitive `.bin`; it becomes the binary chart source when no explicit binary chart overrides it with the same file. | `endswith` docker/run_json.py:3382; `binary` docker/run_json.py:3408; `ohlcv_bin` docker/run_json.py:3412 |
| Each extra-feed path | **Extension only**: exact `Path.suffix == ".bin"` maps a binary feed; anything else, including `.BIN`, uses the CSV feed loader. | `suffix` docker/run_json.py:3467; `_load_symbol_feed` docker/run_json.py:3471 |

A binary chart with CSV extra feeds is allowed; so are a CSV chart with
binary extra feeds and an index containing both feed formats. Both lend another
symbol's rows to the engine with the borrowed setter; a library without that
setter copies CSV rows (`setter` docker/run_json.py:3567). The existing
empty-feed example explicitly runs a
binary index chart with a header-only CSV extra feed
(`test_zero_bar_feed_stays_a_header_only_csv_in_a_binary_index`
tests/test_run_json_bin.py:330). A binary feed needs the library
export `strategy_set_symbol_feed_borrowed_v1`; absence is
`symbol_feeds_refused` with reason `library_without_symbol_feeds`
(`missing` docker/run_json.py:3536-3540; `SymbolFeedsError`
docker/run_json.py:3541-3544).

| Request | Refusal / behavior | Source |
|---|---|---|
| `--ohlcv` and `--ohlcv-bin` together | `run_request_invalid`, `args.option = "ohlcv_bin"`. | `_request_invalid` docker/run_json.py:5391 |
| `--ohlcv` plus an index containing `chart` | `run_request_invalid`, `args.option = "ohlcv"`. | `_request_invalid` docker/run_json.py:3398 |
| Explicit binary chart differs from index chart | `run_request_invalid`, `args.option = "ohlcv_bin"`. | `_request_invalid` docker/run_json.py:3407 |
| Selected-window mode with `--ohlcv-bin` or an index chart | The range takes the binary chart as a run without one does. `report_window.feed.source_bytes_sha256` is the hash of the binary file. | `_resolve_chart_source` docker/run_json.py:4797; `_load_chart` docker/run_json.py:4801 |
| Selected-window mode with binary extra feeds | Execution loads the feeds and installs them with the borrowed setter. Validation alone returns before loading them. | `validation_only` docker/run_json.py:4849-4851; `_run_symbol_feeds` docker/run_json.py:4852; `install_symbol_feeds` docker/run_json.py:4888; `setter` docker/run_json.py:3567-3568 |

Selected-window selection includes a report policy, any window option or
`--validate-window-only` (`_selected_requested` docker/run_json.py:4429-4435).
The refusals above use the ordinary request code, not a window-specific
code (`_request_invalid` docker/run_json.py:4193-4195). The catalog names
`run_request_invalid` docker/run_failure_codes.json:1730 and includes the
option `ohlcv_bin` docker/run_failure_codes.json:1755.
These request refusals exit 1 and write one JSON line to the report channel
(stdout by default: `exit_status` docker/run_json.py:4193;
`_write_run_failure` docker/run_json.py:5175-5176; `write_failure`
docker/run_json.py:10050; `stdout` docker/run_json.py:9093-9095).

This selection contract belongs to `run_json.py`. The container entrypoint
still sets `OHLCV` to `/in/ohlcv.csv` (subject to its input-directory prefix)
and invokes `--ohlcv`; renaming its mount alone does not switch routes
(`OHLCV` docker/entrypoint.sh:148; `OHLCV` docker/entrypoint.sh:1198).

## 4. HPO

The optimizer is `pineforge-hpo`, in its own repository. It has read binary
chart bars since 1.7.0: `pineforge-hpo-native run` takes `--ohlcv-bin` in place
of `--ohlcv`, and a study's dataset takes `ohlcv_bin` in place of `ohlcv`. It
maps the file read-only and by default checks the sidecar and the file's
SHA-256; `--verify-bin sidecar`, or `verify_bin` on the dataset, skips only the
digest comparison. Its `--symbol-feeds` index takes CSV feeds only.

## 5. CSV-to-binary converter

The exact CLI forms are below; this subcommand requires no `--so`.
Dispatch and arguments are implemented by `_csv2bin_main` docker/run_json.py:5166,
`mode` docker/run_json.py:5130-5132 and `parser` docker/run_json.py:5133-5136.

```sh
python3 docker/run_json.py csv2bin --chart --symbol SYMBOL --tf TF IN.csv OUT.bin
python3 docker/run_json.py csv2bin --feed --symbol SYMBOL --tf TF IN.csv OUT.bin
```

Exactly one of `--chart` / `--feed` is required; abbreviations are disabled
(`allow_abbrev` docker/run_json.py:5129; `mode` docker/run_json.py:5130).
Chart mode writes bars and sidecar; feed mode also writes the close companion
(`bars` docker/pf_bars.py:329; `closes` docker/pf_bars.py:333;
`sidecar_bytes` docker/pf_bars.py:371). The explicit output path is used
without a suffix check (`output_path` docker/pf_bars.py:308).
The optional naming helper produces
`chart.<escaped-symbol>.<canonical-tf>.bin` or
`feed.<escaped-symbol>.<canonical-tf>.bin`, replacing each UTF-8 byte outside
ASCII letters, digits, `.`, `_`, `-` with `_`; it is not imposed on explicit
paths (`token` docker/pf_bars.py:68; `canonical_timeframe`
docker/pf_bars.py:69).

| CSV property | Chart (`--chart`) | Feed (`--feed`) | Source |
|---|---|---|---|
| Encoding/parser | UTF-8; a byte order mark in front of the names is taken off. | Same. | `_csv_rows` docker/pf_bars.py:174; `encoding` docker/pf_bars.py:178; `price_rows` docker/pf_bars.py:179 |
| Column names | Required `timestamp,open,high,low,close`; optional `volume`; case-sensitive. | Required `timestamp,open,high,low,close`; optional `volume,time_close`. | `values` docker/pf_bars.py:201; `row.get` docker/pf_bars.py:202; `missing` docker/pf_bars.py:182; `row.get` docker/pf_bars.py:195; `row.get` docker/pf_bars.py:197 |
| Column order / extras | Named lookup permits reordered columns and ignores extras. | Same. | `row` docker/pf_bars.py:201; `row` docker/pf_bars.py:194 |
| Open timestamp | Parsed by Python `int()`, Unix milliseconds, inclusive `[-2**63, 4102444799999]`: the end of 2099. | Parsed by `int()`, Unix milliseconds, inclusive `[-(2**53-1), 4102444799999]`; its close must lie in `[-(2**53-1), 2**53-1]`. | `int` docker/pf_bars.py:202; `values` docker/pf_bars.py:210; `timestamp` docker/pf_bars.py:193; `STAMP_MAX` docker/pf_bars.py:219; `StampUnits` docker/pf_bars.py:391 |
| OHLC / volume | OHLC parsed by `float()` and finite; volume parsed by `float()`, nonnegative or NaN, never infinity; missing/empty/whitespace volume becomes NaN. | Same. | `float` docker/pf_bars.py:201; `isfinite` docker/pf_bars.py:212; `isinf` docker/pf_bars.py:213; `volume` docker/pf_bars.py:196 |
| Close timestamp | No close companion; `time_close` is ignored. | Nonempty `time_close` is parsed by `int()`; missing/empty/whitespace derives close from open and canonical `--tf`. | `close` docker/pf_bars.py:203; `cell` docker/pf_bars.py:197; `close` docker/pf_bars.py:198; `bar_close_ms` docker/pf_bars.py:218 |
| Ordering | Opens must strictly increase. | Opens must strictly increase, each close must be after its open and no later than the next open; final close must be after final open. | `check_order` docker/pf_bars.py:344; `_feed_pair_error` docker/pf_bars.py:284; `previous` docker/pf_bars.py:354 |
| Empty input | Refused as `empty`, including a zero-byte chart. | Header-only feed refused as `empty`; a zero-byte feed lacks required columns. | `first` docker/pf_bars.py:314; `BarsError` docker/pf_bars.py:316; `missing` docker/pf_bars.py:184 |

A file with a row that has fewer cells than the header has names, or a text
behind the header's last cell, is refused (`RowCells` docker/pf_bars.py:532).
The volume may be missing in every row, if its name is the last one.

A file whose times are in another unit than milliseconds is refused, not
converted (`StampUnits` docker/pf_bars.py:391).
So is one that writes a day alone, as 20251201 (`eight_digits`
docker/pf_bars.py:467).
There is no ISO-date parsing or sorting in
`_csv_rows` docker/pf_bars.py:174. Integer fields use `int()`, so fractional
or scientific notation is not converted to integer milliseconds
(`timestamp` docker/pf_bars.py:193; `int` docker/pf_bars.py:202).
The numeric checks do not enforce positive prices or OHLC relationships
(`isfinite` docker/pf_bars.py:212); negative zero and the NaN bits produced
by parsing are packed without normalization (`pack_into`
docker/pf_bars.py:240). A run judges prices of 0, and rows whose high and low
don't hold the open and the close, when it loads the file, as CSV or as binary
(`OddRows` docker/pf_bars.py:892).

Derived closes add `n*60000` for minutes, `n*1000` for seconds,
`n*86400000` for days or `n*604800000` for weeks (`open_ms`
docker/pf_bars.py:89). Months use UTC calendar-month addition, clamp the day
to the destination month's length and retain milliseconds; a calendar
overflow returns `None` and is refused by the range check (`datetime`
docker/pf_bars.py:92; `day` docker/pf_bars.py:95; `opened.replace`
docker/pf_bars.py:96; `STAMP_MAX` docker/pf_bars.py:219).
This fallback takes no session calendar; explicit `time_close` encodes a
session end (`bar_close_ms` docker/pf_bars.py:80; `close`
docker/pf_bars.py:198).

**Determinism:** yes, for the same valid CSV bytes, mode, exact symbol and
canonical timeframe in the same parsing environment, successful conversion
produces the same bar bytes, optional close bytes and sidecar bytes. There
are no output-path or wall-clock fields in `metadata`
docker/pf_bars.py:364; packing uses `pack_into` docker/pf_bars.py:240 and
serialization uses `sidecar_bytes` docker/pf_bars.py:169.
CSV bytes **alone** are insufficient to identify the whole output:
changing symbol/timeframe changes metadata, and changing the timeframe can
change derived closes (`tf` docker/pf_bars.py:307; `tf`
docker/pf_bars.py:365; `bar_close_ms` docker/pf_bars.py:218).

**Publication:** the CLI uses the default `fresh_private_directory=False`
of `convert_csv` docker/pf_bars.py:296 (`convert_csv`
docker/run_json.py:5139-5140). The parent directory must exist;
the converter opens it rather than creating it (`os.open`
docker/pf_bars.py:272).

| Step | Exact operation | Source |
|---|---|---|
| Precheck | Checks all three final names, including the unused chart-close name, before writing. Existing regular files may be replaced; nonregular names, including symlinks, are refused by `lstat`/`S_ISREG`. Timeframe validation and reading the first CSV row also precede publication. | `paths` docker/pf_bars.py:310; `_precheck` docker/pf_bars.py:312; `lstat` docker/pf_bars.py:258; `S_ISREG` docker/pf_bars.py:261; `first` docker/pf_bars.py:314 |
| Remove old commit record | After those checks and the first row, unlinks the old sidecar if present and fsyncs the directory. An earlier refusal can leave the previous generation intact. | `unlink` docker/pf_bars.py:322; `directory.sync` docker/pf_bars.py:326 |
| Stage | Fixed temporary names: `OUT.bin.tmp`, `OUT.close.bin.tmp` for feeds, and `OUT.bin.json.tmp`. One writer must own those names; no locking or unique-generation-name allocation is present. | `bar_tmp` docker/pf_bars.py:328; `close_tmp` docker/pf_bars.py:332; `sidecar_tmp` docker/pf_bars.py:369 |
| Publish data | Flushes/fsyncs the bar temp, replaces the bar file, then fsyncs the directory; repeats for the feed-close file. | `sync` docker/pf_bars.py:249; `bars.sync` docker/pf_bars.py:357; `os.replace` docker/pf_bars.py:358; `directory.sync` docker/pf_bars.py:359; `closes.sync` docker/pf_bars.py:361; `os.replace` docker/pf_bars.py:362; `directory.sync` docker/pf_bars.py:363 |
| Publish sidecar last | Writes canonical JSON to its temp, flushes/fsyncs it, replaces the sidecar, then fsyncs the directory. These are individual atomic replacements, not a single atomic replacement of the file set. | `sidecar_bytes` docker/pf_bars.py:371; `fsync` docker/pf_bars.py:373; `os.replace` docker/pf_bars.py:374; `directory.sync` docker/pf_bars.py:375 |
| Python-only fresh-directory mode | `fresh_private_directory=True` refuses any existing final name and omits directory fsync; file fsync remains. No CLI flag enables it. | `fresh` docker/pf_bars.py:261; `fresh` docker/pf_bars.py:271; `fd` docker/pf_bars.py:276; `fsync` docker/pf_bars.py:252; `convert_csv` docker/run_json.py:5139-5140 |

Failures can leave partial `.tmp` files or already-replaced data files;
`convert_csv` has no rollback or temp cleanup (docker/pf_bars.py:296).
Its docstring says “On refusal no sidecar is published” (comment's
`sidecar` docker/pf_bars.py:305), but the code renames the sidecar **before**
the last directory sync (`os.replace` docker/pf_bars.py:374;
`directory.sync` docker/pf_bars.py:375). If that sync raises, the CLI can
report `io` with a sidecar already present (`BarsError`
docker/pf_bars.py:378). The comment is therefore stronger than the code.

| Converter result | Exit / output / code | Source |
|---|---|---|
| Success | Exit 0; no stdout/stderr success record. | `_csv2bin_main` docker/run_json.py:5118; `return` docker/run_json.py:5151 |
| Usage error | Exit 2; one JSON failure line on stderr, empty stdout; `run_request_invalid`, `args.option = "arguments"`. | `RunFailure` docker/run_json.py:5124-5125; `sys.stderr.write` docker/run_json.py:5142-5144 |
| Chart input/output refusal | Exit 2; same stderr framing; `chart_bars_unreadable`, `args.reason`. Converter reasons: `io`, `columns`, `value`, `empty`, `count`, `order`, `timeframe_invalid`. | `code` docker/pf_bars.py:53; `_csv_rows` docker/pf_bars.py:174; `check_order` docker/pf_bars.py:119; `canonical_timeframe` docker/pf_bars.py:57; `BarsError` docker/pf_bars.py:316; `BarsError` docker/pf_bars.py:347 |
| Feed input/output refusal | Exit 2; same stderr framing; `symbol_feeds_refused`, `args.reason`. Converter reasons: `feed_columns_missing`, `feed_value_not_number`, `feed_value_invalid`, `feed_time_out_of_range`, `feed_not_increasing`, `feed_close_time_invalid`, `feed_unreadable`, `feed_not_utf8_csv`, `empty`, `count`, `io`, `timeframe_invalid`. | `code` docker/pf_bars.py:53; `_csv_rows` docker/pf_bars.py:174; `_feed_pair_error` docker/pf_bars.py:284-292; `BarsError` docker/pf_bars.py:355; `BarsError` docker/pf_bars.py:378; `return` docker/run_json.py:5144 |
| Unexpected exception | Exit 1; one stderr JSON failure line, `harness_internal_error`. | `sys.stderr.write` docker/run_json.py:5146-5150 |

Failure JSON uses `engine`, `error`, `code`, `args` (`doc`
docker/run_json.py:898; `code` docker/run_json.py:901; `args`
docker/run_json.py:902). The catalog entries are `chart_bars_unreadable`
docker/run_failure_codes.json:60, `symbol_feeds_refused`
docker/run_failure_codes.json:2404 and `run_request_invalid`
docker/run_failure_codes.json:1730. Shared binary-reader helpers additionally
refuse malformed file `size`, metadata/digests as `sidecar`, and a bad feed
companion as `close_file` (`bar_count` docker/pf_bars.py:101;
`check_sidecar` docker/pf_bars.py:137; `check_close_size`
docker/pf_bars.py:113).

The existing `docker/run_json_pfbar_test.py` contains the following checks.
This is a read of their assertions, not a new execution/pass verdict:

| Existing coverage | Named checks |
|---|---|
| Exact chart bytes, feed-close bytes and canonical sidecar | `test_csv2bin_chart_cli` docker/run_json_pfbar_test.py:78; `test_csv2bin_feed_cli_and_exact_sidecar` docker/run_json_pfbar_test.py:89; `test_layout_is_headerless_48_bytes_and_little_endian` docker/run_json_pfbar_test.py:183 |
| Symbol text, timeframe canonicalization, signed zero and NaN bits | `test_symbol_is_the_exact_lake_string_and_sidecar_is_canonical_ascii` docker/run_json_pfbar_test.py:193; `test_timeframe_canonicalization_matches_run_json` docker/run_json_pfbar_test.py:212; `test_volume_preserves_zero_sign_and_nan_payload` docker/run_json_pfbar_test.py:237 |
| Column order/BOM, numeric/timestamp domains, close fallback and session closes | `test_chart_reordered_columns_and_extra_column` docker/run_json_pfbar_test.py:297; `test_feed_bom_reordered_columns_and_extra_columns` docker/run_json_pfbar_test.py:344; `test_chart_timestamp_keeps_the_int64_domain` docker/run_json_pfbar_test.py:303; `test_feed_time_range_is_inclusive` docker/run_json_pfbar_test.py:408; `test_shared_close_time_vectors` docker/run_json_pfbar_test.py:508; `test_feed_explicit_session_close_empty_fallback_and_next_open_equality` docker/run_json_pfbar_test.py:514 |
| Refusal framing and validation precedence | `test_cli_refusal_is_exit_two_one_json_line_on_stderr` docker/run_json_pfbar_test.py:109; `test_cli_usage_refusal_is_also_one_json_line` docker/run_json_pfbar_test.py:159; `test_feed_later_first_pass_defect_wins_over_order_or_close` docker/run_json_pfbar_test.py:478 |
| Publication order, fsync, injected rename failures and fresh-directory mode | `test_overwrite_unlinks_old_commit_record_then_fsyncs_each_rename` docker/run_json_pfbar_test.py:577; `test_failed_publication_never_leaves_an_old_sidecar` docker/run_json_pfbar_test.py:607; `test_fresh_private_directory_exemption_preserves_bytes_and_refuses_existing` docker/run_json_pfbar_test.py:558 |
| Size/count/sidecar refusals, streaming identity and corpus identity | `test_size_refusal` docker/run_json_pfbar_test.py:628; `test_count_refusal_and_boundary_without_allocating_large_files` docker/run_json_pfbar_test.py:635; `test_sidecar_contract_mismatch` docker/run_json_pfbar_test.py:675; `test_streaming_crosses_one_mib_buffer_and_matches_the_csv_identity` docker/run_json_pfbar_test.py:708; `test_converted_corpus_source_values_sha256_matches_load_bars` docker/run_json_pfbar_test.py:775 |

The corpus-identity check skips absent/LFS-pointer CSV unless
`PINEFORGE_REQUIRE_PFBAR_CORPUS` is nonempty and not `"0"`, in which case
absence is a failure (`REQUIRE_PFBAR_CORPUS_ENV`
docker/run_json_pfbar_test.py:31; `os.environ`
docker/run_json_pfbar_test.py:737; `pytest.skip`
docker/run_json_pfbar_test.py:740).
The chart CLI test's “today's harness has no csv2bin” docstring is historical
(comment's `csv2bin` docker/run_json_pfbar_test.py:79); the actual dispatch
exists (`_csv2bin_main` docker/run_json.py:5166).

## 6. Release and support detection

Version `1.7.0` introduced `csv2bin` and binary bar input (CHANGELOG.md,
"run_json and CLI" under 1.7.0). The converter writes `BAR_RECORD`
docker/pf_bars.py:28 and the runner maps those records with `load_bars_bin`
docker/run_json.py:1773. Check `bars_bin_version` docker/run_json.py:4751
for support in the installed runner and library.

A caller can query the runner and library it has without supplying bars:

```sh
python3 docker/run_json.py --so LIB --capabilities-json
```

The exact support field already exists: **`capabilities.bars_bin_version`**,
JSON integer **`1`**, emitted by `_capabilities_main`
docker/run_json.py:4738 and `bars_bin_version` docker/run_json.py:4751.
It is added to the base `swr.capabilities_record` document
(`capabilities_record` docker/run_json.py:4745;
`capabilities_record` docker/selected_window_report.py:764).

For selected-window charts, read `capabilities.selected_window_bars_bin_version`
separately. An older runner sets it to `0` even when it supports binary extra
feeds.

| Probe condition / interpretation | Source |
|---|---|
| Loads `LIB` through the normal strategy-library/ABI checks. Constructs no strategy and reads no bar tape in this path. | `load_strategy` docker/run_json.py:4743; `_capabilities_main` docker/run_json.py:4738 |
| Emits `bars_bin_version` only when the host is little-endian, `sizeof(BarC) == 48`, and the library has `strategy_set_symbol_facts`, `strategy_set_symbol_feed` and `strategy_set_symbol_feed_borrowed_v1`. Otherwise the field is absent, not `0` or `false`. | `byteorder` docker/run_json.py:4748; `hasattr` docker/run_json.py:4749; `_SYMBOL_FEED_SETTERS` docker/run_json.py:3107; `bars_bin_version` docker/run_json.py:4751 |
| `bars_bin_version` does not depend on the support for selected windows. | `capabilities_record` docker/run_json.py:4745; `bars_bin_version` docker/run_json.py:4751 |
| Always emits `capabilities.selected_window_bars_bin_version`: `1` when the library takes both selected windows and binary bars, `0` otherwise. | `selected_window_bars_bin_version` docker/run_json.py:4753; `selected_window_bars_bin_version` tests/test_run_json_bin.py:507 |

Version/info surfaces are separate: the C API exposes `pf_version_get`
include/pineforge/pineforge.h:2211 and `pf_version_string`
include/pineforge/pineforge.h:2225. The runner's `engine_version`
docker/run_json.py:1312 collects `version_string`, `major`, `minor`, `patch`,
`commit_sha`; none of those fields is the binary-input feature indicator
(`eng` docker/run_json.py:1315-1316; `eng` docker/run_json.py:1320;
`eng` docker/run_json.py:1323-1325).
The generated version macros include `PINEFORGE_VERSION_STRING`
include/pineforge/version.h.in:14 and `PINEFORGE_VERSION_FULL`
include/pineforge/version.h.in:20. The direct support signals are the
capability fields above.
