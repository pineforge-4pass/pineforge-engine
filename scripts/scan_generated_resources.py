#!/usr/bin/env python3
"""Inventory storage declarations and work sites in one generated C++ file.

Counts are lexical. A literal extent is a request, not a peak allocation.
Keep the expressions for sizes and loop bounds that depend on runtime data.
"""

from __future__ import annotations

import argparse
from bisect import bisect_right
import json
import math
from pathlib import Path
import re


GROUPS = (
    "series", "histories", "arrays", "maps", "matrices", "precalc", "indicators",
    "state", "checkpoints", "feeds", "growth", "history_writes", "indicator_calls",
    "orders", "loops",
)
REGISTRATIONS = {
    "register_security_eval", "register_security_chart_eval",
    "register_security_lower_tf_eval",
}
GROWTH = {
    "push_back", "emplace_back", "insert", "concat", "resize", "reserve",
    "try_emplace", "put", "put_all", "add_row", "add_col", "reshape", "copy",
    "keys", "values", "submatrix", "transpose", "kron", "mult", "eigenvectors",
}
ORDERS = {
    "strategy_entry", "strategy_order", "strategy_exit", "strategy_close",
    "strategy_close_all", "strategy_exit_with_leg_comments", "strategy_cancel",
    "strategy_cancel_all",
}
ARRAY = re.compile(r"(?:vector|_PFSliceArray\w*|_PFArrayHistoryValue)")
WORD = re.compile(r"[A-Za-z_]\w*")
# Keep each literal as one token. Its contents cannot introduce a call or brace.
TOKEN = re.compile(
    r'^[ \t]*#[ \t]*(?P<directive>\w*)(?:\\\n|[^\n])*'
    r'|(?P<skip>//[^\n]*|/\*[\s\S]*?\*/)'
    r'|(?:u8|[uUL])?R"(?P<tag>[^()\s\\]{0,16})\([\s\S]*?\)(?P=tag)"'
    r"""|"(?:\\[\s\S]|[^"\\])*"|'(?:\\[\s\S]|[^'\\])*'"""
    r'|[A-Za-z_]\w*|\d[\w.]*|::|->|[=!<>+*/-]=|\S',
    re.MULTILINE,
)


def first_branch_tokens(source):
    # Keep only the first branch of each group before pairing braces.
    # A nested group inherits whether its enclosing branch is visible.
    visible = [True]
    for token in TOKEN.finditer(source):
        directive = token["directive"]
        if directive in ("if", "ifdef", "ifndef"):
            visible.append(visible[-1])
        elif directive in ("elif", "else") and len(visible) > 1:
            visible[-1] = False
        elif directive == "endif" and len(visible) > 1:
            visible.pop()
        elif directive is None and visible[-1] and not token["skip"]:
            yield token


def size(extent):
    """An expression is never silently treated as a numeric zero."""
    literals = [re.fullmatch(r"(\d+)[uUlL]*", item) for item in extent]
    capacity = math.prod(int(m[1]) for m in literals) if literals and all(literals) else None
    return {"extent": extent, "capacity": capacity}


def category(kind, name):
    if kind == "Series":
        return "series"
    if re.fullmatch(r"_PF(?:LocalArray|(?:Cached)?Collection)History\w*", kind):
        return "histories"
    if ARRAY.fullmatch(kind):
        return "precalc" if name.startswith("_precalc_") else "arrays"
    if kind in ("PineMap", "unordered_map", "OwnedUnorderedMap"):
        return "maps"
    if kind in ("PineMatrix", "PineGenericMatrix"):
        return "matrices"
    if re.search(r"_ta_\w+_\d+", name) and kind not in ("int", "bool", "double"):
        return "indicators"
    return "state"


