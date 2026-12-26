"""pf_bar_t/v1 file contract, streaming CSV writer, and bars out of CSV text (read_csv_bars).

No header: each record is <5dq (OHLCV, open Unix ms), 48 bytes. A feed also has <q closes. The
canonical JSON sidecar is the commit record. Only volume may be NaN; float()'s zero signs and NaN
bits are never rewritten. convert_csv uses two fixed 1 MiB buffers at most. Contract checks are
also exposed for the mapped reader; mapping and engine ownership belong to L2.
"""
from __future__ import annotations

import calendar
import csv
import ctypes
import hashlib
import json
import math
import os
import re
import stat
import struct
import sys
from contextlib import ExitStack, closing, suppress
from datetime import datetime, timedelta, timezone
from itertools import chain, filterfalse, islice
from pathlib import Path


FORMAT = "pf_bar_t/v1"
BAR_RECORD = struct.Struct("<5dq")
CLOSE_RECORD = struct.Struct("<q")
MAX_COUNT = 2**31 - 1
STAMP_MAX = 2**53 - 1
BUFFER_SIZE = 1024 * 1024
SOURCE_VALUES_PREFIX = b"pineforge:ohlcv:barc-le:v1\0"
SYMBOL_VALUES_PREFIX = b"pineforge:symbol-feed:barc-close-le:v1\0"
CHART_REASONS = frozenset({
    "io", "columns", "value", "empty", "size", "count", "sidecar", "order", "timeframe_invalid",
})
FEED_REASONS = frozenset({
    "feed_columns_missing", "feed_value_not_number", "feed_value_invalid",
    "feed_time_out_of_range", "feed_not_increasing", "feed_close_time_invalid",
    "feed_unreadable", "feed_not_utf8_csv", "size", "count", "sidecar", "close_file",
    "empty", "io", "timeframe_invalid",
})
_TF_RE = re.compile(r"(?:[1-9][0-9]{0,4}|[1-9][0-9]{0,3}[DWMS])")
_SHA_RE = re.compile(r"[0-9a-f]{64}")


class BarsError(ValueError):
    """A catalog-named refusal, without a dependency on run_json."""

    def __init__(self, text, reason, *, feed=False):
        super().__init__(text)
        self.code = "symbol_feeds_refused" if feed else "chart_bars_unreadable"
        self.code_args = {"reason": reason}


def canonical_timeframe(tf, *, feed=False):
    """symbol_timeframe's spelling and limits, with the selected mode's code."""
    if isinstance(tf, str) and tf in ("D", "W", "M", "S"):
        tf = "1" + tf
    if not (isinstance(tf, str) and _TF_RE.fullmatch(tf)):
        raise BarsError(f"csv2bin: invalid timeframe {tf!r}", "timeframe_invalid", feed=feed)
    return tf


def conventional_name(symbol, tf, *, feed=False):
    """Human-facing convention only; explicit output paths remain authoritative."""
    token = re.sub(rb"[^A-Za-z0-9._-]", b"_", symbol.encode("utf-8")).decode("ascii")
    return f"{'feed' if feed else 'chart'}.{token}.{canonical_timeframe(tf, feed=feed)}.bin"


def sidecar_path(path):
    return Path(str(path) + ".json")


def close_path(path):
    return Path(path).with_suffix(".close.bin")


def bar_close_ms(open_ms, tf):
    """CSV fallback: integer units, or UTC calendar months with day clamping.

    tf is canonical. A session-bound CSV should supply time_close. There is
    deliberately no session guess here. None means outside years 1..9999.
    """
    n = int(tf) if tf.isdigit() else int(tf[:-1])
    unit = "" if tf.isdigit() else tf[-1]
    if unit != "M":
        return open_ms + n * {"": 60000, "S": 1000, "D": 86400000, "W": 604800000}[unit]
    seconds, ms = divmod(open_ms, 1000)
    try:
        opened = datetime.fromtimestamp(seconds, tz=timezone.utc)
        shifted = opened.month - 1 + n
        year, month = opened.year + shifted // 12, shifted % 12 + 1
        day = min(opened.day, calendar.monthrange(year, month)[1])
        return int(opened.replace(year=year, month=month, day=day).timestamp()) * 1000 + ms
    except (ValueError, OverflowError, OSError):
        return None


def bar_count(size, *, feed=False):
    """Validate an fstat size, including the absence of zero-record binaries."""
    if size % BAR_RECORD.size:
        raise BarsError(f"bar file size {size} is not a multiple of 48", "size", feed=feed)
    count = size // BAR_RECORD.size
    if count == 0:
        raise BarsError("bar file has no records", "empty", feed=feed)
    if count > MAX_COUNT:
        raise BarsError(f"bar count {count} exceeds {MAX_COUNT}", "count", feed=feed)
    return count


def check_close_size(size, count):
    if size != CLOSE_RECORD.size * count:
        raise BarsError(f"close file size {size} does not match {count} records",
                        "close_file", feed=True)


def check_order(previous, timestamp, *, feed=False):
    """For writers and the loader's existing hash pass (QC9a)."""
    if previous is not None and timestamp <= previous:
        raise BarsError("timestamps must increase",
                        "feed_not_increasing" if feed else "order", feed=feed)


def read_sidecar(path, *, feed=False):
    try:
        with Path(path).open(encoding="utf-8") as stream:
            document = json.load(stream)
    except (OSError, UnicodeError, ValueError) as error:
        raise BarsError(f"cannot read sidecar {path}: {error}", "sidecar", feed=feed) from None
    if not isinstance(document, dict):
        raise BarsError(f"sidecar {path} must be an object", "sidecar", feed=feed)
    return document


def check_sidecar(document, *, count, first_ts, last_ts, sha256=None,
                  close_sha256=None, feed=False):
    """Check metadata; pass computed digests only for --verify-bin full.

    Symbol is descriptive and is never compared to the chart or feed index.
    Omitting digest arguments implements sidecar-only verification. The L2
    caller still checks file sizes and scans order in its hashing pass.
    """
    valid = isinstance(document, dict)
    if valid:
        valid = (document.get("format") == FORMAT
                 and type(document.get("record_size")) is int
                 and document["record_size"] == BAR_RECORD.size
                 and isinstance(document.get("symbol"), str)
                 and isinstance(document.get("tf"), str)
                 and _TF_RE.fullmatch(document["tf"]) is not None
                 and all(type(document.get(key)) is int and document[key] == value
                         for key, value in (("count", count), ("first_ts", first_ts),
                                            ("last_ts", last_ts)))
                 and isinstance(document.get("sha256"), str)
                 and _SHA_RE.fullmatch(document["sha256"]) is not None)
    if valid and feed:
        valid = (isinstance(document.get("close_sha256"), str)
                 and _SHA_RE.fullmatch(document["close_sha256"]) is not None)
    if valid and sha256 is not None:
        valid = document["sha256"] == sha256
    if valid and feed and close_sha256 is not None:
        valid = document["close_sha256"] == close_sha256
    if not valid:
        raise BarsError("sidecar does not match the bar/close files", "sidecar", feed=feed)


