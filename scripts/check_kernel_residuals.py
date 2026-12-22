#!/usr/bin/env python3
"""The kernel-only archive names no TradingView vocabulary outside ADR-0001's table.

R5 gap lane P2, profile-independent since gap lane P2b. ADR-0001 ("Residual
TradingView-named surface in the kernel-only archive") rules every Pine /
TradingView-shaped name the kernel archive still carries, and says a name that
is not in that table must not appear. Until lane P2 nothing ran the
measurement: the N14 probe was a documented grep, and it was structurally blind
to the pending-row names whose spelling holds no `pine`.

What the gate judges is what a consumer LINKS, and only that:

  * the SYMBOL TABLE -- `nm -C` over the archive, defined and undefined,
    demangled: every name the linker can resolve or demand;
  * the DATA/STRING LITERALS -- `strings -a` over the data and string sections
    of a copy of the archive whose debug information has been stripped (see
    STRIP_TOOLS). Skip sections marked executable, sections with no file
    bytes, and the explicit debug/linker-metadata deny-lists below. Scan EVERY
    other section, including unknown names; a text-like name alone does not
    make a section executable. Duplicate archive member names are an
    infrastructure error, since `ar p <name>` cannot select them uniquely.

The strip is what makes the verdict a property of the code instead of a
property of the build type. A `-g` archive carries DWARF, and `strings -a` over
DWARF reads the debug info's own name tables: every block-scope local, every
struct member, every `struct timeval` field of every system header, every
source path. A Debug archive of this tree answered 831 hits to the Release
archive's 109 and named thirteen "residuals" that no consumer can link (lane P2
shipped without the strip and failed exactly there, on hosted
`ubuntu-24.04 Debug`). A local variable is not a residual surface; a symbol and
a literal are.

Against those two sources the checker matches a fixed residual vocabulary:

  * IDENTIFIER_PATTERNS -- a whole identifier (ARCHIVE_IDENTIFIER: at least
    MIN_IDENTIFIER_LENGTH characters, delimited by non-identifier bytes on both
    sides) that contains one of them must be listed in the first column of an
    ADR table, by its exact name. A two-letter fragment such as the `TV` in
    machine code's `C0"TV"` is never a name. A longer, bare identifier-only
    strings line also needs independent evidence before it is an unruled
    finding (see the residual-census rule below).
  * PHRASE_PATTERNS -- a text (an error message, a label) that contains one of
    them must contain a phrase listed in that column;
  * and every listed name or phrase that the vocabulary matches must still be
    in the archive, so the table cannot go stale in either direction.

R5 lane F6 (AUDIT3-opus2 H11, AUDIT3-opus kres) widened both halves. The
vocabulary now also reads the Pine words that carry no `pine`/`tv` token: the
`strategy()` declaration parameters (`pyramiding`, `default_qty`,
`calc_on_every_tick`, ...), the namespaces with no generic reading
(`syminfo`, `barstate`), the underscore spellings of Pine calls whose
namespace word IS generic (`strategy_entry`, `ta_ema`, `request_security`,
`security_lower_tf`, `session_ismarket`, `gaps_on`, `lookahead_off` -- the
Pine member names are listed, so `strategy_native_*`, `ta_misc` or
`pf_native_lookahead_e` stay the kernel's own), `__name__` sentinel labels,
and the dotted `session.` / `barstate.` texts. A mangled symbol is judged by
the demangled name `nm -C` prints for it, and the platform's C-symbol
underscore (Mach-O `_name`, ELF `name`) is not a second name. And the gate
reads a second surface:

  * the INSTALLED HEADERS -- every header the kernel profile installs (the
    CMake install rule's own exclusions, read from CMakeLists.txt), comments
    stripped: code identifiers and string literals are what a consumer
    compiles against, a comment is not.

R5 INT16b adds a third surface, because whether a string literal's bytes stay
contiguous in the archive is the compiler's decision, not the code's. GCC 13
on x86-64 (the hosted ubuntu-24.04 runner) builds the std::string the kernel
books its own liquidation under from a 16-byte vector constant and an
overlapping 8-byte immediate -- `movdqa .LC168(%rip),%xmm0` ("__kernel_liquida",
packed into .rodata.cst16 beside other constants) and `movabs
$0x5f5f6e6f69746164,%rcx` ("dation__"), in
NativeExecutionConsumer::kernel_submit_liquidation -- because the constexpr
array's address is never taken; clang (macOS) and GCC on aarch64 keep the
array. `strings -a` finds no `__kernel_liquidation__` in that one archive, so a
gate that read only the archive called the ruling stale on Linux x86-64 and
live everywhere else. So the gate also reads

  * the KERNEL SOURCES -- the string literals of the translation units the
    archive was built from (CMakeLists.txt's `set(PINEFORGE_KERNEL_SOURCES
    ...)`, which must be exactly the archive's members) and of the src/
    headers they include, comments stripped and include paths skipped. They
    are judged in both directions, like the other two surfaces: a ruling
    stays live while any surface carries it, and a vocabulary literal a
    kernel TU compiles must have a row even where the compiler split it.

R5 lane H-DOCGATES (AUDIT4-opus X12, kres K4/K5/K11) closes what the fourth
audit passed through the gate:

  * a text is ruled by its exact words. A ruled NAME covers the name -- a
    symbol, a code identifier, a string that is only the name -- and never a
    text around it: the bare words `Pine` and `syminfo`, ruled as names,
    passed "match Pine semantics exactly" and "syminfo.tickerid must be set";
  * the vocabulary reads the camel-case `Tv`/`TV` spelling, the bare
    session-bar flags, the chart-type and trade-date built-ins, the word
    `Pine` in a text and Pine's other dotted namespaces (PINE_NAMESPACES);
  * a row whose second column says "no archive symbol" is held to it: its
    names and texts pass in the installed headers and fail in the archive or
    a kernel source literal;
  * the key line counts the rulings the vocabulary reads, not every
    first-column token of the section (the mechanism tables' `priority`,
    `keep_binding`, ... match no pattern), and --min-ruled-identifiers /
    --min-ruled-texts floor those counts (scripts/ci_verify.py's
    ADR_RULED_IDENTIFIERS_MIN / ADR_RULED_TEXTS_MIN), so a ruling cannot
    leave together with its name unless the change lowers the floor.

The residual census distinguishes a free-standing printable instruction run from a name.
An unruled identifier whose complete stripped `strings` line is that token
needs corroboration from normalized `nm` names, installed-header tokens, or
decoded, adjacent kernel-source string literals. Decoding is separate from
the existing source-literal surface: its findings and locations stay as they
were. Texts, phrase hits and all other surfaces are judged as before. A ruled
bare line still keeps its row present, including header-only enforcement.
This cannot distinguish machine code from data manufactured without a
literal, symbol or header token (for example a character-array initializer
or macro-built data); such an uncorroborated bare line is treated as noise.

Exit 0 when every match is ruled and every ruling is live, 1 on a finding,
2 when the archive, the tools (including the strip tool: the gate fails CLOSED
rather than read debug information), the install rule or the ADR section
cannot be read.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass, replace
import fnmatch
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ADR = ROOT / "docs" / "adr" / "0001-kernel-adapter-boundary.md"
CMAKE_LISTS = ROOT / "CMakeLists.txt"
INCLUDE_ROOT = ROOT / "include"
HEADER_SUFFIXES = (".h", ".hpp")
DEFAULT_ARCHIVE = ROOT / "build-ci-kernel" / "lib" / "libpineforge_kernel.a"
SECTION_HEADING = "## Residual TradingView-named surface in the kernel-only archive"
# The kernel's translation units as CMakeLists.txt lists them -- the one list
# both archives compile -- and the private headers they reach: a quoted
# include resolved beside the including file or under src/.
KERNEL_SOURCES = re.compile(r"set\(\s*PINEFORGE_KERNEL_SOURCES\s+([^)]*)\)")
INCLUDE_DIRECTIVE = re.compile(r"^\s*#\s*include\b")

# Pine v6 member names, for the underscore spellings of calls whose namespace
# word the kernel shares (see IDENTIFIER_PATTERNS). A closed vocabulary, like
# the rest: the language's own, not this tree's.
STRATEGY_MEMBERS = (
    "entry exit close close_all cancel cancel_all order convert_to_account "
    "convert_to_symbol default_entry_qty closedtrades opentrades risk account_currency "
    "avg_losing_trade avg_losing_trade_percent avg_trade avg_trade_percent "
    "avg_winning_trade avg_winning_trade_percent equity eventrades grossloss "
    "grossloss_percent grossprofit grossprofit_percent initial_capital losstrades "
    "margin_liquidation_price max_contracts_held_all max_contracts_held_long "
    "max_contracts_held_short max_drawdown max_drawdown_percent max_runup "
    "max_runup_percent netprofit netprofit_percent openprofit openprofit_percent "
    "position_avg_price position_entry_name position_size wintrades cash fixed "
    "percent_of_equity long short commission direction oca").split()
TA_FUNCTIONS = (
    "accdist alma atr barssince bb bbw cci change cmo cog correlation cross crossover "
    "crossunder cum dev dmi ema falling highest highestbars hma iii kc kcw linreg "
    "lowest lowestbars macd max median mfi min mode mom nvi obv "
    "percentile_linear_interpolation percentile_nearest_rank percentrank "
    "pivot_point_levels pivothigh pivotlow pvi pvt range rci rising rma roc rsi sar "
    "sma stdev stoch supertrend swma tr tsi valuewhen variance vwap vwma wad wma wpr "
    "wvad").split()
REQUEST_FUNCTIONS = (
    "security security_lower_tf financial quandl dividends earnings splits economic "
    "seed currency_rate footprint").split()
SESSION_MEMBERS = (
    "ismarket ispremarket ispostmarket isfirstbar islastbar isfirstbar_regular "
    "islastbar_regular regular extended").split()
BARSTATE_MEMBERS = (
    "isfirst islast ishistory isrealtime isnew isconfirmed islastconfirmedhistory").split()


def _any_of(words: list[str]) -> str:
    """One alternation, longest first so `close_all` wins over `close`."""
    return "(?:" + "|".join(sorted(words, key=len, reverse=True)) + ")"


# The residual vocabulary. Identifier patterns are matched against every whole
# identifier of every `strings` line and every `nm -C` line; phrase patterns
# against the raw line. `pine` excludes the project's own name.
IDENTIFIER_PATTERNS: tuple[tuple[str, re.Pattern[str]], ...] = (
    ("pine", re.compile(r"pine(?!forge)", re.IGNORECASE)),
    ("tradingview", re.compile(r"tradingview", re.IGNORECASE)),
    ("barmerge", re.compile(r"barmerge", re.IGNORECASE)),
    ("coof", re.compile(r"coof", re.IGNORECASE)),
    ("pooc", re.compile(r"pooc", re.IGNORECASE)),
    ("market_admission", re.compile(r"market_admission", re.IGNORECASE)),
    ("calc_on_order_fills", re.compile(r"calc_on_order_fills", re.IGNORECASE)),
    ("process_orders_on_close", re.compile(r"process_orders_on_close", re.IGNORECASE)),
    ("tv", re.compile(r"(?:^|_)tv(?:_|$)", re.IGNORECASE)),
    # R5 lane H-DOCGATES (AUDIT4-opus X12): the camel-case spelling of the
    # platform (`TvRound`, `TVSession`, `kTvStep`), which the `tv` segment
    # above never reads. Two characters after the prefix, the first a capital,
    # so a machine-code run such as `TvV@` or `TVh` is not a name.
    ("Tv/TV camel case", re.compile(r"(?:^|[a-z0-9_])(?:Tv|TV)[A-Z][A-Za-z0-9]")),
    # ... Pine's session-bar flags spelled bare (`islastbar`, not only
    # `session_islastbar`), and the chart-type and trade-date built-ins
    # (`ticker.heikinashi`, `ticker.renko`, `time_tradingday`).
    ("session bar flag", re.compile(r"(?:^|_)is(?:first|last)bar(?:_|$)", re.IGNORECASE)),
    ("chart-type or trade-date built-in",
     re.compile(r"heikin_?ashi|renko|tradingday", re.IGNORECASE)),
    # R5 lane F6: Pine words with no `pine`/`tv` token. The strategy()
    # declaration parameters whose spelling has no generic reading ...
    ("pyramiding", re.compile(r"pyramiding", re.IGNORECASE)),
    ("default_qty", re.compile(r"default_qty", re.IGNORECASE)),
    ("calc_on_every_tick", re.compile(r"calc_on_every_tick", re.IGNORECASE)),
    ("strategy() parameter", re.compile(
        r"backtest_fill_limits_assumption|close_entries_rule|fill_orders_on_standard_ohlc"
        r"|use_bar_magnifier|max_bars_back|calc_bars_count|dynamic_requests",
        re.IGNORECASE)),
    # ... the Pine namespaces with no generic reading ...
    ("syminfo", re.compile(r"syminfo", re.IGNORECASE)),
    ("barstate", re.compile(r"barstate", re.IGNORECASE)),
    # ... and the underscore spelling of a Pine call whose namespace word is
    # also the kernel's own (a strategy, a TA library, a request, a session):
    # only the Pine member names count, so strategy_native_* (the C ABI),
    # ta_misc (a translation unit) or request_is_buy stay generic.
    ("strategy_<member>", re.compile(
        r"(?:^|_)strategy_" + _any_of(STRATEGY_MEMBERS) + r"(?:_|$)", re.IGNORECASE)),
    ("ta_<function>", re.compile(
        r"(?:^|_)ta_" + _any_of(TA_FUNCTIONS) + r"(?:_|$)", re.IGNORECASE)),
    ("request_<function>", re.compile(
        r"(?:^|_)(?:request_" + _any_of(REQUEST_FUNCTIONS) + r"|security_lower_tf)(?:_|$)",
        re.IGNORECASE)),
    ("session_<member>", re.compile(
        r"(?:^|_)session_" + _any_of(SESSION_MEMBERS) + r"(?:_|$)", re.IGNORECASE)),
    ("barmerge constant", re.compile(r"(?:^|_)(?:gaps|lookahead)_o(?:n|ff)(?:_|$)",
                                     re.IGNORECASE)),
)
# A label spelled `__name__` -- the adapter's `__close__` / `__margin_call__`
# family -- is residue wherever the archive holds it as a text. Read in texts
# only: in header CODE the same shape is the compiler's own vocabulary
# (`__attribute__`, `__clang__`).
SENTINEL = ("__sentinel__", re.compile(r"^__[a-z][a-z0-9_]*[a-z0-9]__$"))
# The languages' own identifiers of that shape are not labels: C99/C++11's
# predefined `__func__` (a sanitizer build names every function's `__func__`
# array in its global descriptors) and the GNU alternate keyword spellings.
LANGUAGE_DUNDERS = frozenset((
    "__func__ __attribute__ __asm__ __inline__ __restrict__ __typeof__ __volatile__ "
    "__extension__ __alignof__ __const__ __signed__ __label__ __real__ __imag__ "
    "__complex__").split())
# AddressSanitizer's stack-frame description, one rodata string per
# instrumented frame: a local count, then offset / size / name-length / name
# for each local ("3 32 8 6 s.addr 64 8 12 session.addr 96 16 11 ref.tmp:701").
# It names block-scope locals, exactly what the debug information does, and a
# local is not a residual surface (lane P2b), so the line is not read.
SANITIZER_FRAME = re.compile(r"^\d+(?: \d+ \d+ \d+ \S+)+$")
# An Itanium-mangled symbol as the symbol table spells it (ELF `_Z...`,
# Mach-O `__Z...`). `nm -C` prints the same symbol demangled, and that line
# is the one judged: one symbol is one finding, under its own name.
MANGLED = re.compile(r"^_{1,2}Z[0-9A-Z]")
# A dotted Pine namespace call is a text; the project's own source file of the
# same stem is not. `include/pineforge/ta.hpp` is a header, and an ASan build
# writes every such path into rodata as a real string literal (the global
# descriptors), so the strip alone does not settle it -- the suffix does. This
# is the same carve-out `pine(?!forge)` makes for the project's own name, and
# it hides no Pine built-in: none is spelled `h`, `hpp`, `cpp`, ...
NOT_A_SOURCE_FILE = r"(?!(?:h|hpp|hh|hxx|c|cc|cpp|cxx|inc|ipp)(?![A-Za-z0-9_]))"
# R5 lane H-DOCGATES (AUDIT4-opus X12): Pine's other dotted namespaces, whose
# member texts (`timeframe.change`, `input.int`, `str.format`, `math.sum`,
# `matrix.new`, `line.get_price`, `xloc.bar_index`, `syminfo.tickerid`,
# `format.mintick`, `currency.USD`, `dayofweek.monday`) no pattern above read.
# The namespace must start the dotted run -- `l_switch.table.<symbol>`, a
# compiler's switch-table label, is not Pine's `table.` -- and the member must
# not be a C/C++ file suffix (`map.hpp`, `color.hpp` are this project's).
PINE_NAMESPACES = (
    "syminfo timeframe input str math matrix map array line linefill label box table "
    "polyline xloc yloc format dayofweek currency color chart ticker plot hline").split()
PHRASE_PATTERNS: tuple[tuple[str, re.Pattern[str]], ...] = (
    # R5 lane H-DOCGATES: the word Pine in a text is a claim about the
    # language, so a text holding it needs its own row; a ruled identifier
    # that happens to be spelled `Pine...` never covers it.
    ("Pine prose", re.compile(r"\bpine\b", re.IGNORECASE)),
    ("strategy.", re.compile(r"\bstrategy\." + NOT_A_SOURCE_FILE + r"[a-z_]{2,}")),
    ("ta.", re.compile(r"\bta\." + NOT_A_SOURCE_FILE + r"[a-z_]{2,}")),
    ("request.security", re.compile(r"request\.security")),
    ("barmerge.", re.compile(r"\bbarmerge\." + NOT_A_SOURCE_FILE + r"[a-z_]{2,}")),
    ("__margin_call__", re.compile(r"__margin_call__")),
    # R5 lane F6: the two dotted namespaces lane F6 reads name Pine members
    # only -- `session` is also the kernel's own word, and a text such as
    # "session.start" is not Pine's.
    ("session.", re.compile(r"\bsession\." + _any_of(SESSION_MEMBERS) + r"\b")),
    ("barstate.", re.compile(r"\bbarstate\." + _any_of(BARSTATE_MEMBERS) + r"\b")),
    ("dotted Pine namespace", re.compile(
        r"(?<![A-Za-z0-9_.])" + _any_of(PINE_NAMESPACES) + r"\."
        + NOT_A_SOURCE_FILE + r"[A-Za-z_][A-Za-z0-9_]*")),
)
# A C/C++ name as the ADR spells it, used to read the ruling tables.
IDENTIFIER = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")
# A name as it appears in the archive: a maximal identifier run, delimited by a
# non-identifier byte on both sides, at least MIN_IDENTIFIER_LENGTH long. The
# left-hand lookbehind is what makes it maximal (`0abc` is not the name `abc`),
# and the length floor rejects the shortest machine-code fragments:
# the shortest vocabulary hit needs three characters anyway (`_tv`, `tv_`), so
# the floor costs the gate no reach.
MIN_IDENTIFIER_LENGTH = 3
ARCHIVE_IDENTIFIER = re.compile(
    r"(?<![A-Za-z0-9_])[A-Za-z_][A-Za-z0-9_]{%d,}(?![A-Za-z0-9_])"
    % (MIN_IDENTIFIER_LENGTH - 1))
BACKTICKED = re.compile(r"``(.*?)``|`([^`]+)`")

# How to write a copy of the archive without its debug information, in the
# order the checker tries them. All three keep the archive an archive and keep
# every symbol and every literal; they differ only in which toolchain ships
# them. `objcopy` is binutils, installed on the hosted ubuntu-24.04 image with
# the toolchain; `strip -S -o` is Apple's strip on the hosted macOS image,
# where no objcopy of any spelling exists (`xcrun --find llvm-objcopy` fails).
# GNU strip understands the same `-S -o` spelling, so the last row alone would
# already cover both runners; the objcopy rows are preferred because they say
# "copy without debug" instead of "strip into a copy".
STRIP_TOOLS: tuple[tuple[str, tuple[str, ...]], ...] = (
    ("llvm-objcopy", ("llvm-objcopy", "--strip-debug", "{input}", "{output}")),
    ("objcopy", ("objcopy", "--strip-debug", "{input}", "{output}")),
    ("strip", ("strip", "-S", "-o", "{output}", "{input}")),
)

# Mach-O and ELF object files need no platform tool to identify their
# data/string sections.  In particular, macOS's `strings -a` has no section
# selector, and running it over an object file is what let instruction bytes
# become false residuals.
MACHO_MAGICS: dict[bytes, tuple[str, bool]] = {
    b"\xfe\xed\xfa\xce": (">", False),
    b"\xce\xfa\xed\xfe": ("<", False),
    b"\xfe\xed\xfa\xcf": (">", True),
    b"\xcf\xfa\xed\xfe": ("<", True),
}
FAT_MAGICS: dict[bytes, tuple[str, bool]] = {
    b"\xca\xfe\xba\xbe": (">", False),
    b"\xbe\xba\xfe\xca": ("<", False),
    b"\xca\xfe\xba\xbf": (">", True),
    b"\xbf\xba\xfe\xca": ("<", True),
}
ELF_EXECUTABLE = 0x4
ELF_NOBITS = 8
# ELF metadata is identified by type, not an allow-list of data names:
# SHT_NULL (also the extended-count carrier), SYMTAB/STRTAB/DYNSYM and
# SYMTAB_SHNDX describe names that nm reads independently; RELA/REL/RELR
# contain relocation records, not literal payloads.
ELF_METADATA_TYPES = frozenset((0, 2, 3, 4, 9, 11, 18, 19))
# DWARF (including compressed/split variants) and debugger index/link files
# describe the build, not a consumer's data/string literals.
ELF_DEBUG_SECTION_NAMES = frozenset((
    ".debug", ".zdebug", ".gdb_index", ".gnu_debuglink", ".gnu_debugaltlink",
))
ELF_DEBUG_SECTION_PREFIXES = (".debug_", ".zdebug_")
MACHO_ZERO_FILL_TYPES = frozenset((1, 0xC, 0x12))
MACHO_INSTRUCTIONS = 0x80000400  # S_ATTR_PURE_INSTRUCTIONS / S_ATTR_SOME_INSTRUCTIONS
MACHO_DEBUG = 0x02000000  # S_ATTR_DEBUG
# __DWARF holds debug data; __LINKEDIT holds linker tables, not literals.
# Mach-O symbol/string tables and section relocation records are otherwise
# outside section payloads (symoff/stroff/reloff) and are never read here.
MACHO_METADATA_SEGMENTS = frozenset(("__DWARF", "__LINKEDIT"))


class InfrastructureError(Exception):
    """The measurement could not be taken; exit status 2."""


@dataclass(frozen=True)
class Hit:
    kind: str      # "identifier" or "phrase"
    token: str     # the identifier, or the whole text for a phrase hit
    pattern: str
    source: str    # "strings", "nm", "header" (code), "header-literal" or "source-literal"
    line: str      # the text with its location, as a finding prints it
    text: str = "" # the text itself: the line of `strings`/`nm`, the code line, the literal


@dataclass(frozen=True)
class Finding:
    kind: str      # "unruled" or "stale"
    token: str
    detail: str

    def __str__(self) -> str:
        return f"{self.kind} {self.token!r}: {self.detail}"


@dataclass(frozen=True)
class Ruled:
    identifiers: frozenset[str]
    phrases: frozenset[str]
    # R5 lane H-DOCGATES: the names and texts whose row says they are
    # header-only ("... so no archive symbol" in its second column). The
    # installed headers carry them; the archive and the kernel's own literals
    # must not.
    header_only: frozenset[str] = frozenset()
    # The texts whose row says a build with NDEBUG defined never carries them
    # ("absent under NDEBUG" in its second column): an `assert` text the
    # debug and sanitizers profiles compile in and release does not. Such a
    # ruling is not stale when no surface carries it.
    debug_only: frozenset[str] = frozenset()


# The words a row's second column uses for a name the kernel profile installs
# but never compiles into the archive: the gate holds the row to that claim.
HEADER_ONLY_MARK = "no archive symbol"
DEBUG_ONLY_MARK = "absent under NDEBUG"


def ruled_entries(adr_text: str) -> Ruled:
    """The first column of every table row in the ADR's residual section.

    Single backticks enclose a token with whitespace trimmed. Double backticks
    preserve single backticks and drop one padding space at each end if both
    ends have one.

    A backticked token that is a plain identifier is ruled by name; a token with
    spaces or punctuation is a ruled text, and it rules exactly that text (a
    text is covered only by a row that spells all of it -- R5 lane
    H-DOCGATES); a token with a path separator is a citation, not a ruling. A
    row whose second column says "no archive symbol" rules its identifiers for
    the installed headers only, names and texts alike."""
    start = adr_text.find(SECTION_HEADING)
    if start < 0:
        raise InfrastructureError("ADR section not found: " + SECTION_HEADING)
    section = adr_text[start + len(SECTION_HEADING):]
    following = re.search(r"\n## ", section)
    if following:
        section = section[:following.start()]
    identifiers: set[str] = set()
    phrases: set[str] = set()
    header_only: set[str] = set()
    debug_only: set[str] = set()
    for line in section.splitlines():
        if not line.startswith("|"):
            continue
        cells = line.split("|")
        first = cells[1]
        scoped = len(cells) > 2 and HEADER_ONLY_MARK in cells[2]
        debug = len(cells) > 2 and DEBUG_ONLY_MARK in cells[2]
        for double, single in BACKTICKED.findall(first):
            if double.startswith(" ") and double.endswith(" "):
                double = double[1:-1]
            token = double or single.strip()
            if "/" in token:
                continue
            if IDENTIFIER.fullmatch(token):
                identifiers.add(token)
                if scoped:
                    header_only.add(token)
            else:
                phrases.add(token)
                if scoped:
                    header_only.add(token)
                if debug:
                    debug_only.add(token)
    if not identifiers:
        raise InfrastructureError("ADR residual section lists no ruled identifier")
    return Ruled(frozenset(identifiers), frozenset(phrases), frozenset(header_only),
                 frozenset(debug_only))


def scan(lines: list[str], source: str, *, texts: bool = True,
         locations: list[str] | None = None) -> list[Hit]:
    """The vocabulary's hits in `lines`.

    `texts` says whether the lines are texts -- archive strings, symbol lines,
    header string literals -- which the sentinel and phrase patterns read; a
    header's code (literals blanked) is not. A mangled token is skipped: its
    symbol is judged by the demangled line `nm -C` prints for it."""
    hits: list[Hit] = []
    for index, raw in enumerate(lines):
        line = raw.rstrip("\n")
        if source == "strings" and SANITIZER_FRAME.match(line):
            continue
        where = f"{locations[index]}: {line}" if locations is not None else line
        for identifier in sorted(set(ARCHIVE_IDENTIFIER.findall(line))):
            if MANGLED.match(identifier) or identifier in LANGUAGE_DUNDERS:
                continue
            if SENTINEL[1].match(identifier):
                if texts:
                    hits.append(Hit("identifier", identifier, SENTINEL[0], source, where, line))
                continue
            for name, pattern in IDENTIFIER_PATTERNS:
                if pattern.search(identifier):
                    hits.append(Hit("identifier", identifier, name, source, where, line))
                    break
        if texts:
            phrase_line = CLONE_SUFFIX.sub("", line) if source in ("strings", "nm") else line
            for name, pattern in PHRASE_PATTERNS:
                if pattern.search(phrase_line):
                    hits.append(Hit("phrase", line, name, source, where, line))
                    break
    return hits


def symbol_name(token: str, source: str) -> str:
    """A symbol's name as the ADR spells it: Mach-O prefixes every C symbol
    with one `_` that ELF does not, so `_strategy_position_size` and
    `strategy_position_size` are one name. Header text carries no decoration."""
    if source in ("strings", "nm") and token.startswith("_") and not token.startswith("__"):
        return token[1:]
    return token


# The suffixes a compiler appends to a symbol it splits or clones -- GCC's
# `.cold` / `.part.N` / `.isra.N` / `.constprop.N` / `.lto_priv.N`, clang's
# `.cold.N` / `.llvm.N` -- which the ELF and Mach-O string tables print as
# `strategy_set_syminfo_type.cold`: still one symbol's name, never a text
# (x86-64 GCC 13's kernel archive carries seven such names of ruled exports).
CLONE_SUFFIX = re.compile(
    r"(?:\.(?:cold|part|isra|constprop|lto_priv|localalias|llvm|clone|specialized)"
    r"(?:\.\d+)*)+$")

# A type's name as UndefinedBehaviorSanitizer stores it in a sanitizer build's
# type descriptors -- quoted, with GCC's elaborated keyword (`'struct SymInfo'`)
# or clang's qualified name (`'pineforge::SymInfo'`). The line IS the type's
# name, so its identifiers are judged as names, not as a text.
SANITIZER_TYPE_NAME = re.compile(
    r"^'(?:(?:struct|class|union|enum)\s+)?[A-Za-z_][\w:<>,\s*&\[\]]*'$")

# Bytes of the constant that lies before a string literal. An unoptimized build
# keeps literals in .rodata beside other constants, and `strings` starts a line
# at the first printable byte: `=matrix.inv` is the last byte of a number and
# the literal `matrix.inv`. A literal ends at its NUL, so only the front of a
# line can be foreign, by no more than one eight-byte constant. Letters and
# spaces never count as such bytes: words before a text make it another text.
NEIGHBOUR_BYTES = re.compile(r"[^A-Za-z_\s]{1,8}(?=[A-Za-z_])")

# The surfaces whose lines are texts a program prints or compiles in: an archive
# string, a header literal, a kernel-source literal. (A symbol line and a code
# line are names.)
TEXT_SOURCES = frozenset(("strings", "header-literal", "source-literal"))
# The surfaces a header-only ruling must never appear on.
ARCHIVE_SOURCES = frozenset(("strings", "nm", "source-literal"))


def is_text(hit: Hit) -> bool:
    """A hit inside a text of several words, rather than a line that IS a name
    (a symbol-table string, a one-name literal). R5 lane H-DOCGATES: a ruled
    name inside such a text never covers it -- `PineMap` or `syminfo` ruled
    as names used to pass "match Pine semantics exactly" and "syminfo.tickerid
    must be set"; the text is ruled by its own words or not at all."""
    if hit.source not in TEXT_SOURCES:
        return False
    text = hit.text.strip()
    if hit.source == "strings":
        text = CLONE_SUFFIX.sub("", text)
        if SANITIZER_TYPE_NAME.match(text):
            return False
    return ARCHIVE_IDENTIFIER.fullmatch(text) is None


