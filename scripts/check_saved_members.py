#!/usr/bin/env python3
"""Compare the members that a saved class declares with the line that names them.

A line (include/pineforge/save/line.hpp) is the only list of what a run brings
back when it is loaded. This gate reads the classes in CLASS_HEADERS and in
RUN_SOURCES with every data member they declare, and the lines in LINE_HEADERS.
It is red when

  * a class has a data member, and neither a line nor a reason to have none;
  * a member is neither in the line of its class nor left out with a reason;
  * a member is in the line and left out at once, or stands there twice;
  * a line names a member or a class that does not exist;
  * a class is made from another one that this gate doesn't read;
  * a member goes by hand, and the class that it is of has no line;
  * a class still waits in scripts/saved_members_waiting.txt, though it has a
    line now or is gone.

RUN_SOURCES hold the engine itself, and most of their classes never belong to a
run that is saved. So there only a class with a line or with a Kind of its own is
compared. A reference is no member here: it can't come back, whoever makes the
object gives it.

Whether the reason of a member that is left out is a good one is for a reader:
`--reasons` prints them all. `--classes` prints every class with its members.

A class that this gate doesn't read can still be the type of a saved member. The
compiler sees them all: `--library` asks a built library which types it can meet and
can't save. A run would say it only once it holds one, in the middle of a deployment.
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
from dataclasses import dataclass, field
from functools import cached_property
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CLASS_HEADERS = (
    "include/pineforge/series.hpp",
    "include/pineforge/detail/ta_sample_storage.hpp",
    "include/pineforge/window_sum.hpp",
    "include/pineforge/ta.hpp",
    "include/pineforge/math.hpp",
    "include/pineforge/map.hpp",
    "include/pineforge/matrix.hpp",
    "include/pineforge/generic_matrix.hpp",
    "include/pineforge/detail/matrix_buffer.hpp",
    "include/pineforge/source/pine_ta_length.hpp",
    "include/pineforge/source/pine_ta_cci.hpp",
    "include/pineforge/source/pine_ta_flat_range.hpp",
    "include/pineforge/source/pine_ta_series_ma.hpp",
    "include/pineforge/source/pine_ta_series_osc.hpp",
    "include/pineforge/source/pine_ta_series_stats.hpp",
)
RUN_SOURCES = (
    "include/orders/call.hpp",
    "include/orders/risk.hpp",
    "include/pineforge/bar.hpp",
    "include/pineforge/compat/pine/intraday_cap.hpp",
    "include/pineforge/detail/pinned_bytes.hpp",
    "include/pineforge/detail/row_list.hpp",
    "include/pineforge/drawing.hpp",
    "include/pineforge/engine.hpp",
    "include/pineforge/execution_consumer.hpp",
    "include/pineforge/market_driver.hpp",
    "include/pineforge/metrics_fold.hpp",
    "include/pineforge/native_calendar.hpp",
    "include/pineforge/native_host.hpp",
    "include/pineforge/native_order.hpp",
    "include/pineforge/native_order_identity.hpp",
    "include/pineforge/native_order_link.hpp",
    "include/pineforge/order_action.hpp",
    "include/pineforge/order_machine.hpp",
    "include/pineforge/order_money.hpp",
    "include/pineforge/order_run.hpp",
    "include/pineforge/quantity_intent.hpp",
    "include/pineforge/report_sequence.hpp",
    "include/pineforge/runtime_context.hpp",
    "include/pineforge/save/file.hpp",
    "include/pineforge/source/order_link.hpp",
    "include/pineforge/source/pine_adapter.hpp",
    "include/pineforge/source/pine_language_state.hpp",
    "include/pineforge/source/pine_scheduler.hpp",
    "include/pineforge/source/pine_strategy_host.hpp",
    "include/pineforge/strategy_handle.hpp",
    "include/pineforge/timeframe.hpp",
    "include/pineforge/trade_ledger.hpp",
    "src/engine_orders.cpp",
    "src/engine_report.cpp",
    "src/live_report.hpp",
    "src/native_calendar_memo.hpp",
    "src/native_execution_consumer.cpp",
    "src/native_execution_consumer.hpp",
    "src/native_order.cpp",
    "src/runtime_context.cpp",
    "src/source/fill_index.hpp",
    "src/source/memlink_a.hpp",
    "src/source/multi_day_periods.hpp",
    "src/source/order_link_run.hpp",
    "src/source/pine_host_reads.hpp",
    "src/source/pine_strategy_host.cpp",
)
LINE_HEADERS = (
    "include/pineforge/save/file.hpp",
    "include/pineforge/save/window.hpp",
    "src/save_ta_lines.hpp",
    "include/pineforge/save/map.hpp",
    "src/source/save_pine_map.cpp",
    "include/pineforge/save/matrix.hpp",
    "include/pineforge/save/drawing.hpp",
    "include/pineforge/save/orders.hpp",
    "src/source/save_ta_lines.hpp",
    "src/live_report.cpp",
    "src/runtime_context.cpp",
    "src/save_engine.hpp",
    "src/save_journal.hpp",
    "src/save_open_rows.hpp",
    "src/save_requests.hpp",
    "src/save_trades.hpp",
    "src/save_windows.hpp",
    "src/source/save_order_link.hpp",
    "src/source/save_pine_host.hpp",
    "src/source/save_pine_requests.hpp",
    "src/source/save_request_callers.hpp",
)
WAITING = "scripts/saved_members_waiting.txt"
HELP = """\
A live run is saved whole and loaded whole, so each member of these classes is named.
  It belongs to the run: add it to the line of its class, PF_SAVED(Class, ..., member).
  It does not: PF_SAVED_NOT(Class, member, "why a loaded run can do without it").