def sidecar_bytes(document):
    return (json.dumps(document, sort_keys=True, separators=(",", ":"), ensure_ascii=True)
            + "\n").encode("ascii")


def _csv_rows(path, tf, feed):
    """First-pass checks only; input I/O must not become an output-io refusal."""
    where, no_csv = f"csv2bin: {path}", "feed_not_utf8_csv" if feed else "value"
    try:
        with path.open(newline="", encoding="utf-8-sig") as stream:
            reader = price_rows(stream, *_refusals(where, feed), tf)
            if feed:
                columns = reader.fieldnames or []
                missing = [k for k in ("timestamp", "open", "high", "low", "close")
                           if k not in columns]
                if missing:
                    raise BarsError(f"{where}: no column {', '.join(missing)}",
                                    "feed_columns_missing", feed=True)
            for row in reader:
                line = reader.line_num
                try:
                    if feed:
                        # Keep run_json's parse order: even an invalid price is
                        # checked only after time_close has been parsed.
                        timestamp = int(row["timestamp"])
                        o, h, l, c = (float(row[k]) for k in ("open", "high", "low", "close"))
                        cell = (row.get("volume") or "").strip()
                        volume = float(cell) if cell else math.nan
                        cell = (row.get("time_close") or "").strip()
                        close = int(cell) if cell else None
                        values = (o, h, l, c, volume, timestamp)
                    else:
                        values = (float(row["open"]), float(row["high"]), float(row["low"]), float(row["close"]),
                                  float((row.get("volume") or "").strip() or "nan"), int(row["timestamp"]))
                        close = None
                except KeyError as error:
                    raise BarsError(f"{where}: no column {error.args[0]}",
                                    "feed_columns_missing" if feed else "columns", feed=feed) from None
                except (TypeError, ValueError):
                    raise BarsError(f"{where} line {line}: not a number",
                                    "feed_value_not_number" if feed else "value", feed=feed) from None
                if not feed and not -(2**63) <= values[5] < 2**63:
                    raise BarsError(f"{where} line {line}: timestamp is outside int64", "value")
                if (not all(math.isfinite(x) for x in values[:4])
                        or values[4] < 0 or math.isinf(values[4])):
                    raise BarsError(f"{where} line {line}: prices must be finite and volume nonnegative or NaN",
                                    "feed_value_invalid" if feed else "value", feed=feed)
                if feed:
                    if close is None:
                        close = bar_close_ms(timestamp, tf)
                    if not all(x is not None and abs(x) <= STAMP_MAX for x in (timestamp, close)):
                        raise BarsError(f"{where} line {line}: a time must be within +-{STAMP_MAX}",
                                        "feed_time_out_of_range", feed=True)
                yield values, close, line
    except OSError as error:
        raise BarsError(f"{where}: {error}", "feed_unreadable" if feed else "io", feed=feed) from None
    except (UnicodeDecodeError, csv.Error) as error:
        raise BarsError(f"{where}: not a UTF-8 CSV ({error})",
                        no_csv, feed=feed) from None


class _PackedWriter:
    def __init__(self, stream, record):
        self.stream, self.record = stream, record
        self.buffer = bytearray(BUFFER_SIZE)
        self.used = 0
        self.hasher = hashlib.sha256()

    def append(self, values):
        if self.used + self.record.size > len(self.buffer):
            self._flush_buffer()
        self.record.pack_into(self.buffer, self.used, *values)
        self.used += self.record.size

    def _flush_buffer(self):
        view = memoryview(self.buffer)[:self.used]
        self.stream.write(view)
        self.hasher.update(view)
        self.used = 0

    def sync(self):
        self._flush_buffer()
        self.stream.flush()
        os.fsync(self.stream.fileno())


def _precheck(paths, feed, fresh):
    for path in paths:
        try:
            mode = path.lstat().st_mode
        except FileNotFoundError:
            continue
        if not stat.S_ISREG(mode) or fresh:
            raise BarsError(f"csv2bin: output name is {'already present' if fresh else 'not a regular file'}: {path}",
                            "io", feed=feed)


class _Directory:
    def __init__(self, path, fresh):
        self.path, self.fresh, self.fd = path, fresh, None

    def __enter__(self):
        if not self.fresh:
            self.fd = os.open(self.path, os.O_RDONLY | getattr(os, "O_DIRECTORY", 0))
        return self

    def sync(self):
        if self.fd is not None:
            os.fsync(self.fd)

    def __exit__(self, *exc):
        if self.fd is not None:
            os.close(self.fd)


def _feed_pair_error(previous, current):
    values, close, line = previous
    next_values, _, next_line = current
    if next_values[5] <= values[5]:
        return BarsError(f"csv2bin line {next_line}: timestamps must increase",
                         "feed_not_increasing", feed=True)
    if close <= values[5] or close > next_values[5]:
        return BarsError(f"csv2bin line {line}: close must be after open and at or before the next open",
                         "feed_close_time_invalid", feed=True)
    return None


def convert_csv(csv_path, output_path, *, symbol, tf, feed=False, fresh_private_directory=False):
    """Write bars, optional closes, then the sidecar; return its metadata.

    Existing regular outputs are replaced. All three final names (including
    the unused chart close name) are pre-checked before any write. In an
    explicitly fresh private directory, existing names are refused and
    directory fsync is omitted (QC5a). The CLI always uses durable overwrite.

    Temporary names are fixed, per the contract; one writer owns a generation.
    On refusal no sidecar is published. Partial .tmp files are retained.
    """
    tf = canonical_timeframe(tf, feed=feed)
    csv_path, output_path = Path(csv_path), Path(output_path)
    close_file, sidecar = close_path(output_path), sidecar_path(output_path)
    paths = (output_path, close_file, sidecar)
    try:
        _precheck(paths, feed, fresh_private_directory)
        with closing(_csv_rows(csv_path, tf, feed)) as rows:
            first = next(rows, None)
            if first is None:
                raise BarsError(f"csv2bin: {csv_path}: no bars", "empty", feed=feed)
            with _Directory(output_path.parent, fresh_private_directory) as directory:
                # The old commit record must disappear durably before any
                # member of its generation can be replaced.
                if not fresh_private_directory:
                    try:
                        os.unlink(sidecar)
                    except FileNotFoundError:
                        pass
                    else:
                        directory.sync()
                with ExitStack() as stack:
                    bar_tmp = Path(str(output_path) + ".tmp")
                    bars = _PackedWriter(stack.enter_context(bar_tmp.open("wb")), BAR_RECORD)
                    closes = None
                    if feed:
                        close_tmp = Path(str(close_file) + ".tmp")
                        closes = _PackedWriter(stack.enter_context(close_tmp.open("wb")), CLOSE_RECORD)
                    count, previous, pending = 0, None, None
                    first_ts = first[0][5]
                    for current in chain((first,), rows):
                        values, close, _ = current
                        if feed:
                            # Defer the first second-pass defect. Any later
                            # first-pass defect still wins, as in run_json.
                            if previous is not None and pending is None:
                                pending = _feed_pair_error(previous, current)
                        else:
                            check_order(previous[0][5] if previous is not None else None, values[5])
                        count += 1
                        if count > MAX_COUNT:
                            raise BarsError(f"csv2bin: bar count exceeds {MAX_COUNT}", "count", feed=feed)
                        bars.append(values)
                        if closes is not None:
                            closes.append((close,))
                        previous = current
                    if pending is not None:
                        raise pending
                    if feed and previous[1] <= previous[0][5]:
                        raise BarsError(f"csv2bin line {previous[2]}: close must be after open",
                                        "feed_close_time_invalid", feed=True)
                    bars.sync()
                    os.replace(bar_tmp, output_path)
                    directory.sync()
                    if closes is not None:
                        closes.sync()
                        os.replace(close_tmp, close_file)
                        directory.sync()
                    metadata = {"format": FORMAT, "record_size": BAR_RECORD.size, "symbol": symbol,
                                "tf": tf, "count": count, "first_ts": first_ts,
                                "last_ts": previous[0][5], "sha256": bars.hasher.hexdigest()}
                    if closes is not None:
                        metadata["close_sha256"] = closes.hasher.hexdigest()
                sidecar_tmp = Path(str(sidecar) + ".tmp")
                with sidecar_tmp.open("wb") as stream:
                    stream.write(sidecar_bytes(metadata))
                    stream.flush()
                    os.fsync(stream.fileno())
                os.replace(sidecar_tmp, sidecar)
                directory.sync()
                return metadata
    except OSError as error:
        raise BarsError(f"csv2bin: cannot write {output_path}: {error}", "io", feed=feed) from None