def without_neighbour_bytes(hit: Hit, ruled: Ruled) -> Hit:
    """An archive string without the bytes of the constant before it. They come
    off only when what is left is exactly a ruled text or a ruled name; every
    other line is judged, and reported, as `strings` printed it."""
    text = hit.text.strip()
    foreign = NEIGHBOUR_BYTES.match(text) if hit.source == "strings" else None
    if foreign and text not in ruled.phrases:
        rest = text[foreign.end():]
        if rest in ruled.phrases or rest in ruled.identifiers:
            return replace(hit, text=rest)
    return hit


def vocabulary_text(text: str) -> bool:
    """Whether the vocabulary reads anything in `text` (the rulings it counts)."""
    return bool(scan([text], "strings"))


def vocabulary_name(identifier: str) -> bool:
    return (any(pattern.search(identifier) for _, pattern in IDENTIFIER_PATTERNS)
            or bool(SENTINEL[1].match(identifier)))


def evaluate(strings_lines: list[str], nm_lines: list[str], ruled: Ruled,
             header_lines: tuple[list[str], list[str], list[str], list[str]] | None = None,
             source_literals: tuple[list[str], list[str]] | None = None,
             source_identifiers: set[str] | frozenset[str] = frozenset()
             ) -> tuple[list[Finding], dict[str, int]]:
    """Judge the archive's two surfaces and, when given, the installed headers'
    (code lines and their locations, literal texts and theirs; see
    read_headers) and the kernel sources' string literals (texts and their
    locations; see read_source_literals). `source_identifiers` is independent
    evidence from decoded, joined literals, not another finding surface."""
    nm_hits = scan(nm_lines, "nm")
    hits = scan(strings_lines, "strings") + nm_hits
    header_hits: list[Hit] = []
    if header_lines is not None:
        code, code_where, literals, literal_where = header_lines
        header_hits = (scan(code, "header", texts=False, locations=code_where)
                       + scan(literals, "header-literal", locations=literal_where))
    source_hits: list[Hit] = []
    if source_literals is not None:
        texts, where = source_literals
        source_hits = scan(texts, "source-literal", locations=where)
    corroborated = (set(source_identifiers)
                    | {symbol_name(hit.token, "nm") for hit in nm_hits
                       if hit.kind == "identifier"}
                    | {hit.token for hit in header_hits if hit.kind == "identifier"})
    findings: list[Finding] = []
    present: set[str] = set()
    covered: set[str] = set()
    reported: set[tuple[str, str]] = set()

    def report(kind: str, token: str, detail: str) -> None:
        if (kind, token) not in reported:
            reported.add((kind, token))
            findings.append(Finding("unruled", token, detail))

    for hit in hits + header_hits + source_hits:
        hit = without_neighbour_bytes(hit, ruled)
        if is_text(hit) or hit.kind == "phrase":
            # A text is ruled by its exact words, ends trimmed (a table cell
            # cannot carry a trailing space); an nm line is a symbol line, and
            # only a phrase of the vocabulary makes it a text.
            text = hit.text.strip()
            if text in ruled.phrases:
                if text in ruled.header_only and hit.source in ARCHIVE_SOURCES:
                    report("text", text[:160],
                           f"ruled for the installed headers only (its row says "
                           f"'{HEADER_ONLY_MARK}'), but {hit.source} carries it")
                else:
                    covered.add(text)
                continue
            if hit.kind == "identifier":
                name = symbol_name(hit.token, hit.source)
                if hit.token not in ruled.identifiers and name not in ruled.identifiers:
                    report("identifier", name,
                           f"identifier matches residual vocabulary {hit.pattern!r} via "
                           f"{hit.source} and has no ADR-0001 row: {hit.line[:160]}")
                    continue
                report("text", hit.text[:160],
                       f"text names the ruled identifier {name!r} via {hit.source}, and a "
                       "ruled name never covers a text: the text needs its own ADR-0001 "
                       "row, spelled exactly")
                continue
            report("text", hit.text[:160],
                   f"text matches residual vocabulary {hit.pattern!r} via {hit.source} "
                   "and no ADR-0001 row spells it")
            continue
        name = symbol_name(hit.token, hit.source)
        ruled_as = next((candidate for candidate in (hit.token, name)
                         if candidate in ruled.identifiers), None)
        if ruled_as is None:
            # Only the finding is suppressed: raw hits and ruled-row presence
            # retain their old meaning. Never filter texts or phrase hits.
            if (hit.source == "strings" and hit.text.strip() == hit.token
                    and hit.token not in corroborated and name not in corroborated):
                continue
            report("identifier", name,
                   f"identifier matches residual vocabulary {hit.pattern!r} via {hit.source} "
                   f"and has no ADR-0001 row: {hit.line[:160]}")
        elif ruled_as in ruled.header_only and hit.source in ARCHIVE_SOURCES:
            report("identifier", name,
                   f"ruled for the installed headers only (its row says "
                   f"'{HEADER_ONLY_MARK}'), but {hit.source} carries it: {hit.line[:160]}")
        else:
            present.add(ruled_as)
    for identifier in sorted(ruled.identifiers):
        if identifier in present:
            continue
        if vocabulary_name(identifier):
            findings.append(Finding(
                "stale", identifier,
                "ruled in ADR-0001 but no longer in the archive, the installed headers or "
                "a kernel source literal; drop its row"))
    for phrase in sorted(ruled.phrases):
        if phrase in covered or phrase in ruled.debug_only:
            continue
        if vocabulary_text(phrase):
            findings.append(Finding(
                "stale", phrase,
                "ruled in ADR-0001 but no archive, header or kernel source text is exactly "
                "this; drop its row"))
    summary = {
        "hits": len(hits),
        "identifierHits": sum(1 for hit in hits if hit.kind == "identifier"),
        "phraseHits": sum(1 for hit in hits if hit.kind == "phrase"),
        "headerHits": len(header_hits),
        "sourceHits": len(source_hits),
        "ruledIdentifiersPresent": len(present),
        "ruledPhrasesCovered": len(covered),
        # R5 lane H-DOCGATES (AUDIT4-opus K5): the rulings the vocabulary
        # reads. The mechanism tables' first columns (`priority`,
        # `keep_binding`, `NativeRunSpec::event_retention`, ...) are parsed
        # too, but no pattern matches them, so they are neither residue nor
        # rulings and are not counted.
        "ruledIdentifiers": sum(1 for identifier in ruled.identifiers
                                if vocabulary_name(identifier)),
        "ruledPhrases": sum(1 for phrase in ruled.phrases if vocabulary_text(phrase)),
        "findings": len(findings),
    }
    return findings, summary