class Inventory:
    def __init__(self, source):
        self.source = source
        self.lines = [m.start() for m in re.finditer("\n", source)]
        self.tokens = list(first_branch_tokens(source))
        self.words = [m[0] for m in self.tokens]
        self.end = len(self.words)
        self.words.extend([""] * 8)
        self.mate = {}
        stacks = {"(": [], "[": [], "{": []}
        close = {")": "(", "]": "[", "}": "{"}
        for i, word in enumerate(self.words):
            if word in stacks:
                stacks[word].append(i)
            elif word in close and stacks[close[word]]:
                start = stacks[close[word]].pop()
                self.mate[start] = i
                self.mate[i] = start
        self.rows = {key: [] for key in GROUPS}
        self.fields = {}
        self.checked_end = -1
        self.feeds = {}
        self.bindings = {}
        self.bodies = {}
        self.flags = dict.fromkeys(("src_series_active", "calc_on_order_fills",
                                    "calc_on_every_history_tick", "process_orders_on_close",
                                    "trade_history_streamable"), False)

    def text(self, start, stop):
        if stop <= start:
            return ""
        return self.source[self.tokens[start].start():self.tokens[stop - 1].end()]

    def parts(self, opening, sep=","):
        """Split the top level of a call, loop header or initializer."""
        stop = self.mate[opening]
        i = start = opening + 1
        values = []
        while i < stop:
            token = self.words[i]
            if token in ("(", "[", "{") and i in self.mate:
                i = self.mate[i]
            elif token == sep:
                values.append(self.text(start, i))
                start = i + 1
            i += 1
        if start < stop or values:
            values.append(self.text(start, stop))
        return values

    def type_end(self, start):
        """Only look for angle brackets where a type is expected."""
        w = self.words
        i = start
        while w[i + 1] == "::" and w[i + 2] != "new_":
            i += 2
        kind = w[i]
        i += 1
        if w[i] == "<":
            depth = 1
            i += 1
            while depth and i < self.end and w[i] != ";":
                depth += (w[i] == "<") - (w[i] == ">")
                i += 1
        return kind, i

    def declaration(self, start, site):
        w = self.words
        kind, i = self.type_end(start)
        name = w[i]
        if not WORD.fullmatch(name) or w[i + 1] not in (";", "=", "{", "("):
            return
        group = category(kind, name)
        type_name = self.text(start, i)
        if type_name.startswith(("ta::", "math::")):
            group = "indicators"
        if group == "state" and (site["body"] or kind in (
            "return", "auto", "const", "using", "typedef", "class", "struct", "void",
        )):
            return
        init = i + 1
        args = []
        if w[init] in ("{", "(") and init in self.mate:
            if w[self.mate[init] + 1] != ";":
                return
            args = self.parts(init)
        if name.startswith("_req_sec_lower_tf_") and kind == "tuple":
            for index, child in enumerate(re.finditer(r"(?:std::vector|_PFSliceArray\w*)<[^>]+>", type_name)):
                self.rows["arrays"].append(dict(site, name=name, type=child[0],
                                                index=index, **size([])))
            return
        extent = []
        if group in ("series", "histories"):
            extent = args[:1] or ["500"]
        elif kind == "DrawingArena":
            extent = args[:1]
        elif group == "arrays" and args:
            extent = [str(len(args))] if w[init] == "{" else args[:1]
        row = dict(site, name=name, type=type_name, **size(extent))
        if group == "indicators":
            row["constructors"] = [args] if args else []
        self.rows[group].append(row)
        if not site["body"]:
            self.fields[name] = (group, row)

    def feed(self, key, mode, site):
        if key not in self.feeds:
            self.feeds[key] = dict(site, id=key, mode=mode, timeframes=[], members=[],
                                   registrations=[], **size([]))
        return self.feeds[key]

    def structure(self, i, site):
        w = self.words
        name = w[i + 1]
        opening = i + 2
        while opening < self.end and w[opening] not in (";", "{"):
            opening += 1
        if opening not in self.mate:
            return i
        stop = self.mate[opening]
        runtime = re.fullmatch(r"_RuntimeSec(\d+)", name)
        if runtime:
            feed = self.feed(runtime[1], "runtime", site)
            feed["members"] = [w[j + 4] for j in range(opening, stop)
                               if w[j:j + 4] == ["decltype", "(", "GeneratedStrategy", "::"]]
        elif name == "_PFScriptState":
            for j in range(opening, stop):
                if re.fullmatch(r"_pf_value_\d+", w[j]):
                    self.rows["checkpoints"].append(dict(site, name=w[j], line=self.line(j)))
        return stop

    def line(self, i):
        return bisect_right(self.lines, self.tokens[i].start()) + 1

    def loop(self, i, site):
        w = self.words
        opening = i + 1
        stop = self.mate[opening]
        header = self.text(i + 2, stop)
        clauses = self.parts(opening, ";")
        if w[i] == "while":
            bound = header
        elif len(clauses) == 3:
            bound = clauses[1]
        else:
            bound = self.parts(opening, ":")[-1]
        names = set(WORD.findall(header))
        bindings = {k: v for k, v in self.bindings.items() if k in names}
        self.rows["loops"].append(dict(site, kind=w[i], header=header,
                                       bound=bound, bindings=bindings))
        if w[stop + 1] == "{" and stop + 1 in self.mate:
            return self.mate[stop + 1]
        while stop < self.end and w[stop] != ";":
            stop += 1
        return stop

    def assignment(self, i):
        w = self.words
        target = w[i - 1]
        start = i + 1
        if w[i - 2] in ("int", "double", "bool", "int64_t", "size_t"):
            end = start
            while end < self.end and w[end] != ";":
                end += 1
            self.bindings[target] = self.text(start, end)
        group, field = self.fields.get(target, (None, None))
        if group == "indicators" and WORD.fullmatch(w[start]):
            _, ctor = self.type_end(start)
            if w[ctor] in ("(", "{") and ctor in self.mate and w[start] != "decltype":
                args = self.parts(ctor)
                if args not in field["constructors"]:
                    field["constructors"].append(args)

    def allocation(self, start, site):
        w = self.words
        first = start - 2 if w[start - 2:start] == ["std", "::"] else start
        target = w[first - 2] if w[first - 1] == "=" else None
        kind, ctor = self.type_end(start)
        if w[ctor:ctor + 2] == ["::", "new_"]:
            ctor += 2
        if w[ctor] not in ("(", "{") or ctor not in self.mate:
            return
        args = self.parts(ctor)
        if ARRAY.fullmatch(kind):
            extent = [str(len(args))] if w[ctor] == "{" else (args[:1] or ["0"])
        else:
            extent = args[:2]
        self.rows["growth"].append(dict(site, name=target, op="new", type=kind, **size(extent)))

    def initializers(self, i):
        w = self.words
        i = self.mate[i + 1] + 1
        while w[i] in (":", ",") and w[i + 2] == "(" and i + 2 in self.mate:
            group, row = self.fields.get(w[i + 1], (None, None))
            if group == "indicators":
                row["constructors"].append(self.parts(i + 2))
            i = self.mate[i + 2] + 1
        return i

    def call(self, i, site):
        w = self.words
        op = w[i]
        if op in REGISTRATIONS:
            args = self.parts(i + 1)
            feed = self.feed(args[0], "static", site)
            tf = args[2] if args[1] == "_pf_symbol" else args[1]
            if tf not in feed["timeframes"]:
                feed["timeframes"].append(tf)
            feed["registrations"].append(dict(line=site["line"], op=op, args=args))
        elif op in ORDERS:
            args = self.parts(i + 1)
            row = dict(site, op=op, args=args)
            if op == "strategy_exit_with_leg_comments" and len(args) == 17:
                # The last argument is a borrowed lambda. Keep its four
                # expressions separate from the work done at every call.
                end = self.mate[i + 1] - 1
                body = self.mate.get(end)
                if (body and w[body - 1:body + 3] == ["ExitAlertTexts", "{", "return", "{"]
                        and self.mate.get(body + 2) == end - 2 and w[end - 1] == ";"):
                    row["alert_texts"] = self.parts(body + 2)
            self.rows["orders"].append(row)
        elif w[i - 1] in (".", "->"):
            name = w[i - 2]
            group, field = self.fields.get(name, (None, None))
            if op in ("compute", "recompute") or (op == "update" and group == "indicators"):
                self.rows["indicator_calls"].append(
                    dict(site, name=name, op=op, args=self.parts(i + 1)))
            elif (op in ("push", "update") and not (field and "Journal" in field["type"])
                  or group == "histories" and op in ("open_slot", "close")):
                self.rows["history_writes"].append(dict(site, name=name, op=op))
            elif op in GROWTH or op == "push":
                args = self.parts(i + 1)
                if op == "resize" and group == "precalc":
                    field.update(size(args[:1]))
                    return
                extent = []
                if op in ("resize", "reserve"):
                    extent = args[:1]
                elif op == "try_emplace":
                    extent = args[1:2]
                elif op == "reshape":
                    extent = args[:2]
                self.rows["growth"].append(
                    dict(site, name=name, op=op, args=args, **size(extent)))

    def checked_array(self, i, site):
        # The size is passed to a lambda. Its internal returns are alternatives.
        w = self.words
        params = i - 2
        if w[params:i] != ["(", "auto"] or params not in self.mate:
            return
        block = self.mate[params] + 1
        if w[block] != "{" or block not in self.mate:
            return
        call = self.mate[block] + 1
        if w[call] == "(" and call in self.mate:
            self.checked_end = self.mate[block]
            expr = self.parts(call)[0]
            if expr.startswith("(") and expr.endswith(")"):
                expr = expr[1:-1]
            target = w[params - 5] if w[params - 4:params] == ["=", "[", "&", "]"] else None
            self.rows["growth"].append(dict(site, name=target, op="new", type="array", **size([expr])))

    def scan(self):
        w = self.words
        start, stop = 0, self.end
        for j in range(stop):
            if w[j:j + 2] == ["class", "GeneratedStrategy"]:
                opening = w.index("{", j)
                if opening not in self.mate:
                    raise ValueError("unterminated generated class")
                start, stop = opening + 1, self.mate[opening]
                break

        body = None
        body_end = -1
        constructor = -1
        loops = []
        i = start
        while i < stop:
            token = w[i]
            if i == body_end:
                body = None
                self.bindings.clear()
            while loops and i >= loops[-1]:
                loops.pop()
            if token == "GeneratedStrategy" and w[i + 1] == "(" and i + 1 in self.mate:
                constructor = self.initializers(i)
            if token == "{" and not body and i in self.mate:
                j = i - 1
                while w[j] in ("const", "override", "noexcept", "final"):
                    j -= 1
                if w[j] == ")" and j in self.mate:
                    name = "GeneratedStrategy" if i == constructor else w[self.mate[j] - 1]
                    if WORD.fullmatch(name) and name not in ("if", "for", "while", "switch"):
                        body_end = self.mate[i]
                        if name.startswith("_pf_settings_") or name in (
                            "_pf_set_input_checked", "_pf_set_override_checked",
                        ):
                            i = body_end + 1
                            continue
                        body = name
                        self.bodies[body] = self.bodies.get(body, 0) + body_end - i - 1
            site = dict(line=self.line(i), body=body, depth=len(loops))
            if token == "struct":
                i = self.structure(i, site) + 1
                continue
            if WORD.fullmatch(token) and (i == start or w[i - 1] in (";", "{", "}", ":")):
                self.declaration(i, site)
            if token in self.flags and w[i - 2:i] == ["cfg", "."] and w[i + 1:i + 3] == ["=", "true"]:
                self.flags[token] = True
            if token == "set_trade_history_streamable" and w[i + 2] == "true":
                self.flags["trade_history_streamable"] = True
            if token == "=":
                self.assignment(i)
            if token == "_pf_array_new_size":
                self.checked_array(i, site)
            if i > self.checked_end and (ARRAY.fullmatch(token) or token in (
                "PineMap", "PineMatrix", "PineGenericMatrix",
            )):
                self.allocation(i, site)
            if WORD.fullmatch(token) and w[i + 1] == "(" and i + 1 in self.mate:
                if token in ("for", "while"):
                    loops.append(self.loop(i, site))
                else:
                    self.call(i, site)
            i += 1
        self.rows["feeds"] = [self.feeds[key] for key in sorted(self.feeds, key=int)]
        return dict(self.rows, counts={k: len(v) for k, v in self.rows.items()},
                    body_tokens=self.bodies, flags=self.flags)


def scan(source: str) -> dict:
    return Inventory(source).scan()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    args = parser.parse_args()
    print(json.dumps(scan(args.source.read_text(encoding="utf-8")), sort_keys=True))


if __name__ == "__main__":
    main()