# --- The rows of a price file, as csv reads them ----------------------------

# A cell in marks from behind the first one on, and what may stand behind such a cell if it has several lines.
_MARKED, _GOOD_END = r'[^"]*(?:""[^"]*)*"(?!")', r'[ \t]*(?=[,\r\n])'
_REST_OF_CELL, _CELL_ENDS = re.compile(_MARKED), re.compile(_GOOD_END)
# Whole cells, each with the comma or line end behind it, up to a quotation mark that hides rows.
_WHOLE_CELLS = re.compile(rf'(?:(?:"{_MARKED}{_GOOD_END}|"[^"\r\n]*(?:""[^"\r\n]*)*"(?!")[^,\r\n]*|(?!")[^,\r\n]*)'
                          r'[,\r\n])*')


class StampUnits:
    """The times of a price file, and whether they are in another unit than milliseconds since 1970.

    Some exchanges write microseconds, and many programs seconds. A run that took them would have its bars thousands
    of years ahead or in January 1970, and a request would find no price for the chart's bars. So the file is refused.
    src/stamp_units.hpp has the same rules and the same words for the C++ programs."""

    END = 4_102_444_800_000  # 1 January 2100: no bar opens from here on, so such a time is one in micro- or nanoseconds
    NEAR = END // 1000  # seven weeks before or behind 1 January 1970, where all times of our days lie in seconds
    USUAL = frozenset(minutes * 60 for minutes in (1, 2, 3, 5, 10, 15, 30, 45, 60, 120, 180, 240, 1440))

    def __init__(self, tf=""):
        """tf: the timeframe as the program was told, or nothing."""
        try:
            self._width = bar_close_ms(0, canonical_timeframe(tf)) // 1000 if tf else 0
        except (BarsError, TypeError):  # what is wrong with it is said elsewhere
            self._width = 0
        self.first = self.last = None
        self._beside_1970 = True  # whether every row lies there
        self._neighbours = False  # whether two of them stand as far apart as neighbours do in seconds
        self._no_time = False  # whether one of them is no time in milliseconds by itself

    def add(self, stamps, ends=None):
        """The times of the next rows, and the earliest and the latest of them where the reader knows these two. Nobody
        has looked yet whether the rows are in order. The first and the last one stand for the two otherwise: if they
        aren't, the file is refused for its order. Beside 1970 every row is asked."""
        first, before, self.last = int(stamps[0]), self.last, int(stamps[-1])
        if self.first is None:
            self.first = first
        rows = ends or (first, self.last)
        if self._beside_1970 and abs(first) <= self.NEAR:
            rows = [*(() if before is None else (before,)), *map(int, stamps)]
            self._beside_1970 = max(map(abs, rows)) <= self.NEAR
            self._neighbours = self._neighbours or any(
                self._step_in_seconds(later - row) for row, later in zip(rows, rows[1:]))
        else:
            self._beside_1970 = False
        self._no_time = self._no_time or any(map(self.no_time, rows))

    def _step_in_seconds(self, step):
        """Whether bars in seconds stand so far apart: by their timeframe, or by any usual one if nobody has told it. A
        timeframe that is longer than the market's hours has one bar a day. From one day to the next it can be 23
        hours, where the clock changes, or five days, with a weekend and a day off."""
        day, width = 86_400, self._width
        if not width:
            return step in self.USUAL
        if width < day:
            return step in (width, day)
        return day * 5 // 6 <= step <= width + width // 28 + 4 * day

    def seconds(self):
        """Whether all of them are seconds. They lie beside 1970 then, and two neighbours stand a thousandth of their
        timeframe apart. Both have to hold, because made-up bars often begin at 0 or at 1,000. The shortest step
        doesn't tell it: the bar behind one that a close or a break has cut short opens sooner than one length behind
        it."""
        return self._beside_1970 and self._neighbours

    def wrong(self):
        """Whether the file is refused."""
        return self._no_time or self.seconds()

    @classmethod
    def no_time(cls, stamp):
        """Whether a number is no time in milliseconds, whatever the other rows have."""
        return stamp >= cls.END or eight_digits(stamp) is not None

    @classmethod
    def text(cls, stamp):
        """The refusal of such a time, to stand behind the file's name and the place of its row."""
        if eight := eight_digits(stamp):
            return f": timestamp {stamp} is " + (
                "a date without a time, which does not say when the bar opened; write that time in milliseconds"
                if eight == "date" else
                "no date, and a price file has milliseconds; write each time in milliseconds since 1970")
        nano = stamp // 1000 >= cls.END
        unit, way_out = (("seconds", "multiply all times by 1000") if stamp < cls.END
                         else ("nanoseconds" if nano else "microseconds",
                               f"divide all times like this one by {1_000_000 if nano else 1000}"))
        return f": timestamp {stamp} looks like {unit}, and a price file has milliseconds; {way_out}"


def eight_digits(number):
    """What a number of eight digits says in a column of times: "date", "no date", or None for a time.

    Many files of days write a day as 20251201, and that is a date without a time, as 2025-12-01 is. But seconds have
    eight digits, too, from April 1970 to March 1973, and daily histories reach back there. Such a bar opens on a whole
    five minutes, so its number ends in 00, which is no day of a month. A number that is neither a date nor a whole
    minute is no time at all. Made-up bars can also stand on whole seconds, in milliseconds. src/stamp_units.hpp has
    the same rule for the C++ programs."""
    if not 10_000_000 <= number <= 99_999_999:
        return None
    year, month, day = number // 10_000, number // 100 % 100, number % 100
    if 1900 <= year <= 2100 and 1 <= month <= 12 and 1 <= day <= calendar.monthrange(year, month)[1]:
        return "date"
    return "no date" if number % 60 and number % 1000 else None