def kernel_install_exclusions(cmake_text: str) -> frozenset[str]:
    """The directory patterns the kernel-only header install excludes.

    CMakeLists.txt installs include/pineforge in both profiles; the kernel-only
    rule is the one call carrying `PATTERN "<name>" EXCLUDE` clauses. Reading
    it here keeps one source of truth for what the kernel profile ships."""
    calls = [match.group(0) for match in re.finditer(
        r"install\(\s*DIRECTORY\s+include/pineforge\b[^)]*\)", cmake_text)]
    excluding = [call for call in calls if re.search(r"\bEXCLUDE\b", call)]
    if len(excluding) != 1:
        raise InfrastructureError(
            "CMakeLists.txt: expected exactly one kernel-only install(DIRECTORY "
            f"include/pineforge ... EXCLUDE) rule, found {len(excluding)}")
    names = re.findall(r'PATTERN\s+"([^"]+)"\s+EXCLUDE', excluding[0])
    if not names:
        raise InfrastructureError("CMakeLists.txt: the kernel-only install rule names no "
                                  "excluded pattern")
    return frozenset(names)


def kernel_profile_headers(include_root: Path, cmake_text: str | None = None) -> list[Path]:
    """Every header under `include_root`/pineforge the kernel profile installs.

    `include_root` is this tree's include/ or an installed prefix's include/;
    either way the install rule's exclusions apply, component by component,
    as CMake's PATTERN ... EXCLUDE does."""
    excluded = kernel_install_exclusions(
        CMAKE_LISTS.read_text(encoding="utf-8") if cmake_text is None else cmake_text)
    base = include_root / "pineforge"
    if not base.is_dir():
        raise InfrastructureError("no pineforge/ header tree under " + str(include_root))
    headers = []
    for path in sorted(base.rglob("*")):
        if not path.is_file() or path.suffix not in HEADER_SUFFIXES:
            continue
        parts = path.relative_to(base).parts
        if any(fnmatch.fnmatchcase(part, pattern) for part in parts for pattern in excluded):
            continue
        headers.append(path)
    return headers