In doubt save it. One member too many costs a few bytes, with one too few a run goes on wrong.
How a line is written: include/pineforge/save/line.hpp"""

DIRECTIVE = re.compile(r"^[ \t]*#(?:\\\n|[^\n])*", re.M)
INLINE_SCOPE = re.compile(r"\w+_v\d+\Z")                 # nobody writes it in a name
TOKEN = re.compile(
    r"//[^\n]*|/\*.*?\*/"                    # a comment
    r'|R"([^()\\\s]*)\(.*?\)\1"'             # a text over more than one line
    r'|"(?:\\.|[^"\\\n])*"'                  # a text
    r"|[A-Za-z_]\w*"                         # a word
    r"|\d(?:[\w.]|'\w)*"                     # a number, 1'000 too
    r"|'(?:\\.|[^'\\\n])*'"                  # a character
    r"|::|->|\.\.\.|\S", re.S)
WORD = re.compile(r"[A-Za-z_]\w*\Z")
LINE_WORDS = ("PF_SAVED", "PF_SAVED_BY_HAND", "PF_SAVED_NOT", "PF_SAVED_NONE", "PF_SAVED_BASE",
              "PF_NEVER_SAVED")
CLASS_WORDS = ("class", "struct", "union")
OPEN = {"(": ")", "[": "]", "{": "}"}
REFUSED_TYPE = re.compile(r"pineforge::save::refuse_type<(.+)>\(char const\*, char const\*\)")


class Unreadable(Exception):
    """The reader met something it does not know. It never guesses."""


@dataclass(frozen=True)
class Token:
    text: str
    line: int


@dataclass
class ClassInfo:
    name: str                  # A<T,true> for a special form of a template A
    place: str
    parameters: frozenset[str] = frozenset()
    members: dict[str, int] = field(default_factory=dict)
    types: dict[str, str] = field(default_factory=dict)    # the type of each member, as written
    bases: list[str] = field(default_factory=list)
    always: bool = True        # False: compared only when a line or a Kind names it

    @cached_property
    def covers(self) -> re.Pattern[str]:
        """The types that this special form of a template covers, A<int,true> say."""
        return re.compile("".join(".+" if word in self.parameters else re.escape(word)
                                  for word in re.split(r"(\w+)", self.name)))


@dataclass
class Line:
    # PF_SAVED, PF_SAVED_BY_HAND, PF_SAVED_NOT, PF_SAVED_BASE, PF_NEVER_SAVED, or
    # Kind for a `struct Kind<Type> {`
    kind: str
    type: str                  # as written, an alias resolved
    members: list[str]
    reason: str
    place: str


def tokens_of(text: str) -> list[Token]:
    # A directive goes, its line breaks stay, so the line numbers hold.
    text = DIRECTIVE.sub(lambda match: "\n" * match.group().count("\n"), text)
    result = []
    line, at = 1, 0
    for match in TOKEN.finditer(text):
        line += text.count("\n", at, match.start())
        at = match.start()
        if not match.group().startswith(("//", "/*")):
            result.append(Token(match.group(), line))
    return result


class ClassReader:
    """Reads the classes of one header and the data members of each."""

    def __init__(self, path: str, text: str):
        self.path = path
        self.tokens = tokens_of(text)
        self.closing = self._brackets()
        self.type = ""                                     # of what is declared here
        self.classes: dict[str, ClassInfo] = {}
        self._scope(0, len(self.tokens), (), None)

    def _text(self, i: int) -> str:
        return self.tokens[i].text if i < len(self.tokens) else ""

    def _fail(self, i: int, what: str) -> None:
        line = self.tokens[min(i, len(self.tokens) - 1)].line
        raise Unreadable(f"{self.path}:{line}: {what}")

    def _brackets(self) -> dict[int, int]:
        closing, waiting = {}, []
        for i, token in enumerate(self.tokens):
            if token.text in OPEN:
                waiting.append(i)
            elif token.text in (")", "]", "}"):
                if not waiting or OPEN[self.tokens[waiting[-1]].text] != token.text:
                    raise Unreadable(f"{self.path}:{token.line}: a bracket without its partner")
                closing[waiting.pop()] = i
        if waiting:
            raise Unreadable(f"{self.path}:{self.tokens[waiting[-1]].line}: a bracket stays open")
        return closing

    def _angles(self, i: int) -> int:
        """Behind the `>` that closes the `<` at i, or -1 when this is a less-than."""
        depth = 0
        while i < len(self.tokens):
            text = self._text(i)
            if text in OPEN:
                i = self.closing[i]
            elif text == "<":
                depth += 1
            elif text == ">":
                depth -= 1
                if not depth:
                    return i + 1
            elif text in (";", ")", "]", "}"):
                return -1
            i += 1
        return -1

    def _angles_or_fail(self, i: int) -> int:
        behind = self._angles(i)
        if behind < 0:
            self._fail(i, "a `<` that is not closed")
        return behind

    def _behind_semicolon(self, i: int) -> int:
        while self._text(i) != ";":
            if i >= len(self.tokens):
                self._fail(i, "a statement without its end")
            i = self.closing[i] + 1 if self._text(i) in OPEN else i + 1
        return i + 1

    def _next(self, i: int, *wanted: str) -> int:
        while self._text(i) not in wanted:
            if i >= len(self.tokens):
                self._fail(i, f"no {' or '.join(wanted)} any more")
            i += 1
        return i

    def _scope(self, i: int, end: int, scope: tuple[str, ...], owner: ClassInfo | None) -> None:
        while i < end:
            i = self._statement(i, scope, owner)

    def _statement(self, i: int, scope: tuple[str, ...], owner: ClassInfo | None) -> int:
        text = self._text(i)
        if text == ";":
            return i + 1
        if text in ("public", "private", "protected") and self._text(i + 1) == ":":
            return i + 2
        if text in ("namespace", "inline") and "namespace" in (text, self._text(i + 1)):
            return self._namespace(i + (text == "inline"), scope)
        if text == "extern" and self._text(i + 1).startswith('"') and self._text(i + 2) == "{":
            self._scope(i + 3, self.closing[i + 2], scope, None)
            return self.closing[i + 2] + 1
        if text in ("using", "typedef", "static_assert"):
            return self._behind_semicolon(i)
        if text == "PF_SAVED_INSIDE":
            return self.closing[self._next(i, "{")] + 1
        if text in LINE_WORDS and self._text(i + 1) == "(":
            return self._behind_semicolon(i)               # a line beside its class
        templated = text == "template"
        parameters: set[str] = set()
        while self._text(i) == "template":
            i += 1
            if self._text(i) == "<":
                behind = self._angles_or_fail(i)
                parameters |= self._parameters(i + 1, behind - 1)
                i = behind
        text = self._text(i)
        if templated and text == "using":
            return self._behind_semicolon(i)
        if text == "enum":
            i = self._next(i, "{", ";")
            if self._text(i) == ";":
                return i + 1
            return self._declarators(self.closing[i] + 1, owner, kept=not templated)
        if text in CLASS_WORDS:
            behind = self._class(i, scope, owner, frozenset(parameters))
            if behind:
                return behind
        return self._declaration(i, owner, templated)

    def _parameters(self, i: int, end: int) -> set[str]:
        """The names in `class T, bool B = (1 > 0), class... Rest`."""
        names, last = set(), ""
        while i < end:
            text = self._text(i)
            if text == "=":                                # its value names nothing
                while i < end and self._text(i) != ",":
                    if self._text(i) == "<":
                        i = self._angles_or_fail(i)
                    else:
                        i = self.closing.get(i, i) + 1
                continue
            if text == "<":
                i = self._angles_or_fail(i)
                continue
            if text == ",":
                names.add(last)
                last = ""
            elif WORD.match(text):
                last = text
            i += 1
        return (names | {last}) - {""}

    def _namespace(self, i: int, scope: tuple[str, ...]) -> int:
        first = i + 1
        i = self._next(first, "{", "=", ";")
        words = [token.text for token in self.tokens[first:i]
                 if WORD.match(token.text) and token.text != "inline"]
        if self._text(i) != "{":
            return self._behind_semicolon(i)
        names = [word for word in words if not INLINE_SCOPE.match(word)]
        # What lies in an unnamed scope belongs to its file alone.
        self._scope(i + 1, self.closing[i], scope + tuple(names if words else [f"({self.path})"]), None)
        return self.closing[i] + 1

    def _class(self, i: int, scope: tuple[str, ...], owner: ClassInfo | None,
               parameters: frozenset[str]) -> int:
        """Behind a class definition, or 0 when `class X` only names a type here."""
        first = i
        i += 1
        while self._text(i) in ("[", "alignas"):
            i = self.closing[i + (self._text(i) == "alignas")] + 1
        name = ""
        while WORD.match(self._text(i)) or self._text(i) in ("::", "<"):
            if self._text(i) == "final" and self._text(i + 1) in ("{", ":"):
                i += 1
                break
            if self._text(i) == "<":
                behind = self._angles_or_fail(i)
                name += "".join(token.text for token in self.tokens[i:behind])
                i = behind
                continue
            if name and WORD.match(self._text(i)) and not name.endswith("::"):
                return 0                                   # `struct X member;`
            name += self._text(i)
            i += 1
        bases = []
        if self._text(i) == ":":
            i += 1
            base = ""
            while self._text(i) != "{":
                text = self._text(i)
                if text == "<":
                    i = self._angles_or_fail(i)
                    continue
                if text == ",":
                    bases.append(base)
                    base = ""
                elif text not in ("public", "private", "protected", "virtual"):
                    base += text
                i += 1
                if i >= len(self.tokens):
                    self._fail(first, "a class without its body")
            bases.append(base)
        if name and self._text(i) == ";":
            return i + 1                                   # `struct X;` alone
        if self._text(i) != "{":
            return 0
        whole, number = "::".join(scope + (name or "(unnamed)",)), 1
        while not name and whole in self.classes:
            number += 1
            whole = "::".join(scope + (f"(unnamed {number})",))
        info = ClassInfo(whole, f"{self.path}:{self.tokens[first].line}", parameters, bases=bases)
        if info.name in self.classes:
            self._fail(first, f"{info.name} is defined twice")
        self.classes[info.name] = info
        self._scope(i + 1, self.closing[i], tuple(info.name.split("::")), info)
        self.type = info.name
        return self._declarators(self.closing[i] + 1, owner, kept=True)

    def _declaration(self, i: int, owner: ClassInfo | None, templated: bool) -> int:
        """A function or data. The words of the type go by, then the declarators."""
        first = i
        kept = not templated
        while True:
            text = self._text(i)
            if text in ("static", "friend", "extern"):
                kept = False
            if text == ";":                                # `friend class X<T>;`
                return i + 1
            if text == "[":                                # [[an attribute]]
                i = self.closing[i] + 1
            elif text in ("decltype", "alignas", "__attribute__") and self._text(i + 1) == "(":
                i = self.closing[i + 1] + 1
            elif text == "operator" or text == "~":
                return self._declarators(i, owner, kept)
            elif text == "<":
                i = self._angles_or_fail(i)
            elif WORD.match(text) or text in ("::", "*", "&", "..."):
                # A declarator is the last word ahead of one of these.
                behind = self._text(i + 1)
                self.type = " ".join(token.text for token in self.tokens[first:i])
                if WORD.match(text) and behind in ("(", ";", ",", "=", "{", "[", ":"):
                    if behind == ":" and (i == first or self._text(i - 1) == "::"):
                        return self._behind_semicolon(i)   # room without a name, `int : 3;`
                    if behind == "(" and self._text(i + 2) in ("*", "&"):
                        return self._declarators(i + 1, owner, kept)
                    # Only a constructor begins with its name. A macro would
                    # hide what stands behind it.
                    if behind == "(" and i == first and (
                            owner is None or text != bare(owner.name).split("::")[-1]):
                        self._fail(i, f"`{text}(` begins a declaration; a macro?")
                    return self._declarators(i, owner, kept)
                i += 1
            elif text == "(" and self._text(i + 1) in ("*", "&"):
                return self._declarators(i, owner, kept)   # a pointer to a function
            elif text == "(" and self._text(i - 1) == ">":
                return self._function(self.closing[i] + 1)  # `f<int>(…)`
            elif text.startswith('"'):                     # `extern "C" int f();`
                i += 1
            else:
                self._fail(i, f"`{text}` where a declaration was expected")

    def _declarators(self, i: int, owner: ClassInfo | None, kept: bool) -> int:
        """`a, b[3], *c = f(), d{1};` or one function, from its name on."""
        name = None
        while True:
            text = self._text(i)
            if not text:
                self._fail(i, "a declaration without its end")
            if text in ("operator", "~"):
                i += 1
                if self._text(i) == "(" and self._text(i + 1) == ")":
                    i += 2
                return self._function(self.closing[self._next(i, "(")] + 1)
            if text == "(":
                if name is None and self._text(i + 1) in ("*", "&"):
                    name = i + 2                           # (*name)(int)
                    if not WORD.match(self._text(name)):
                        self._fail(i, "a pointer that the reader does not know")
                    i = self.closing[i] + 1
                    if self._text(i) == "(":
                        i = self.closing[i] + 1
                    while self._text(i) in ("const", "noexcept"):
                        i += 1
                    continue
                return self._function(self.closing[i] + 1)
            if text in (";", ","):
                if name is not None and owner is not None and kept:
                    self._add(owner, name)
                name = None
                i += 1
                if text == ";":
                    return i
            elif text in ("[", "{"):
                i = self.closing[i] + 1
            elif text == ":":                              # a bit field
                i += 2
            elif text == "=":
                i = self._behind_value(i + 1)
            elif text in ("*", "&", "const", "volatile"):
                i += 1
            elif WORD.match(text):
                if name is not None:
                    self._fail(i, f"`{text}` behind the name `{self._text(name)}`")
                name = i
                i += 1
            else:
                self._fail(i, f"`{text}` in a declaration")

    def _add(self, owner: ClassInfo, name: int) -> None:
        text = self._text(name)
        if self._text(name - 1) == "&":
            return                                         # a reference

        if text in owner.members:
            self._fail(name, f"{owner.name} declares {text} twice")
        owner.members[text] = self.tokens[name].line
        owner.types[text] = self.type

    def _behind_value(self, i: int) -> int:
        """At the `,` or `;` that ends a value."""
        while self._text(i) not in (",", ";"):
            text = self._text(i)
            if not text:
                self._fail(i, "a value without its end")
            if text in OPEN:
                i = self.closing[i] + 1
            elif text == "<" and self._angles(i) > 0:
                i = self._angles(i)
            else:
                i += 1
        return i

    def _function(self, i: int) -> int:
        """From behind the parameters to behind the body or the `;`."""
        while True:
            text = self._text(i)
            if not text:
                self._fail(i, "a function without its end")
            if text == ";":
                return i + 1
            if text == "{":
                i = self.closing[i] + 1
                while self._text(i) == "catch":            # of a body that is one try
                    i = self.closing[self.closing[i + 1] + 1] + 1
                return i
            if text == ":":
                i += 1
                while True:                                # a_(x), b_{y} {
                    i = self._next(i, "(", "{", "<")
                    if self._text(i) == "<":
                        i = self._next(self._angles_or_fail(i), "(", "{")
                    i = self.closing[i] + 1
                    if self._text(i) == "...":
                        i += 1
                    if self._text(i) != ",":
                        break
                    i += 1
                if self._text(i) != "{":
                    self._fail(i, "a constructor without its body")
            elif text in OPEN:
                i = self.closing[i] + 1
            elif text == "<":
                i = self._angles_or_fail(i)
            else:
                i += 1


def bare(name: str) -> str:
    """A type without its template arguments: a::B<int>::C is a::B::C."""
    result, depth = "", 0
    for char in name:
        depth += char == "<"
        if not depth:
            result += char
        depth -= char == ">"
    return result


def whole_name(written: str, aliases: dict[str, str]) -> str:
    """A type as a line names it, from the outermost scope on."""
    first, colons, rest = written.partition("::")
    name = aliases.get(first, first) + colons + rest
    if name.startswith("::") and not name.startswith("::pineforge::"):
        return name[2:]
    for prefix in ("::pineforge::", "pineforge::"):
        name = name[len(prefix):] if name.startswith(prefix) else name
    return "pineforge::" + name


def read_lines(path: str, text: str, aliases: dict[str, str]) -> list[Line]:
    tokens = tokens_of(text)
    result = []
    i = 0
    while i < len(tokens):
        word = tokens[i].text
        if word == "using":                                # `using X = a::B<c>;`, `using a::B;`
            words = []
            while tokens[i].text != ";":
                words.append(tokens[i].text)
                i += 1
            if words[2:3] == ["="]:
                aliases[words[1]] = "".join(words[3:])
            elif words[1:2] != ["namespace"]:
                aliases[words[-1]] = "".join(words[1:])
        elif [token.text for token in tokens[i:i + 3]] == ["struct", "Kind", "<"]:
            place, depth, target = f"{path}:{tokens[i].line}", 1, ""
            i += 3
            while True:
                depth += (tokens[i].text == "<") - (tokens[i].text == ">")
                if not depth:
                    break
                target += tokens[i].text
                i += 1
            if tokens[i + 1].text in ("{", ":"):
                result.append(Line("Kind", whole_name(target, aliases), [], "", place))
        elif word in LINE_WORDS:
            place = f"{path}:{tokens[i].line}"
            arguments = [""]
            depth, i = 0, i + 1
            while True:
                text_here = tokens[i].text
                depth += (text_here == "(") - (text_here == ")")
                if not depth:
                    break
                if text_here == "," and depth == 1:
                    arguments.append("")
                elif not (text_here == "(" and depth == 1):
                    arguments[-1] += text_here
                i += 1
            reason = ""
            if word in ("PF_SAVED_NOT", "PF_NEVER_SAVED"):
                reason = arguments.pop().strip('"')
            elif word == "PF_SAVED_NONE":                  # several members with one reason
                word, reason = "PF_SAVED_NOT", arguments.pop(1).strip('"')
            result.append(Line(word, whole_name(arguments[0], aliases), arguments[1:], reason, place))
        i += 1
    return result


def inherited(name: str, classes: dict[str, ClassInfo], apart: set[str],
              unread: list[str]) -> list[ClassInfo]:
    """The class and the classes it is made from, but for those with a line apart."""
    found = [classes[name]]
    scope = name.split("::")[:-1]
    for base in classes[name].bases:
        base = bare(base)
        if base.split("::")[-1] in apart or base.startswith("std::"):
            continue
        for length in range(len(scope), -1, -1):
            candidate = "::".join(scope[:length] + [base.removeprefix("::")])
            if candidate in classes and candidate != name:
                found += inherited(candidate, classes, apart, unread)
                break
        else:
            unread.append(base)
    return found


def members_of(name: str, classes: dict[str, ClassInfo], own: list[Line],
               unread: list[str]) -> dict[str, ClassInfo]:
    """Each member that the lines of a class answer for, with the class that declares it."""
    apart = {bare(line.members[0]).split("::")[-1] for line in own if line.kind == "PF_SAVED_BASE"}
    return {member: owner for owner in inherited(name, classes, apart, unread) for member in owner.members}


def by_class(classes: dict[str, ClassInfo], lines: list[Line]) -> tuple[dict[str, list[Line]], list[str]]:
    """The lines of each class, and those that are about no class."""
    named: dict[str, list[Line]] = {}
    problems = []
    forms = [info for info in classes.values() if "<" in info.name]
    for line in lines:
        # A line is about a special form that covers its type, or about the template.
        name = next((form.name for form in forms if form.covers.fullmatch(line.type)), bare(line.type))
        beside = name.replace("pineforge::", "pineforge::save::", 1)   # where the lines stand
        if name in classes or beside in classes:
            named.setdefault(name if name in classes else beside, []).append(line)
        elif line.kind != "Kind":
            problems.append(f"{line.place}: there is no class {name} in the headers this gate reads")
    return named, problems


def check(name: str, classes: dict[str, ClassInfo], own: list[Line], waits: bool) -> list[str]:
    """What is wrong with the lines of one class."""
    info = classes[name]
    problems: list[str] = []
    unread: list[str] = []
    members = members_of(name, classes, own, unread)
    if not info.always:
        problems += [f"{info.place}: {name} is made from {base}, which this gate does not read" for base in unread]
    kinds = [line for line in own if line.kind == "Kind"]
    own = [line for line in own if line.kind not in ("Kind", "PF_SAVED_BASE")]
    if not own:
        if members and not waits:
            has = "has a Kind of its own and no line" if kinds else "has no line"
            problems.append(f"{info.place}: {name} {has}, and no reason to have none")
        return problems
    if any(line.kind == "PF_NEVER_SAVED" for line in own):
        if len(own) > 1:
            problems.append(f"{own[0].place}: {name} is never saved, and has a line")
        return problems
    left_out = [member for line in own if line.kind == "PF_SAVED_NOT" for member in line.members]
    full: dict[str, list[Line]] = {}
    for line in own:
        if line.kind != "PF_SAVED_NOT":
            full.setdefault(line.type, []).append(line)
    if not full:
        problems.append(f"{own[0].place}: {name} leaves members out, but has no line")
    for parts in full.values():                            # what is saved, and what goes by hand
        if len({line.kind for line in parts}) != len(parts):
            problems.append(f"{parts[0].place}: {name} has two lines")
        written = [member for line in parts for member in line.members]
        for member in dict.fromkeys(written):
            if written.count(member) > 1:
                problems.append(f"{parts[0].place}: {name} names {member} twice")
            if member in left_out:
                problems.append(f"{parts[0].place}: {name} names {member} and leaves it out")
            if member not in members:
                problems.append(f"{parts[0].place}: {name} has no member {member}")
        for member, owner in members.items():
            if member not in written and member not in left_out:
                problems.append(f"{owner.place.rsplit(':', 1)[0]}:{owner.members[member]}: {name}::{member} "
                                f"is neither in its line ({parts[0].place}) nor left out with a reason")
    for member in left_out:
        if member not in members:
            problems.append(f"{own[0].place}: {name} leaves out {member}, which it does not have")
        if left_out.count(member) > 1:
            problems.append(f"{own[0].place}: {name} leaves out {member} twice")
    return problems


def behind_by_hand(name: str, classes: dict[str, ClassInfo], named: dict[str, list[Line]]) -> list[str]:
    """The classes of the members that go by hand, where nobody compares them."""
    problems = []
    members = members_of(name, classes, named.get(name, []), [])
    for line in named.get(name, []):
        for member in line.members if line.kind == "PF_SAVED_BY_HAND" else []:
            owner = members.get(member, classes[name])
            scope = owner.name.split("::")
            written = owner.types.get(member, "").replace(" :: ", "::")
            for word in re.findall(r"\w[\w:]*", written):
                found = next((candidate for length in range(len(scope), -1, -1)
                              if (candidate := "::".join(scope[:length] + [word])) in classes), "")
                if found and classes[found].members and found not in named:
                    problems.append(f"{line.place}: {name} brings {member} back by hand, and its class "
                                    f"{found} ({', '.join(classes[found].members)}) has no line")
    return problems


def compare(classes: dict[str, ClassInfo], lines: list[Line], waiting: dict[str, int]) -> list[str]:
    named, problems = by_class(classes, lines)
    for name, info in sorted(classes.items()):
        own = named.get(name, [])
        problems += behind_by_hand(name, classes, named)
        if name in waiting and any(line.kind != "Kind" for line in own):
            problems.append(f"{WAITING}:{waiting[name]}: {name} has its line and waits no longer")
        if own or info.always:
            problems += check(name, classes, own, name in waiting)
    for name, number in waiting.items():
        if name not in classes:
            problems.append(f"{WAITING}:{number}: there is no class {name}")
    return list(dict.fromkeys(problems))


def read_classes(root: Path, headers: tuple[str, ...] = CLASS_HEADERS,
                 sources: tuple[str, ...] = RUN_SOURCES) -> dict[str, ClassInfo]:
    classes: dict[str, ClassInfo] = {}
    unreadable = []
    for path in headers + sources:
        try:
            found = ClassReader(path, (root / path).read_text(encoding="utf-8")).classes
        except Unreadable as error:
            unreadable.append(str(error))
            continue
        except FileNotFoundError:
            unreadable.append(f"{path}: this file is gone, so take it off the list")
            continue
        for name, info in found.items():
            if name in classes:
                unreadable.append(f"{info.place}: {name} is defined twice")
            info.always = path in headers
        classes.update(found)
    if unreadable:
        raise Unreadable("\n".join(unreadable))
    return classes


def read_all_lines(root: Path, headers: tuple[str, ...] = LINE_HEADERS) -> list[Line]:
    aliases: dict[str, str] = {}
    lines: list[Line] = []
    for path in headers:
        lines += read_lines(path, (root / path).read_text(encoding="utf-8"), aliases)
    return lines


def read_waiting(root: Path) -> dict[str, int]:
    path = root / WAITING
    if not path.exists():
        return {}
    names = {}
    for number, row in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        name = row.split("#", 1)[0].strip()
        if name:
            names[name] = number
    return names


def refused_types(names: str) -> list[str]:
    """The types that a run can hold and can't save, from the names in a built program."""
    if "pineforge::save::" not in names:
        raise Unreadable("this program saves nothing")
    return sorted(set(REFUSED_TYPE.findall(names)))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--reasons", action="store_true", help="print what is left out, and why")
    parser.add_argument("--classes", action="store_true", help="print every class with its members")
    parser.add_argument("--library", type=Path, nargs="+", default=[],
                        help="look into these built programs instead, for the types that can't be saved")
    parser.add_argument("--nm", default="nm", help="the tool that prints the names in a program")
    options = parser.parse_args(argv)
    found = []
    for library in options.library:
        names = subprocess.run([options.nm, "-C", str(library)], check=True, stdout=subprocess.PIPE, text=True)
        found += [f"{library.name}: a run can hold a {name}, which can't be saved"
                  for name in refused_types(names.stdout)]
    if options.library:
        print("\n".join(found) or "saved members: every type that a run can hold can be saved")
        return 1 if found else 0
    try:
        classes = read_classes(options.root)
        lines = read_all_lines(options.root)
    except Unreadable as error:
        print(f"saved members: {error}", file=sys.stderr)
        return 2
    waiting = read_waiting(options.root)
    if options.classes:
        for name, info in sorted(classes.items()):
            print(f"{name}: {', '.join(info.members) or '(nothing)'}")
    if options.reasons:
        for line in lines:
            if line.reason:
                print(f"{line.place}: {'::'.join([line.type] + line.members)}: {line.reason}")
    problems = compare(classes, lines, waiting)
    for problem in problems:
        print(problem, file=sys.stderr)
    if problems:
        print(HELP, file=sys.stderr)
    full = [line for line in lines if line.kind in ("PF_SAVED", "PF_SAVED_BY_HAND")]
    print(f"saved members: {len(full)} lines name {sum(len(line.members) for line in full)} members; "
          f"{sum(len(line.members) for line in lines if line.kind == 'PF_SAVED_NOT')} members and "
          f"{sum(line.kind == 'PF_NEVER_SAVED' for line in lines)} classes are left out with a reason; "
          f"{len(waiting)} classes wait for their line; {len(problems)} problems")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