def record_times(records):
    """The times of some BAR_RECORDs, without a copy."""
    return memoryview(records).cast("q")[5::6]


def _to_milliseconds(records):
    """Turn the times of these BAR_RECORDs, whole seconds behind 1970, into milliseconds. A long number holds all of
    them side by side, and one multiplication does it. Row by row it takes ten times as long."""
    with record_times(records) as times:
        both = int.from_bytes(times.tobytes(), "little") * 1000
        times[:] = memoryview(both.to_bytes(8 * len(times), "little")).cast("q")


def check_stamps(records, tf, where, *, feed=False):
    """The same question of a binary file, whose bars are counted from 1. No view of its map is left behind."""
    units = StampUnits(tf)
    with memoryview(records) as view, view.cast("q") as words, words[5::6] as stamps:
        # Its rows are in order, so the first and the last one tell of all, but for seconds.
        units.add(stamps if abs(stamps[0]) <= units.NEAR else (stamps[0], stamps[-1]))
        if not units.wrong():
            return
        row = 0 if units.seconds() else next(at for at, stamp in enumerate(stamps) if units.no_time(stamp))
        stamp = stamps[row]
    raise BarsError(f"{where} bar {row + 1}{units.text(stamp)}",
                    "feed_time_out_of_range" if feed else "value", feed=feed)


def _refusals(where, feed):
    """For price_rows: the error of a file that csv can't take, and that of times in another unit."""
    return [lambda why, reason=reason: BarsError(where + why, reason, feed=feed)
            for reason in (("feed_not_utf8_csv", "feed_time_out_of_range") if feed else ("value", "value"))]


def price_rows(stream, refusal, time_refusal=None, tf=""):
    """csv.DictReader over the text of a price file. Where a mark is missing behind an opened one, csv takes the
    rows that follow for one cell: all of them, or those up to the next cell in marks, whose first mark closes this
    one. They would be gone without a word. So such a file is refused: refusal(why) makes the error, and `why`
    goes behind the file's name. The next cell shows itself by its text, which stands right behind that mark. In a
    good file only a comma or a line end stands there, or spaces in front of them.

    If an open mark stands in the last row and hides no cell of a named column either, nothing is lost, and the
    file is read as csv reads it. src/open_quote.hpp has the same rules and words for the C++ programs.

    Several columns can answer to one of our names, as two joined tables give them. The last one is read. So a file
    is refused, too, at the first row in which they differ. src/twin_columns.hpp has the words for the C++ programs.

    It is refused at the first row of another length than the header (RowCells), and where `timestamp` holds other than
    milliseconds (StampUnits). time_refusal: as `refusal`, where such a file has a reason of its own. tf: the
    timeframe, if the program was told one."""
    rows = csv.DictReader(())
    rows.reader = _PriceRows(stream, refusal, StampUnits(tf), time_refusal or refusal)
    return rows


_BLANKS = " \t\r\n\v\f"


class RowCells:
    """Whether each row of a price file has a cell for every name of its header.

    A download that broke off ends in the middle of a row, and half a number would be the last close. A comma too
    many, as in 1,234.50, moves each cell behind it into the next column. So the file is refused at the first such row.
    Two kinds of files are read all the same: one that has the volume in no row, where that is the header's last name,
    and one with empty cells behind the last name, as spreadsheets write them. src/row_cells.hpp has the same rule and
    the same words for the C++ programs."""

    def __init__(self, header, volume=None):
        """volume: the place of the column that is read as the volume."""
        self.cells = len(header)
        self.names = max((at for at, name in enumerate(header, 1) if name.strip(_BLANKS)), default=0)
        self._volume_last = volume is not None and volume == self.names - 1
        self._whole = False  # whether a row had a cell for each name
        self._without_volume = None  # the first such row

    def wrong(self, line, row):
        """The line and the length of the row for which the file is refused, if this row shows it: its own, or those of
        an earlier one without the volume that this one has."""
        if len(row) < self.names:
            if not self._volume_last or self._whole or len(row) != self.names - 1:
                return line, len(row)
            self._without_volume = self._without_volume or (line, len(row))
            return None
        if any(cell.strip(_BLANKS) for cell in row[self.cells:]):
            return line, len(row)
        self._whole = True
        return self._without_volume

    def text(self, line, cells, last):
        """The refusal, to stand behind the file's name. last: only line ends stand behind this row."""
        why = ("a column has no name, or there is a comma too many, as in 1,234.50" if cells >= self.names
               else "the file ends in the middle of a row, or a comma is missing" if last else "a comma is missing")
        return (f" line {line} has {cells} cell{'s' * (cells != 1)} and the header has {self.names} "
                f"name{'s' * (self.names != 1)}: {why}")

    def fit(self, lines):
        """Whether each of these lines is a row with a cell for every name and none beyond the header, as far as that
        shows without the rows around it. False sends a file to price_rows, which has the rule and the words."""
        for line in lines:
            cells = line.count(",") + 1 if '"' not in line else len(next(csv.reader((line,)), ()))
            if not self.names <= cells <= self.cells and line.strip("\r\n"):
                return False
        return True


def full_rows(stream):
    """RowCells.fit for a whole file, whose first line is the header."""
    header = next(csv.reader((next(stream, ""),)), ())
    return RowCells(header).fit(stream)


def _places(header):
    """The columns of this header that answer to each of our names, by their places. A file with `time` and no
    `timestamp` is TradingView's. There other capitals answer as well, but the name itself goes before them."""
    titles = [title if at else title.removeprefix("\ufeff") for at, title in enumerate(header)]
    theirs = "timestamp" not in header and "time" in titles
    if not theirs:
        titles = header
    found = {}
    for name in (*_CSV_COLUMNS[:5], "time" if theirs else "timestamp", "time_close"):
        places = [at for at, title in enumerate(titles) if title == name]
        if theirs and not places:
            places = [at for at, title in enumerate(titles) if title.lower() == name]
        if places:
            found[name] = places
    return found


def _same_cells(one, two):
    """Whether two cells say the same: one text, or one number. An empty volume is no number."""
    one, two = one.strip() or "nan", two.strip() or "nan"
    try:
        return one == two or float(one) == float(two) or math.isnan(float(one)) and math.isnan(float(two))
    except ValueError:
        return False