_IDENT_CHARS = frozenset("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_")
_HEX_DIGITS = frozenset("0123456789abcdefABCDEF")
_SIMPLE_ESCAPES = {
    "'": "'", '"': '"', "?": "?", "\\": "\\",
    "a": "\a", "b": "\b", "f": "\f", "n": "\n",
    "r": "\r", "t": "\t", "v": "\v",
}


def decode_string_literal(spelling: str) -> str:
    """Decode ordinary C++17 literal contents, without Python escape rules.

    Numeric escapes consume all hex digits or at most three octal digits;
    universal escapes consume exactly four/eight. Fail closed on unsupported
    escapes or out-of-range numeric bytes rather than silently lose evidence.
    Backslash-newline splicing precedes escape interpretation.
    """
    spelling = spelling.replace("\\\r\n", "").replace("\\\n", "")
    out: list[str] = []
    i = 0
    while i < len(spelling):
        if spelling[i] != "\\":
            out.append(spelling[i])
            i += 1
            continue
        i += 1
        if i == len(spelling):
            raise InfrastructureError("incomplete escape in a string literal")
        escape = spelling[i]
        i += 1
        if escape in _SIMPLE_ESCAPES:
            out.append(_SIMPLE_ESCAPES[escape])
            continue
        if escape in "01234567":
            start = i - 1
            while i < min(start + 3, len(spelling)) and spelling[i] in "01234567":
                i += 1
            value = int(spelling[start:i], 8)
        elif escape == "x":
            start = i
            while i < len(spelling) and spelling[i] in _HEX_DIGITS:
                i += 1
            if i == start:
                raise InfrastructureError("empty hexadecimal escape in a string literal")
            value = int(spelling[start:i], 16)
        elif escape in ("u", "U"):
            width = 4 if escape == "u" else 8
            digits = spelling[i:i + width]
            if len(digits) != width or any(c not in _HEX_DIGITS for c in digits):
                raise InfrastructureError("incomplete universal escape in a string literal")
            value = int(digits, 16)
            if value > 0x10FFFF or 0xD800 <= value <= 0xDFFF:
                raise InfrastructureError("invalid universal escape in a string literal")
            out.append(chr(value))
            i += width
            continue
        else:
            raise InfrastructureError("unsupported string-literal escape: \\" + escape)
        if value > 0xFF:
            raise InfrastructureError("numeric string-literal escape exceeds one byte")
        out.append(chr(value))
    return "".join(out)


