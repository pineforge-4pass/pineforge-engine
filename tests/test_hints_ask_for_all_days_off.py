# SPDX-License-Identifier: Apache-2.0
"""With some days off named every other weekday counts as a trading day, and a session_holidays of one's own takes the
place of a market profile's whole list (docs/pages/configuration.md). So no text of ours asks for a single date there.
A hint asks for all days off, also for those of the same year ahead of the data: the first week, the first month and a
count of days begin with them, and no bar shows them. Or it names the date in session_corrections, whose entries are
joined.

This reads the hints and refusals of the engine and of its programs out of their sources, the pages, and the notes of
the market profiles. Some sentences that say it the wrong way are planted first.
"""
import ast
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
# In C++: a comment, a text, a character, or an end of what is put together.
TOKEN = re.compile(r"""//[^\n]*|/\*.*?\*/|"((?:[^"\\\n]|\\.)*)"|'(?:[^'\\\n]|\\.){1,2}'|[;{}]""", re.S)
PLACE = re.compile(r"\b(?:in|into|to) (?:the run's |its own |your )?`?session_holidays\b")
ASKS = re.compile(r"(?<!\bthe )(?<!\ba )(?<!\bown )(?<!\bwhole )\b(?:name|list|put|add|give)\b", re.I)  # or a noun
WHOLE = re.compile(r"\b(?:days off|(?:every|each) day off|every holiday|them|a whole list)\b", re.I)
AHEAD = "of the same year ahead of"
ONE_DATE, NOTHING_AHEAD = "one date is asked for", "nothing is said of the dates ahead of the data"

PLANTED = {
    "If the market was closed, add a day off to the run's session_holidays, or a short day with its hours": ONE_DATE,
    "If the market was closed on it, name it in session_holidays, or take a market profile": ONE_DATE,
    "The exchange counts these prices for its next trading day: name each such date in session_holidays": ONE_DATE,
    "If the market was closed then, name all days off in session_holidays": NOTHING_AHEAD,
    "List it with its hours, beside all days off and all days that close early": NOTHING_AHEAD,
    "Name all days off in session_holidays, also those of the same year ahead of your first bar": None,
    "The night of a Monday lies on Friday, and a date in session_holidays is that of its day session": None,
}


def asked(text):
    """What these sentences ask to be put into that list."""
    for place in PLACE.finditer(text):
        sentence = re.split(r"[.;:] ", text[:place.start()])[-1]
        verb = ASKS.search(sentence)
        if verb:
            yield sentence[verb.end():]


def wrong(text, hint=True):
    """What is wrong with it, or nothing. A page can say in another sentence what a hint has to say itself."""
    wishes = list(asked(text))
    if not all(WHOLE.search(wish) for wish in wishes):
        return ONE_DATE
    if hint and (wishes or re.search(r"beside all (?:other )?days off", text)) and AHEAD not in text:
        return NOTHING_AHEAD
    return None


def texts_of_cpp(source):
    """Each text with all that is put together with it. A <value> stands for what isn't text."""
    text, end = "", 0
    for token in TOKEN.finditer(source):
        if token[1] is not None:
            text += (" <value> " if source[end:token.start()].strip() else "") + token[1].replace('\\"', '"')
            end = token.end()
        elif token[0] in ";{}":
            yield text
            text, end = "", token.end()


def texts_of_python(source):
    tree = ast.parse(source)
    parts = {id(part) for node in ast.walk(tree) if isinstance(node, ast.JoinedStr) for part in node.values}
    for node in ast.walk(tree):
        if isinstance(node, ast.JoinedStr):
            yield "".join(part.value if isinstance(part, ast.Constant) else "<value>" for part in node.values)
        elif isinstance(node, ast.Constant) and isinstance(node.value, str) and id(node) not in parts:
            yield node.value


def texts():
    """Each text with its file and whether it is a hint. The note of a market profile speaks of the profile's list."""
    for name in ("src", "include", "runner"):
        for path in sorted((ROOT / name).rglob("*.[ch]pp")):
            yield from ((path, True, text) for text in texts_of_cpp(path.read_text(encoding="utf-8")))
    for path in sorted((ROOT / "docker").glob("*.py")):
        if not path.name.endswith("_test.py"):
            yield from ((path, True, text) for text in texts_of_python(path.read_text(encoding="utf-8")))
    guides = [ROOT / "docker" / "README.md", ROOT / "runner" / "README.md"]
    for path in [*sorted((ROOT / "docs" / "pages").glob("*.md")), *guides]:
        for paragraph in path.read_text(encoding="utf-8").split("\n\n"):
            yield path, False, " ".join(paragraph.split())
    for path in sorted((ROOT / "share" / "pineforge" / "market-profiles").glob("*.json")):
        yield path, False, json.loads(path.read_text(encoding="utf-8"))["profile"]["source"]


def main():
    for text, fault in PLANTED.items():
        assert wrong(text) == fault, f"planted: {text!r}: expected {fault!r}, got {wrong(text)!r}"

    faults, wishes = [], {True: 0, False: 0}
    for path, hint, text in texts():
        wishes[hint] += len(list(asked(text)))
        fault = wrong(text, hint)
        if fault:
            faults.append(f"{path.relative_to(ROOT)}: {fault}: {text}")
    assert not faults, "\n".join(faults)
    # It has read what it is for: these numbers fall where a text is put together in a way that it doesn't know.
    assert wishes[True] >= 12 and wishes[False] >= 12, wishes


if __name__ == "__main__":
    main()