class _PriceRows:
    """csv.reader as price_rows needs it."""

    def __init__(self, stream, refusal, units, time_refusal):
        self._stream, self._refusal, self._units, self._time_refusal = stream, refusal, units, time_refusal
        self._lines = []  # of the row that csv reads; append() returns None, so each line goes on to csv
        self._csv = csv.reader(chain(filterfalse(self._lines.append, stream), self._end()))
        self._ended, self._names, self._twins, self.line_num = False, None, {}, 0
        self._cells = None  # what counts the cells of the rows, in a file with all columns that a run needs
        self._time, self._first_line = None, 0  # the place of `timestamp`, and the line of the first row

    def _end(self):
        self._ended = True  # csv asks for a line behind the last one
        yield from ()

    def __next__(self):
        self._lines.clear()
        try:
            row = next(self._csv)
        except StopIteration:
            if self._units.seconds():
                raise self._other_unit(self._first_line, self._units.first) from None
            raise
        except csv.Error:
            # csv takes no cell of more than 131,072 characters, and one that hides rows can have more.
            mark, end = self._hiding_mark()
            good = False
            if mark and not end:
                for line, text in enumerate(self._stream, self._csv.line_num + 1):
                    if closing := _REST_OF_CELL.match(text):
                        end, good = line, _CELL_ENDS.match(text + "\n", closing.end())
                        break
            if mark and not good:
                raise self._refused(mark, end) from None
            raise
        self.line_num = self._csv.line_num
        header = self._names is None
        if header:
            self._names = len(row)
        # With its lines at an end csv gives a row only if the last cell is open. No other row of one line hides any.
        if self._ended or len(self._lines) > 1:
            mark, end = self._hiding_mark()
            if mark and (end or self._loses(row, *mark)):
                raise self._refused(mark, end)
        if header:
            places = _places(row)
            self._twins = {name: columns for name, columns in places.items() if len(columns) > 1}
            if len(places.keys() - {"volume", "time_close"}) == 5:
                self._cells = RowCells(row, places.get("volume", (None,))[-1])
            # The last of equal names is read. TradingView's `time` has rules of its own.
            self._time = len(row) - 1 - row[::-1].index("timestamp") if "timestamp" in row else None
        elif row:
            if self._cells:
                if wrong := self._cells.wrong(self.line_num, row):
                    last = wrong[0] == self.line_num and not any(line.strip("\r\n") for line in self._stream)
                    raise self._refusal(self._cells.text(*wrong, last))
                del row[self._cells.cells:]  # nothing stands in them
            if self._twins:
                self._compare(row)
            if self._time is not None:
                self._look_at_the_time(row)
        return row

    def _look_at_the_time(self, row):
        try:
            stamp = int(row[self._time])
        except (IndexError, ValueError):
            return  # whoever reads the row has the words for it
        if not -(2**63) <= stamp < 2**63:
            return
        if self._units.no_time(stamp):
            raise self._other_unit(self.line_num, stamp)
        self._first_line = self._first_line or self.line_num
        self._units.add((stamp,))

    def _other_unit(self, line, stamp):
        return self._time_refusal(f" line {line}{self._units.text(stamp)}")

    def _compare(self, row):
        for name, (first, *others) in self._twins.items():
            for other in others:
                if not _same_cells(*(row[at] if at < len(row) else "" for at in (first, other))):
                    raise self._refusal(f" line {self.line_num}: columns {first + 1} and {other + 1} are both read as "
                                        f"{name}, and they differ here; take one of them out or rename it")

    def _loses(self, row, index, at):
        """Whether a cell of a named column or a further row stands behind this open mark."""
        return (len(row) < self._names and "," in self._lines[index][at:]
                or any(line.strip(" \t\r\n\v\f") for line in self._lines[index + 1:]))

    def _hiding_mark(self):
        """The first mark of this row that is left open or that a later cell's mark closes: which line of the row,
        and the place in it. Then the line of the file with the mark that closes it. None for what is not there."""
        text = "".join(self._lines) + "\n"
        at = _WHOLE_CELLS.match(text).end()
        if at == len(text):
            return None, None
        closing = _REST_OF_CELL.match(text, at + 1)
        return self._place(at), closing and self._line(self._place(closing.end() - 1)[0])

    def _place(self, at):
        """Which line of the row this character of it stands on, and where in that line."""
        for index, line in enumerate(self._lines):
            if at < len(line):
                return index, at
            at -= len(line)

    def _line(self, index):
        return self._csv.line_num - len(self._lines) + 1 + index

    def _refused(self, mark, end):
        index, at = mark
        # Characters count, as in an editor, and a byte order mark does not.
        column = len(self._lines[index][:at].removeprefix("\ufeff")) + 1
        lost = (f"closed only by the one on line {end}, so the rows between them" if end
                else "never closed, so the rest of the file")
        return self._refusal(f" line {self._line(index)}, column {column}: a quotation mark is opened here and {lost} "
                             "can't be read; take it out or close it")


# --- Bars out of CSV text, by the reader in the strategy library ------------

_CSV_COLUMNS = ("open", "high", "low", "close", "volume", "timestamp")  # in the order of the header
_CSV_READ, _CSV_UNKNOWN_ROW, _CSV_NO_ROOM = 0, 1, 2
_CSV_PIECE = 128 * 1024  # a row with a cell that csv refuses for its length doesn't fit in it
_CSV_PIECE_ROWS = 4096
_CSV_UNKNOWN_PIECE = 16 * 1024


class _CsvPieceC(ctypes.Structure):
    """Exact pf_bar_csv_v1 (include/pineforge/bar_csv.h)."""
    _fields_ = [("struct_size", ctypes.c_uint32), ("version", ctypes.c_uint32),
                ("text", ctypes.c_void_p), ("text_size", ctypes.c_uint64),
                ("text_ends", ctypes.c_int32), ("column", ctypes.c_int32 * 7),
                ("bars", ctypes.c_void_p), ("time_close", ctypes.c_void_p),
                ("room", ctypes.c_uint64), ("rows", ctypes.c_uint64), ("lines", ctypes.c_uint64),
                ("text_used", ctypes.c_uint64), ("first_time", ctypes.c_int64),
                ("last_time", ctypes.c_int64)]


def read_csv_bars(library, file, timestamp, *, whole=None, room=0, first_ms=None, last_ms=None, tf=""):
    """Bars from an open CSV file: a bytearray with their records, and the digest of all rows' values.

    pf_bar_csv_read_v1 of the strategy library reads the rows, in pieces of a fixed size. A row that
    it doesn't know goes to csv, and its time to `timestamp`, the program's own function for that.
    None means that the program has to read the file by its own rules, and it stands at its start
    again: the library has no such function, the file is a pipe, a column is missing or there twice,
    the library doesn't know the very first row, a row is refused or has another length than the
    header (RowCells), the times are in another unit than milliseconds (StampUnits), or there is no
    row at all. TradingView's file, with `time` in seconds, is read as long as the library knows
    every row.

    whole: a hasher that gets the file's bytes. room: the number of rows where it is known, so that
    the array has that size from the start. first_ms, last_ms: only bars from the one to the other
    stay. The digests cover all of them. tf: the timeframe, if the program was told one.
    """
    read = getattr(library, "pf_bar_csv_read_v1", None)
    if read is None or sys.byteorder != "little" or not file.seekable():
        return None
    read.argtypes, read.restype = [ctypes.POINTER(_CsvPieceC)], ctypes.c_int
    file.seek(0)
    try:
        bars = _read_csv_pieces(read, file, timestamp, whole, room, first_ms, last_ms, StampUnits(tf))
    except (TypeError, ValueError, csv.Error, struct.error):
        bars = None  # the program's own reader meets the same row and has the words for it
    if bars is None:
        file.seek(0)
    return bars