def split_code_and_literals(source: str, *,
                            decoded_literals: list[tuple[int, str]] | None = None
                            ) -> tuple[str, list[tuple[int, str]]]:
    """C/C++ text without its comments, string literals blanked to "", and the
    literals' contents (between the quotes) with their 1-based line numbers.

    Lexical, not regex: a `//` or `/*` inside a literal never opens a comment,
    raw strings R"d(...)d" are literals, a digit separator is not a character
    literal, and a backslash-newline continues a line comment. Newlines are
    kept, so every code line keeps its number. Optional `decoded_literals`
    receives decoded, joined values for corroboration only; the return value
    always preserves the legacy spellings and locations."""
    out: list[str] = []
    literals: list[tuple[int, str]] = []
    decoded: list[tuple[int, int, int, str, bool]] = []
    i, n, line = 0, len(source), 1
    while i < n:
        c = source[i]
        if source.startswith("//", i):
            j = i + 2
            while j < n and not (source[j] == "\n" and source[j - 1] != "\\"):
                if source[j] == "\n":
                    line += 1
                    out.append("\n")
                j += 1
            i = j
            continue
        if source.startswith("/*", i):
            j = source.find("*/", i + 2)
            if j < 0:
                raise InfrastructureError("unterminated block comment")
            newlines = source.count("\n", i, j)
            out.append(" " + "\n" * newlines)
            line += newlines
            i = j + 2
            continue
        if c == '"':
            k = i - 1
            while k >= 0 and source[k] in _IDENT_CHARS:
                k -= 1
            prefix = source[k + 1:i]
            raw = prefix in ("R", "u8R", "uR", "UR", "LR")
            if raw:
                open_paren = source.find("(", i + 1)
                close = source.find(")" + source[i + 1:open_paren] + '"', open_paren + 1)
                if open_paren < 0 or close < 0:
                    raise InfrastructureError("unterminated raw string")
                end = close + (open_paren - i - 1) + 2
            else:
                end = i + 1
                while end < n and source[end] != '"':
                    if source[end] == "\\":
                        end += 1
                    elif source[end] == "\n":
                        raise InfrastructureError("newline in a string literal")
                    end += 1
                end += 1
            literals.append((line, source[i + 1:end - 1]))
            if decoded_literals is not None:
                if end > n or source[end - 1] != '"':
                    raise InfrastructureError("unterminated string literal")
                value = (source[open_paren + 1:close] if raw
                         else source[i + 1:end - 1])
                start = k + 1 if prefix in ("", "u8", "u", "U", "L",
                                          "R", "u8R", "uR", "UR", "LR") else i
                decoded.append((start, end, source.count("\n", 0, i) + 1, value, raw))
            newlines = source.count("\n", i, end)
            out.append('""' + "\n" * newlines)
            line += newlines
            i = end
            continue
        if c == "'":
            k = i - 1
            while k >= 0 and source[k] in _IDENT_CHARS:
                k -= 1
            if source[k + 1:i][:1].isdigit():
                out.append(c)
                i += 1
                continue
            end = i + 1
            while end < n and source[end] != "'":
                if source[end] == "\\":
                    end += 1
                end += 1
            out.append(source[i:end + 1])
            i = end + 1
            continue
        if c == "\n":
            line += 1
        out.append(c)
        i += 1
    code = "".join(out)
    if decoded_literals is not None:
        # Use blanked code to recognize directives: a '#' inside a literal or
        # comment is not a directive. Includes are paths, not escaped strings.
        directives: set[int] = set()
        includes: set[int] = set()
        logical = ""
        for number, content in enumerate(code.split("\n"), start=1):
            logical += content
            if logical.lstrip().startswith("#"):
                directives.add(number)
                if INCLUDE_DIRECTIVE.match(logical):
                    includes.add(number)
            if logical.endswith("\\"):
                logical = logical[:-1]
            else:
                logical = ""
        previous_end: int | None = None
        previous_directive = False
        joined_line, joined = 0, ""
        for start, end, number, value, raw in decoded:
            if number in includes:
                if previous_end is not None:
                    decoded_literals.append((joined_line, joined))
                previous_end = None
                continue
            value = value if raw else decode_string_literal(value)
            gap = source[previous_end:start] if previous_end is not None else ""
            gap = gap.replace("\\\r\n", "").replace("\\\n", "")
            if (previous_end is not None
                    and not (previous_directive and "\n" in gap)
                    and not split_code_and_literals(gap)[0].strip()):
                joined += value
            else:
                if previous_end is not None:
                    decoded_literals.append((joined_line, joined))
                joined_line, joined = number, value
                previous_directive = number in directives
            previous_end = end
        if previous_end is not None:
            decoded_literals.append((joined_line, joined))
    return code, literals


def read_headers(include_root: Path, headers: list[Path]
                 ) -> tuple[list[str], list[str], list[str], list[str]]:
    """The installed headers as the gate reads them: code lines (comments
    stripped, literals blanked) with their `file:line` locations, and string
    literals with theirs."""
    code: list[str] = []
    code_where: list[str] = []
    literals: list[str] = []
    literal_where: list[str] = []
    for header in headers:
        relative = header.relative_to(include_root).as_posix()
        text, found = split_code_and_literals(header.read_text(encoding="utf-8"))
        for number, content in enumerate(text.split("\n"), start=1):
            if content.strip():
                code.append(content)
                code_where.append(f"{relative}:{number}")
        for number, literal in found:
            literals.append(literal)
            literal_where.append(f"{relative}:{number}")
    return code, code_where, literals, literal_where


def kernel_translation_units(cmake_text: str) -> list[str]:
    """The kernel TUs, repository-relative, as `set(PINEFORGE_KERNEL_SOURCES ...)`
    lists them in CMakeLists.txt -- the one list both archives compile."""
    calls = KERNEL_SOURCES.findall(cmake_text)
    if len(calls) != 1:
        raise InfrastructureError("CMakeLists.txt: expected exactly one "
                                  "set(PINEFORGE_KERNEL_SOURCES ...), found " + str(len(calls)))
    units = calls[0].split()
    if not units:
        raise InfrastructureError("CMakeLists.txt: PINEFORGE_KERNEL_SOURCES lists no "
                                  "translation unit")
    return units


def archive_members(archive: Path) -> list[str]:
    """The object members `ar t` lists, rejecting ambiguous duplicate names.

    `ar p <name>` reads the first occurrence, so accepting duplicates would
    silently miss later members. An archive's symbol index is not in `ar t`.
    """
    members: list[str] = []
    seen: set[str] = set()
    for line in run_tool(["ar", "t", str(archive)]).splitlines():
        member = line.strip()
        if not member:
            continue
        if member in seen:
            raise InfrastructureError(f"duplicate archive member {member!r}: {archive}")
        seen.add(member)
        if member.endswith(".o"):
            members.append(member)
    return members


def kernel_source_files(root: Path, cmake_text: str, members: list[str]) -> list[Path]:
    """The translation units `members` were compiled from, then the src/ headers
    they include.

    The archive must be exactly CMakeLists.txt's kernel list -- CMake names
    each member `<file>.o` -- so the literals read are the ones this archive
    compiled, never a source-layer TU's (src/compat/pine/ has a
    reservation_expansion.cpp too). A header outside src/ is either an
    installed one, already its own surface, or a system header."""
    units = kernel_translation_units(cmake_text)
    expected = [Path(unit).name + ".o" for unit in units]
    if len(set(expected)) != len(expected):
        raise InfrastructureError("PINEFORGE_KERNEL_SOURCES lists two translation units "
                                  "of one file name")
    missing = sorted(set(expected) - set(members))
    extra = sorted(set(members) - set(expected))
    if missing or extra:
        raise InfrastructureError(
            "the archive's members are not CMakeLists.txt's PINEFORGE_KERNEL_SOURCES ("
            + "; ".join(part for part in ("missing " + " ".join(missing) if missing else "",
                                          "extra " + " ".join(extra) if extra else "")
                        if part) + ")")
    source_root = (root / "src").resolve()
    files: list[Path] = []
    seen: set[Path] = set()
    pending = [root / unit for unit in units]
    while pending:
        path = pending.pop(0)
        resolved = path.resolve()
        if resolved in seen:
            continue
        if not path.is_file():
            raise InfrastructureError("kernel source is missing: " + str(path))
        seen.add(resolved)
        files.append(path)
        text = path.read_text(encoding="utf-8")
        lines = text.split("\n")
        for number, literal in split_code_and_literals(text)[1]:
            if not INCLUDE_DIRECTIVE.match(lines[number - 1]):
                continue
            for base in (path.parent, root / "src"):
                candidate = (base / literal).resolve()
                if candidate.is_file():
                    if candidate.is_relative_to(source_root) and candidate not in seen:
                        pending.append(candidate)
                    break
    return files


def repository_path(path: Path, root: Path) -> str:
    """`path` as a location under `root`, or as given when it lies elsewhere."""
    try:
        return path.resolve().relative_to(root.resolve()).as_posix()
    except ValueError:
        return str(path)


def read_source_literals(root: Path, files: list[Path], *,
                         corroborating_identifiers: set[str] | None = None
                         ) -> tuple[list[str], list[str]]:
    """The string literals of `files` with their `file:line` locations: comments
    stripped (split_code_and_literals), an include directive's path skipped.
    When requested, fill a separate set from decoded, joined values without
    changing the legacy surface returned to the finding/stale-row evaluator."""
    literals: list[str] = []
    where: list[str] = []
    for path in files:
        text = path.read_text(encoding="utf-8")
        lines = text.split("\n")
        relative = repository_path(path, root)
        decoded: list[tuple[int, str]] | None = (
            [] if corroborating_identifiers is not None else None)
        for number, literal in split_code_and_literals(text, decoded_literals=decoded)[1]:
            if INCLUDE_DIRECTIVE.match(lines[number - 1]):
                continue
            literals.append(literal)
            where.append(f"{relative}:{number}")
        if corroborating_identifiers is not None and decoded is not None:
            for number, literal in decoded:
                if not INCLUDE_DIRECTIVE.match(lines[number - 1]):
                    corroborating_identifiers.update(ARCHIVE_IDENTIFIER.findall(literal))
    return literals, where


def _bounded_slice(data: bytes, offset: int, size: int, label: str) -> bytes:
    if offset < 0 or size < 0 or offset > len(data) - size:
        raise InfrastructureError(
            f"{label} is outside its object ({offset}+{size}, {len(data)} bytes)")
    return data[offset:offset + size]


def _unpack(data: bytes, format_string: str, offset: int, label: str) -> tuple:
    try:
        return struct.unpack_from(format_string, data, offset)
    except struct.error as error:
        raise InfrastructureError(f"malformed {label}: {error}") from error


def _elf_section_header(data: bytes, endian: str, is_64: bool, offset: int,
                        label: str) -> dict[str, int]:
    if is_64:
        fields = _unpack(data, endian + "IIQQQQIIQQ", offset, label)
        return {
            "name": fields[0], "type": fields[1], "flags": fields[2],
            "offset": fields[4], "size": fields[5], "link": fields[6],
        }
    fields = _unpack(data, endian + "IIIIIIIIII", offset, label)
    return {
        "name": fields[0], "type": fields[1], "flags": fields[2],
        "offset": fields[4], "size": fields[5], "link": fields[6],
    }


def _elf_data_section(name: str, flags: int, section_type: int) -> bool:
    """Scan by default; deny only executable and known metadata sections."""
    if flags & ELF_EXECUTABLE:
        return False
    if section_type in ELF_METADATA_TYPES:
        return False
    if (name in ELF_DEBUG_SECTION_NAMES
            or name.startswith(ELF_DEBUG_SECTION_PREFIXES)):
        return False
    return True