def _read_csv_pieces(read, file, timestamp, whole, room, first_ms, last_ms, units):
    text, rows = bytearray(_CSV_PIECE), bytearray(_CSV_PIECE_ROWS * BAR_RECORD.size)
    text_at, rows_at = (ctypes.addressof(ctypes.c_char.from_buffer(data)) for data in (text, rows))
    text_view, rows_view = memoryview(text), memoryview(rows)
    piece = _CsvPieceC(struct_size=ctypes.sizeof(_CsvPieceC), version=1,
                       bars=rows_at, room=_CSV_PIECE_ROWS)
    values = hashlib.sha256(SOURCE_VALUES_PREFIX)
    first_ms = -math.inf if first_ms is None else first_ms
    last_ms = math.inf if last_ms is None else last_ms
    kept, used, known = bytearray(room * BAR_RECORD.size), 0, False

    def add(data, first, last):
        nonlocal used
        values.update(data)
        units.add(record_times(data), (first, last))
        if last < first_ms or first > last_ms:
            return
        if first < first_ms or last > last_ms:
            data = b"".join(data[at:at + BAR_RECORD.size] for at in range(0, len(data), BAR_RECORD.size)
                            if first_ms <= CLOSE_RECORD.unpack_from(data, at + 40)[0] <= last_ms)
        if room:  # a file that has grown since its rows were counted doesn't fit: ValueError
            memoryview(kept)[used:used + len(data)] = data
        else:
            kept.extend(data)
        used += len(data)

    names, seconds, size, more = None, False, 0, True
    while more:
        got = file.readinto(text_view[size:])
        if whole is not None:
            whole.update(text_view[size:size + got])
        size, at, more = size + got, 0, got > 0
        if names is None:
            names, at, seconds = _csv_header(text, size)
            if names is None:
                return None
            piece.column[:] = [*map(names.index, _CSV_COLUMNS), -1]
            cells, commas = RowCells(names), len(names) - 1
            # The library takes no row that ends before the last of these columns, and doesn't look behind it.
            to_the_end = max(piece.column) == commas
        piece.text_ends, result = not more, None
        while result != _CSV_READ:
            piece.text, piece.text_size = text_at + at, size - at
            result = read(ctypes.byref(piece))
            taken = text[at:at + piece.text_used]
            at += piece.text_used
            if piece.rows:
                if not (to_the_end and taken.count(b",") == piece.rows * commas
                        or cells.fit(taken.decode("ascii").splitlines())):
                    return None
                data, first, last = rows_view[:piece.rows * BAR_RECORD.size], piece.first_time, piece.last_time
                if seconds:
                    # Outside of March 1973 to the year 5138 the program's own reader judges them.
                    if first < 100_000_000 or last >= 100_000_000_000:
                        return None
                    first, last = first * 1000, last * 1000
                    _to_milliseconds(data)
                add(data, first, last)
                known = True
            if result == _CSV_UNKNOWN_ROW and known and not seconds:
                end = _csv_lines_end(text, at, size, more)
                records, times = zip(*_csv_unknown_rows(text[at:end], names, timestamp))
                add(b"".join(records), min(times), max(times))
                at = end
            elif result not in (_CSV_READ, _CSV_NO_ROOM):
                return None
        if more and not at and size == len(text):
            return None  # a row that is longer than a piece
        text_view[:size - at] = bytes(text_view[at:size])
        size -= at
    if not known or units.wrong():
        return None
    del kept[used:]
    return kept, values.hexdigest()


def _csv_header(text, size):
    """The names in the first line, where the next one starts, and whether the times are seconds, as in TradingView's
    file. The columns that are read have our names then. None for a line without them, or with one of them twice:
    price_rows compares those. Some programs write a byte order mark in front of the names."""
    start = 3 if text.startswith(b"\xef\xbb\xbf") else 0
    ends = [at for at in (text.find(b"\n", start, size), text.find(b"\r", start, size)) if at >= 0]
    if ends:
        names = next(csv.reader([text[start:min(ends)].decode("ascii")], strict=True), [])
        places = _places(names)
        seconds = "time" in places
        places["timestamp"] = places.get("time" if seconds else "timestamp", ())
        if all(len(places.get(name, ())) == 1 for name in _CSV_COLUMNS) and len(places.get("time_close", ())) < 2:
            for name in _CSV_COLUMNS:
                names[places[name][0]] = name
            return names, min(ends) + 1, seconds
    return None, 0, False


def _csv_lines_end(text, at, size, more):
    """Behind the last whole line of the next 16 KiB, or behind the first one if it is longer."""
    for end in (min(at + _CSV_UNKNOWN_PIECE, size), size):
        if end == size and not more:
            return size
        end = max(text.rfind(b"\n", at, end), text.rfind(b"\r", at, end)) + 1
        if end:
            return end
    raise ValueError("no line end")


def _csv_unknown_rows(text, names, timestamp):
    """The rows of some whole lines as csv reads them: each one's record and time. An open quote at
    the end is an error here, because its cell goes on in the lines behind."""
    lines = (line.decode("utf-8") for line in text.splitlines(keepends=True))
    for row in csv.DictReader(lines, names, strict=True):
        if None in row or None in row.values():
            raise ValueError("a row of another length than the header")  # price_rows judges it
        time = timestamp(row["timestamp"])
        yield BAR_RECORD.pack(*(float(row[name]) for name in _CSV_COLUMNS[:5]), time), time


# --- Rows of a price file that stand out -------------------------------------

_ODD_PIECE = 4096 * BAR_RECORD.size
_LEAVE_ZERO_OUT = ("If nothing traded then, leave the row out; if this market really trades at 0, say "
                   "`trades_at_zero`: true in its facts")
_WIDEN_ROW = (". TradingView's own data has such rows: widen high and low so that they hold open and close, or take "
              "the row out")