def _elf_data_sections(data: bytes, member: str) -> list[tuple[str, bytes]]:
    if len(data) < 16 or data[:4] != b"\x7fELF":
        raise InfrastructureError("not an ELF object: " + member)
    elf_class = data[4]
    if elf_class not in (1, 2):
        raise InfrastructureError(f"unsupported ELF class in {member}: {elf_class}")
    if data[5] == 1:
        endian = "<"
    elif data[5] == 2:
        endian = ">"
    else:
        raise InfrastructureError(f"unsupported ELF byte order in {member}: {data[5]}")
    is_64 = elf_class == 2
    header_size = 64 if is_64 else 52
    if len(data) < header_size:
        raise InfrastructureError("truncated ELF header: " + member)
    if is_64:
        shoff = _unpack(data, endian + "Q", 40, member + " section offset")[0]
        shentsize = _unpack(data, endian + "H", 58, member + " section size")[0]
        shnum = _unpack(data, endian + "H", 60, member + " section count")[0]
        shstrndx = _unpack(data, endian + "H", 62, member + " string table")[0]
        minimum_shentsize = 64
    else:
        shoff = _unpack(data, endian + "I", 32, member + " section offset")[0]
        shentsize = _unpack(data, endian + "H", 46, member + " section size")[0]
        shnum = _unpack(data, endian + "H", 48, member + " section count")[0]
        shstrndx = _unpack(data, endian + "H", 50, member + " string table")[0]
        minimum_shentsize = 40
    if shoff == 0 or shentsize < minimum_shentsize:
        raise InfrastructureError("ELF section table is missing or truncated: " + member)
    _bounded_slice(data, shoff, shentsize, member + " section zero")
    section_zero = _elf_section_header(data, endian, is_64, shoff, member)
    section_count = section_zero["size"] if shnum == 0 else shnum
    string_table_index = section_zero["link"] if shstrndx == 0xFFFF else shstrndx
    if section_count <= 0 or string_table_index >= section_count:
        raise InfrastructureError("ELF section table has no names: " + member)
    _bounded_slice(data, shoff, shentsize * section_count, member + " section table")

    def header(index: int) -> dict[str, int]:
        return _elf_section_header(
            data, endian, is_64, shoff + index * shentsize, member)

    string_header = header(string_table_index)
    string_table = _bounded_slice(
        data, string_header["offset"], string_header["size"],
        member + " section names")

    def section_name(section: dict[str, int]) -> str:
        start = section["name"]
        if start >= len(string_table):
            raise InfrastructureError("ELF section name is outside its table: " + member)
        end = string_table.find(b"\0", start)
        if end < 0:
            raise InfrastructureError("unterminated ELF section name: " + member)
        return string_table[start:end].decode("ascii", "replace")

    sections: list[tuple[str, bytes]] = []
    for index in range(section_count):
        section = header(index)
        name = section_name(section)
        if section["type"] == ELF_NOBITS or section["size"] == 0:
            continue
        if not _elf_data_section(name, section["flags"], section["type"]):
            continue
        sections.append((
            name,
            _bounded_slice(data, section["offset"], section["size"],
                          member + " " + name),
        ))
    return sections


def _macho_data_section(segment: str, flags: int) -> bool:
    """Scan by default; deny instruction/debug flags and metadata segments."""
    return not (flags & (MACHO_INSTRUCTIONS | MACHO_DEBUG)
                or segment in MACHO_METADATA_SEGMENTS)


def _macho_data_sections(data: bytes, member: str) -> list[tuple[str, bytes]]:
    magic = data[:4]
    if magic not in MACHO_MAGICS:
        raise InfrastructureError("not a Mach-O object: " + member)
    endian, is_64 = MACHO_MAGICS[magic]
    header_size = 32 if is_64 else 28
    if len(data) < header_size:
        raise InfrastructureError("truncated Mach-O header: " + member)
    ncmds = _unpack(data, endian + "I", 16, member + " load-command count")[0]
    sizeofcmds = _unpack(data, endian + "I", 20, member + " load-command size")[0]
    _bounded_slice(data, header_size, sizeofcmds, member + " load commands")
    load_end = header_size + sizeofcmds
    cursor = header_size
    sections: list[tuple[str, bytes]] = []
    for command_index in range(ncmds):
        if cursor + 8 > load_end:
            raise InfrastructureError(
                f"Mach-O load command {command_index} is truncated: {member}")
        command, command_size = _unpack(
            data, endian + "II", cursor, member + " load command")[0:2]
        if command_size < 8 or cursor + command_size > load_end:
            raise InfrastructureError(
                f"invalid Mach-O load command {command_index}: {member}")
        if command == 0x19 or command == 0x1:  # LC_SEGMENT_64 / LC_SEGMENT
            segment_size = 72 if command == 0x19 else 56
            section_size = 80 if command == 0x19 else 68
            if command == 0x19 and not is_64:
                raise InfrastructureError("64-bit segment in 32-bit Mach-O: " + member)
            if command == 0x1 and is_64:
                raise InfrastructureError("32-bit segment in 64-bit Mach-O: " + member)
            if command_size < segment_size:
                raise InfrastructureError("truncated Mach-O segment: " + member)
            nsects_offset = cursor + (64 if command == 0x19 else 48)
            nsects = _unpack(
                data, endian + "I", nsects_offset, member + " section count")[0]
            section_start = cursor + segment_size
            section_bytes = section_size * nsects
            if section_start + section_bytes > cursor + command_size:
                raise InfrastructureError("truncated Mach-O section table: " + member)
            for section_index in range(nsects):
                section_cursor = section_start + section_size * section_index
                name_bytes = _bounded_slice(
                    data, section_cursor, 16, member + " section name")
                name = name_bytes.split(b"\0", 1)[0].decode("ascii", "replace")
                segment_bytes = _bounded_slice(
                    data, section_cursor + 16, 16, member + " section segment")
                segment = segment_bytes.split(b"\0", 1)[0].decode("ascii", "replace")
                if command == 0x19:
                    size = _unpack(
                        data, endian + "Q", section_cursor + 40,
                        member + " section size")[0]
                    offset = _unpack(
                        data, endian + "I", section_cursor + 48,
                        member + " section offset")[0]
                    flags = _unpack(
                        data, endian + "I", section_cursor + 64,
                        member + " section flags")[0]
                else:
                    size = _unpack(
                        data, endian + "I", section_cursor + 36,
                        member + " section size")[0]
                    offset = _unpack(
                        data, endian + "I", section_cursor + 40,
                        member + " section offset")[0]
                    flags = _unpack(
                        data, endian + "I", section_cursor + 56,
                        member + " section flags")[0]
                if (flags & 0xFF) in MACHO_ZERO_FILL_TYPES or size == 0:
                    continue
                if not _macho_data_section(segment, flags):
                    continue
                sections.append((
                    name,
                    _bounded_slice(data, offset, size, member + " " + name),
                ))
        cursor += command_size
    return sections


def object_data_sections(data: bytes, member: str) -> list[tuple[str, bytes]]:
    """Return section payloads, scanning unknown non-executable data by default.

    Archive members can be thin ELF objects, thin Mach-O objects, or fat
    Mach-O objects containing multiple architecture slices. Skip executable
    flags, empty/NOBITS/zerofill sections, ELF metadata types and debug names,
    and Mach-O debug attributes and metadata segments (the explicit deny-lists
    above). EVERY other section is scanned, regardless of its name. `nm -C`
    remains the independent symbol surface.
    """
    magic = data[:4]
    if magic in FAT_MAGICS:
        endian, is_64 = FAT_MAGICS[magic]
        if len(data) < 8:
            raise InfrastructureError("truncated fat Mach-O header: " + member)
        slice_count = _unpack(data, endian + "I", 4, member + " slice count")[0]
        if slice_count == 0:
            raise InfrastructureError("fat Mach-O has no architecture slices: " + member)
        arch_size = 32 if is_64 else 20
        _bounded_slice(data, 8, arch_size * slice_count, member + " architecture table")
        sections: list[tuple[str, bytes]] = []
        for index in range(slice_count):
            cursor = 8 + arch_size * index
            if is_64:
                fields = _unpack(data, endian + "iiQQII", cursor,
                                 member + " architecture")
                offset, size = fields[2], fields[3]
            else:
                fields = _unpack(data, endian + "iiIII", cursor,
                                 member + " architecture")
                offset, size = fields[2], fields[3]
            slice_data = _bounded_slice(
                data, offset, size, f"{member} architecture {index}")
            sections.extend(_macho_data_sections(
                slice_data, f"{member}[slice {index}]"))
        return sections
    if magic == b"\x7fELF":
        return _elf_data_sections(data, member)
    if magic in MACHO_MAGICS:
        return _macho_data_sections(data, member)
    raise InfrastructureError(
        f"unsupported object member {member} (magic {magic.hex() or 'empty'})")


def run_tool(argv: list[str]) -> str:
    if shutil.which(argv[0]) is None:
        raise InfrastructureError(argv[0] + " is not on PATH")
    try:
        result = subprocess.run(argv, text=True, capture_output=True)
    except (OSError, subprocess.TimeoutExpired) as error:
        raise InfrastructureError(" ".join(argv) + " could not run: " + str(error)) from error
    if result.returncode:
        raise InfrastructureError(" ".join(argv) + " failed:\n" + result.stdout + result.stderr)
    return result.stdout


def run_tool_binary(argv: list[str]) -> bytes:
    if shutil.which(argv[0]) is None:
        raise InfrastructureError(argv[0] + " is not on PATH")
    try:
        result = subprocess.run(argv, capture_output=True)
    except (OSError, subprocess.TimeoutExpired) as error:
        raise InfrastructureError(" ".join(argv) + " could not run: " + str(error)) from error
    if result.returncode:
        stdout = result.stdout.decode("utf-8", "replace")
        stderr = result.stderr.decode("utf-8", "replace")
        raise InfrastructureError(" ".join(argv) + " failed:\n" + stdout + stderr)
    return result.stdout