class OddRows:
    """The rows among some BAR_RECORDs that stand out. src/odd_rows.hpp has the same kinds and the same words for the
    C++ programs.

    zero: a price of exactly 0. Some price files write a time without a trade as a row of noughts, and a run would
    trade at that price. A market that trades below 0, such as a spread, can stand at 0, too. So in its file it is a
    price. crossed: a low above the high. No right file has such a row. outside: an open or a close that lies outside
    of the high and the low. TradingView's own data has such rows. How an order fills inside of such a bar isn't known,
    so a chart can't have one. A request only shows the four prices. A row with a price of 0 can be one of the other two
    as well.

    Each is None, or how many there are, the place of the first one from 0 on, its four prices and its time."""

    def __init__(self, records):
        self.zero = self.crossed = self.outside = None
        self.below_zero = False
        if not len(records):
            return
        with memoryview(records) as view, view.cast("B") as raw:
            for begin in range(0, len(raw), _ODD_PIECE):
                with raw[begin:begin + _ODD_PIECE] as piece:
                    if not _in_order(piece):
                        for place, row in enumerate(BAR_RECORD.iter_unpack(piece), begin // BAR_RECORD.size):
                            self._look(place, row[:4], row[5])

    def _look(self, place, prices, stamp):
        opened, high, low, close = prices
        self.below_zero = self.below_zero or min(prices) < 0
        for kind, found in (("zero", 0 in prices), ("crossed", low > high),
                            ("outside", low <= high and (low > min(opened, close) or max(opened, close) > high))):
            if found:
                count, *first = getattr(self, kind) or (0, place, prices, stamp)
                setattr(self, kind, (count + 1, *first))

    def __bool__(self):
        return bool(self.zero or self.crossed or self.outside)

    def judge(self, path, refusal, *, whose, name="", at_zero=bool, binary=False, ahead=int):
        """What these rows mean: an error, or words for the report, one for each kind. whose: "chart", "own" for the
        exchange's own days, or "other" for another symbol's file. refusal(why): the error, and `why` goes behind the
        file's name. name: what the words call the file. at_zero(): whether the symbol's facts say that it trades at 0.
        ahead(): how many rows of the file stand in front of these. path: the file, which is read again for the line of
        such a row. The bars of a binary file are counted, and so are those of a pipe."""
        def row(kind):
            _, place, _, stamp = kind
            place += ahead()
            line = None if binary else _line_of_bar(path, place)
            return (f"bar {place + 1}" if line is None else f"line {line}") + _time_text(stamp)

        def rows(kind):
            return f"{kind[0]} row{'s' * (kind[0] != 1)} of its file"

        words = []
        if self.zero and not self.below_zero and not at_zero():
            if whose != "other":
                raise refusal(f" {row(self.zero)} has a price of 0. {_LEAVE_ZERO_OUT}")
            words.append(f"{name}: {rows(self.zero)} {'has' if self.zero[0] == 1 else 'have'} a price of 0, the first "
                         f"on {row(self.zero)}, and the run takes it for a price. {_LEAVE_ZERO_OUT}.")
        if self.crossed:
            raise refusal(f" {row(self.crossed)}: {_odd_price(*self.crossed[2])}")
        if self.outside:
            which = f"{row(self.outside)}: {_odd_price(*self.outside[2])}"
            if whose == "chart":
                raise refusal(f" {which}{_WIDEN_ROW}")
            words.append(f"{name}: in {rows(self.outside)} the open or the close lies outside of the high and the low, "
                         f"first on {which}. The run takes these prices as they are.")
        return words


def _in_order(piece):
    """Whether 0 < low <= open, close <= high holds in each of these rows. The bits of prices above 0, read as whole
    numbers, are in the order of the prices. So each column is one long number here, and one subtraction compares two
    of them: a bit set ahead of each row's part is gone where the second price is the larger one. That takes a third
    of the time of a look at every row, and a file can have ten million of them."""
    ones = int.from_bytes(b"\1\0\0\0\0\0\0\0" * (len(piece) // BAR_RECORD.size), "little")
    marks = ones << 63
    with piece.cast("d") as numbers:
        opened, high, low, close = (int.from_bytes(numbers[at::6].tobytes(), "little") for at in range(4))
    return not (opened | high | low | close) & marks and all(
        (more + marks - less) & marks == marks
        for more, less in ((low, ones), (opened, low), (close, low), (high, opened), (high, close)))


def _time_text(stamp):
    """The time of a row, to stand behind its place, as odd_row_time in src/odd_rows.hpp writes it."""
    moment = datetime(1970, 1, 1) + timedelta(milliseconds=min(max(stamp, -10**13), 10**14))
    return f" ({moment:%Y-%m-%d %H:%M} UTC)" if 1900 < moment.year < 2900 else f" ({stamp})"


def _odd_price(opened, high, low, close):
    """Which price of a crossed row, or of one of the kind `outside`, lies where."""
    if low > high:
        return f"the low {low!r} lies above the high {high!r}"
    name, price = ("close", close) if low <= opened <= high else ("open", opened)
    return f"the {name} {price!r} lies " + (f"below the low {low!r}" if price < low else f"above the high {high!r}")


def _line_of_bar(path, place):
    """On which line of a CSV file this bar stands. None for a pipe, which can be read only once."""
    if Path(path).is_file():
        with open(path, newline="", encoding="utf-8-sig") as stream, suppress(csv.Error, UnicodeDecodeError):
            rows = csv.reader(stream)
            return next(islice((rows.line_num for row in rows if row), place + 1, None), None)  # the names come first
    return None


def read_trades_at_zero(record, refusal):
    """Whether a symbol's record says that its market can trade at 0 or below. trades_at_zero becomes 1 or 0 in it, and
    in its table syminfo_metadata as well. refusal(why) makes the error for any other word. runner/symbol_file.cpp has
    the same rule for the C++ programs."""
    yes = False
    for place in (record, record.get("syminfo_metadata")):
        said = place.get("trades_at_zero") if isinstance(place, dict) else None
        if said is None or said == "":
            continue
        try:
            number = float({"true": 1, "yes": 1, "false": 0, "no": 0}.get(said, said))
        except (TypeError, ValueError, OverflowError):  # a list, another word, a number that no double holds
            number = -1
        if number not in (0, 1):
            raise refusal("syminfo.trades_at_zero must be true or false, got " + json.dumps(said)[:80])
        place["trades_at_zero"] = number
        yes = yes or number == 1
    return yes


# --- The exchange's own bars of a chart -------------------------------------

def other_timeframe(records, tf):
    """What is wrong with a file of the exchange's own bars of a chart if they are of another timeframe, such as hours
    handed in as days. An empty text if they are right.

    A run gets no closes for these bars. Where their file gives none either, a bar counts as long as its timeframe
    (bar_close_ms). That is too long for a week behind a day off, for a month that begins on its first trading day, and
    for a day that opens in the morning behind one that opened in the evening. So the readers ask this only where a
    close doesn't fit. Bars of a shorter timeframe open at most half of this one apart. Bars of the right one mostly
    open one timeframe apart, and a good deal less where a break at noon cuts them. So the border lies at two thirds,
    and the middle one of all distances counts: a day off changes few of them. refuse_other_timeframe in
    runner/batch_bars.cpp has the same rule and words for the C++ programs."""
    # From one opening to the next; the first ten thousand tell enough. No view of a map is left behind.
    with memoryview(records) as view, view.cast("B") as raw, raw.cast("q") as words, words[5:6 * 10_001:6] as stamps:
        opens = stamps.tolist()
    apart = sorted(later - opened for opened, later in zip(opens, opens[1:]))
    if len(apart) < 3:  # two have no middle one
        return ""
    middle = apart[len(apart) // 2]
    if 3 * middle >= 2 * bar_close_ms(0, tf):
        return ""
    unit, name = next((unit, name) for unit, name in (
        (86_400_000, "day"), (3_600_000, "hour"), (60_000, "minute"), (1000, "second"), (1, "millisecond"))
        if middle % unit == 0)
    return (f"its bars open {middle // unit} {name}{'s' * (middle != unit)} apart, so they are not bars of {tf}. "
            "Give it the name of its own timeframe")


def refused_before(bars, closes, misfit, tf):
    """What a warning says of a file with the exchange's own bars of a chart that version 2.0.2 refused, because one of
    them closes behind the opening of the next one, and that a run reads today (other_timeframe). A week behind a day
    off, a month that begins on its first trading day and a day behind an evening are right so. But bars that are cut
    or dated by another clock than the market's, or stamped where they end, look the same. misfit: the number of the
    first such bar, from 1 on. tell_refused_before in runner/batch_feeds.cpp has the same words for the C++ programs."""
    opened = bars[misfit - 1].timestamp
    refused = f"Version 2.0.2 refused this file, because bar {misfit}{_time_text(opened)}"
    if closes[misfit - 1] <= opened:
        return {"bar": misfit,
                "hint": f"{refused} doesn't close behind its own opening. The run reads it now and doesn't go by the "
                        "times at which the bars of this file close. Put the right ones into the column time_close, or "
                        "take that column out",
                "time_ms": opened, "timeframe": tf}
    later = bars[misfit].timestamp
    return {"bar": misfit,
            "hint": f"{refused} closes behind the opening of the next one{_time_text(later)}. The run reads it now. If "
                    "its bars are cut or dated by another clock than the market's, or stamped where they end, a request "
                    "can show one a bar too early or too late: compare a few of them with the chart, and stamp each bar "
                    "at its opening, a week or a month at that of its first trading day. If they are right, a column "
                    "time_close with the time at which each of them closes ends this warning",
            "next_ms": later, "time_ms": opened, "timeframe": tf}


def _clock_of(zone):
    """The clock of a time zone with a name, as America/New_York, or with an offset, as UTC+5:30. As in the engine, one
    that nobody knows is UTC."""
    from zoneinfo import ZoneInfo

    offset = re.fullmatch(r"(?:UTC|GMT)([+-])(\d{1,2}):?(\d\d)?", zone)
    with suppress(KeyError, ValueError, OSError):  # an unknown zone is a KeyError
        if offset is None:
            return ZoneInfo(zone)
        ahead = timedelta(hours=int(offset[2]), minutes=int(offset[3] or 0))
        return timezone(ahead if offset[1] == "+" else -ahead)
    return timezone.utc


def filled_days(records, facts):
    """Whether the exchange's own days of a chart look as in a file that a program has filled up with the days on which
    the market is closed, as ffill() in pandas does. Two answers: the words that refuse such a file, or an empty text,
    and what a warning says of it, or None. facts: the record of the symbol.

    Each of these rows is the bar in front once more, or one that is flat at its close. The run would take it for a
    trading day: an average of twenty days would have such rows in it, and a week would show the one before on its last
    bar. The rows say it themselves, because a day with trades has prices of its own. So a file with bars of weekends
    that have traded is never refused, whatever the hours name. One such row, as for a day off that somebody forgot, is
    no reason either. The same two days of the week have to repeat the bar in front of them in three of four weeks.
    Where nobody has told the hours it takes four weeks at least, more than half of the other days have to be new, and
    a row with a volume of its own is one like the others: a coin at a fixed price can repeat its prices, too.

    A row without a volume doesn't count if the run leaves it out by itself: the hours are told, and it is stamped with
    its date. Where nobody has told the hours, such rows can be right as well. An exchange that trades every day writes
    them for the days on which nobody has traded. So the run goes on and warns. judge_filled_days in
    runner/batch_feeds.cpp has the same rule and words for the C++ programs."""
    hours, zone = str(facts.get("session") or ""), _clock_of(str(facts.get("timezone") or ""))
    named = set("".join(re.findall(":([1-7]+)", hours)))  # the days of the week; without any, Monday to Friday
    if len(records) < 7 or len(named) > 5 or hours.startswith("24x7") or facts.get("type") == "crypto":
        return "", None
    with memoryview(records) as view, view.cast("B") as raw:
        rows = list(BAR_RECORD.iter_unpack(raw))
    repeats = [False, *(row[:4] in (front[:4], front[3:4] * 4) and not (hours == "" and 0 < row[4] != front[4])
                        for front, row in zip(rows, rows[1:]))]
    # The number of each row's day from the first one on. Where the clocks change, the stamps move by an hour.
    days = [(row[5] - rows[0][5] + 43_200_000) // 86_400_000 for row in rows]
    weeks = (days[-1] + 1) // 7

    def moment(row):  # by the exchange's clock, or by that of UTC for its midnights
        return datetime.fromtimestamp(row[5] // 1000, zone if row[5] % 86_400_000 else timezone.utc)

    def filled_in(counts):
        """In how many weeks the same two days are like that, or 0 if it is too seldom, and the first such row."""
        for weekday in range(7):
            # Where the second of two such days ends seven days in a row, and how many of those ahead of them are new.
            pairs = [at for at in range(6, len(rows)) if days[at] % 7 == weekday and days[at] - days[at - 6] == 6
                     and counts[at - 1] and counts[at]]
            news = sum(not counts[front] for at in pairs for front in range(at - 5, at - 1))
            if len(pairs) >= (1 if hours else 4) and 4 * len(pairs) >= 3 * weeks and news > 2 * len(pairs):
                return len(pairs), counts.index(True)
        return 0, 0

    found, first = filled_in([again and (row[4] > 0 or (hours != "" and f"{moment(row):%H%M}" != "0000"))
                              for again, row in zip(repeats, rows)])
    if found:
        stamp = datetime(1970, 1, 1) + timedelta(milliseconds=rows[first][5])
        return (f"the file has a bar for every day of the calendar, and in {found} of {weeks} weeks the same two days "
                f"only repeat the bar in front of them, first bar {first + 1} ({stamp:%A, %Y-%m-%d %H:%M} UTC), as in "
                "a file that a program has filled up. From three of four weeks on the run refuses that, because it "
                "would take these rows for trading days. "
                + ("By its hours this market is closed then. " if hours else "")
                + "Leave out the rows of days on which the market was closed"
                + ("" if hours else '. If it trades every day, say `session`: "24x7" in its facts')), None
    found, first = (0, 0) if hours else filled_in(repeats)
    if not found:
        return "", None
    return "", {
        "count": sum(repeats), "first_day": f"{moment(rows[first]):%Y-%m-%d}",
        "hint": f"In {found} of {weeks} weeks the same two days of the exchange's own daily bars only repeat the bar "
                "in front of them, as in a file that a program has filled up. The run takes these rows for trading "
                "days. Leave them out if the market was closed then. If it trades every day, say `session`: \"24x7\" "
                "in its facts",
        "timeframe": "1D"}