def strings_from_object(data: bytes, member: str, workdir: Path) -> list[str]:
    """Run the platform's `strings` only over the member's data sections."""
    sections = object_data_sections(data, member)
    workdir.mkdir(parents=True, exist_ok=True)
    lines: list[str] = []
    for index, (_, payload) in enumerate(sections):
        if not payload:
            continue
        section_file = workdir / f"section-{index}.bin"
        section_file.write_bytes(payload)
        try:
            lines.extend(run_tool(["strings", "-a", str(section_file)]).splitlines())
        finally:
            section_file.unlink(missing_ok=True)
    return lines


def strip_debug_info(archive: Path, destination: Path) -> str:
    """Write `archive` without its debug information to `destination`.

    Returns the name of the tool that did it. Fails CLOSED: with no stripping
    tool the gate cannot tell a linkable name from a DWARF one, and reading the
    debug information anyway is exactly the profile-dependent verdict lane P2b
    removed."""
    tried: list[str] = []
    for name, template in STRIP_TOOLS:
        if shutil.which(template[0]) is None:
            tried.append(template[0])
            continue
        argv = [part.format(input=str(archive), output=str(destination))
                for part in template]
        run_tool(argv)
        if not destination.is_file() or destination.stat().st_size == 0:
            raise InfrastructureError(
                " ".join(argv) + " produced no archive at " + str(destination))
        return name
    raise InfrastructureError(
        "no tool to strip debug information from " + str(archive) + "; tried " +
        ", ".join(tried) + ". The gate reads the symbol table and the string "
        "literals, never the debug info, so it cannot run without one "
        "(install binutils for objcopy, or use the platform strip).")


def read_archive(archive: Path, workdir: Path) -> tuple[list[str], list[str], str]:
    """Read `nm -C` and data/string sections from a debug-stripped archive.

    `nm` reads the symbol table and never the debug information, so it is
    already profile-independent and is taken from the archive a consumer
    actually links. Reject duplicate member names before stripping and again
    before `ar p`; unpack the stripped copy member by member and apply
    object_data_sections()'s scan-by-default policy before `strings -a`."""
    if not archive.is_file():
        raise InfrastructureError("kernel archive is missing: " + str(archive))
    # Stripping must not get a chance to coalesce ambiguous original members.
    archive_members(archive)
    workdir.mkdir(parents=True, exist_ok=True)
    stripped = workdir / ("stripped-" + archive.name)
    tool = strip_debug_info(archive, stripped)
    strings_lines: list[str] = []
    with tempfile.TemporaryDirectory(
            prefix="kernel-residual-sections-", dir=str(workdir)) as section_root:
        section_root_path = Path(section_root)
        for index, member in enumerate(archive_members(stripped)):
            member_bytes = run_tool_binary(["ar", "p", str(stripped), member])
            strings_lines.extend(strings_from_object(
                member_bytes, member, section_root_path / f"member-{index}"))
    nm_text = run_tool(["nm", "-C", str(archive)])
    return strings_lines, nm_text.splitlines(), tool


def floor_findings(summary: dict[str, int], min_identifiers: int | None,
                   min_texts: int | None) -> list[Finding]:
    """R5 lane H-DOCGATES (AUDIT4-opus X13): the ruled counts have a floor.

    A row the vocabulary reads cannot vanish silently -- its name would turn
    unruled -- unless the name left the archive in the same change; a floor
    makes that drop a stated edit of scripts/ci_verify.py's
    ADR_RULED_IDENTIFIERS_MIN / ADR_RULED_TEXTS_MIN, beside the ctest floors."""
    findings: list[Finding] = []
    for key, floor, what in (("ruledIdentifiers", min_identifiers, "identifiers"),
                             ("ruledPhrases", min_texts, "texts")):
        if floor is not None and summary[key] < floor:
            findings.append(Finding(
                "floor", f"ruled {what}",
                f"{summary[key]} vocabulary-matched ruled {what} is below the floor {floor}: "
                "a ruling left ADR-0001; restore it, or lower the floor in "
                "scripts/ci_verify.py in the change that removes its name"))
    return findings


def check(archive: Path, adr: Path = ADR, *, evidence_dir: Path | None = None,
          include_root: Path = INCLUDE_ROOT, source_root: Path = ROOT,
          min_identifiers: int | None = None, min_texts: int | None = None) -> int:
    ruled = ruled_entries(adr.read_text(encoding="utf-8"))
    cmake_text = (source_root / "CMakeLists.txt").read_text(encoding="utf-8")
    headers = kernel_profile_headers(include_root, cmake_text)
    header_lines = read_headers(include_root, headers)
    with tempfile.TemporaryDirectory(prefix="pineforge-kernel-residuals-") as workdir:
        strings_lines, nm_lines, tool = read_archive(archive, Path(workdir))
    sources = kernel_source_files(source_root, cmake_text, archive_members(archive))
    source_identifiers: set[str] = set()
    source_literals = read_source_literals(
        source_root, sources, corroborating_identifiers=source_identifiers)
    units = len(kernel_translation_units(cmake_text))
    findings, summary = evaluate(strings_lines, nm_lines, ruled, header_lines=header_lines,
                                 source_literals=source_literals,
                                 source_identifiers=source_identifiers)
    findings += floor_findings(summary, min_identifiers, min_texts)
    summary["findings"] = len(findings)
    if evidence_dir is not None:
        evidence_dir.mkdir(parents=True, exist_ok=True)
        (evidence_dir / "strings.txt").write_text("\n".join(strings_lines) + "\n")
        (evidence_dir / "nm.txt").write_text("\n".join(nm_lines) + "\n")
        (evidence_dir / "headers.txt").write_text(
            "\n".join(header.relative_to(include_root).as_posix() for header in headers) + "\n")
        (evidence_dir / "sources.txt").write_text(
            "\n".join(repository_path(path, source_root) for path in sources) + "\n")
        (evidence_dir / "summary.json").write_text(json.dumps({
            "archive": str(archive), "adr": str(adr), "stripTool": tool,
            "includeRoot": str(include_root), "headers": len(headers),
            "sources": len(sources), "sourceLiterals": len(source_literals[0]),
            "summary": summary,
            "findings": [finding.__dict__ for finding in findings]}, indent=2) + "\n")
    for finding in findings:
        print("check_kernel_residuals: " + str(finding), file=sys.stderr)
    if findings:
        print(f"PINVALUE test_kernel_residuals: nm={len(nm_lines)} strings={len(strings_lines)}",
              file=sys.stderr)
    verdict = "FAIL" if findings else "OK"
    print(f"kernel residuals: {archive.name}: linkable surface = "
          f"{len(nm_lines)} nm -C lines and {len(strings_lines)} strings -a lines "
          f"of a {tool} debug-stripped copy; installed surface = {len(headers)} "
          f"kernel-profile headers under {include_root}; source surface = "
          f"{len(source_literals[0])} string literals of the archive's {units} "
          f"translation units and the {len(sources) - units} src/ headers they include")
    print(f"kernel residuals: {archive.name}: {summary['hits']} archive hits "
          f"({summary['identifierHits']} identifiers, {summary['phraseHits']} texts), "
          f"{summary['headerHits']} installed-header hits and "
          f"{summary['sourceHits']} kernel-source hits "
          f"against {summary['ruledIdentifiers']} ruled identifiers and "
          f"{summary['ruledPhrases']} ruled texts in {adr.name}"
          + (f" (floors {min_identifiers}/{min_texts})"
             if min_identifiers is not None or min_texts is not None else "")
          + f": {summary['findings']} findings ... {verdict}")
    return 1 if findings else 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--archive", type=Path, default=DEFAULT_ARCHIVE,
                        help="libpineforge_kernel.a to measure (default: %(default)s)")
    parser.add_argument("--adr", type=Path, default=ADR,
                        help="the ADR whose residual tables are the ruling (default: %(default)s)")
    parser.add_argument("--evidence-dir", type=Path, default=None,
                        help="write strings.txt, nm.txt, headers.txt and summary.json here")
    parser.add_argument("--headers", type=Path, default=INCLUDE_ROOT,
                        help="include root whose pineforge/ tree is read as the kernel "
                             "profile installs it -- this tree's include/ or an installed "
                             "prefix's (default: %(default)s)")
    parser.add_argument("--min-ruled-identifiers", type=int, default=None,
                        help="fail when fewer vocabulary-matched identifiers are ruled "
                             "(ci_verify.py passes ADR_RULED_IDENTIFIERS_MIN)")
    parser.add_argument("--min-ruled-texts", type=int, default=None,
                        help="fail when fewer vocabulary-matched texts are ruled "
                             "(ci_verify.py passes ADR_RULED_TEXTS_MIN)")
    args = parser.parse_args(argv)
    try:
        return check(args.archive.resolve(), args.adr.resolve(),
                     evidence_dir=args.evidence_dir, include_root=args.headers.resolve(),
                     min_identifiers=args.min_ruled_identifiers,
                     min_texts=args.min_ruled_texts)
    except InfrastructureError as error:
        print("check_kernel_residuals: " + str(error), file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
