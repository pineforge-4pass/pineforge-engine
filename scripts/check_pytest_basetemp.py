#!/usr/bin/env python3
from __future__ import annotations

import argparse
import ast
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys


def command_words(value):
    if isinstance(value, list):
        return [str(item) for item in value]
    if isinstance(value, str):
        return shlex.split(value)
    return []


def source_starts_pytest(source):
    try:
        tree = ast.parse(source)
    except (SyntaxError, ValueError):
        return False

    def main_guard(test):
        return (
            isinstance(test, ast.Compare)
            and len(test.ops) == 1
            and isinstance(test.ops[0], ast.Eq)
            and len(test.comparators) == 1
            and (
                (isinstance(test.left, ast.Name)
                 and test.left.id == "__name__"
                 and isinstance(test.comparators[0], ast.Constant)
                 and test.comparators[0].value == "__main__")
                or
                (isinstance(test.comparators[0], ast.Name)
                 and test.comparators[0].id == "__name__"
                 and isinstance(test.left, ast.Constant)
                 and test.left.value == "__main__")
            )
        )

    def starts(node):
        for current in ast.walk(node):
            if isinstance(current, ast.Call) and isinstance(current.func, ast.Attribute):
                if current.func.attr == "main" and isinstance(current.func.value, ast.Name):
                    if current.func.value.id == "pytest":
                        return True
            if not isinstance(current, ast.Call):
                continue
            for argument in (*current.args, *(item.value for item in current.keywords)):
                for value in ast.walk(argument):
                    if not isinstance(value, (ast.List, ast.Tuple)):
                        continue
                    for left, right in zip(value.elts, value.elts[1:]):
                        if (isinstance(left, ast.Constant)
                                and isinstance(right, ast.Constant)
                                and left.value == "-m" and right.value == "pytest"):
                            return True
        return False

    def called(node):
        return {
            current.func.id
            for current in ast.walk(node)
            if isinstance(current, ast.Call) and isinstance(current.func, ast.Name)
        }

    functions = {
        node.name: node
        for node in tree.body
        if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef))
    }
    roots = []
    for node in tree.body:
        if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
            continue
        if isinstance(node, ast.If) and main_guard(node.test):
            roots.extend(node.body)
        else:
            roots.append(node)

    queue = list(roots)
    seen = set()
    while queue:
        node = queue.pop()
        if starts(node):
            return True
        for name in called(node):
            if name in functions and name not in seen:
                seen.add(name)
                queue.append(functions[name])
    return False


def source_paths(commands, source_root):
    paths = []
    seen = set()
    for command in commands:
        for word in command:
            raw = word.split("::", 1)[0]
            if not raw.endswith(".py"):
                continue
            path = Path(raw)
            if not path.is_absolute():
                continue
            try:
                path = path.resolve()
            except OSError:
                continue
            # Only repository scripts can start pytest for an entry.
            if not inside(source_root, path) or path in seen:
                continue
            seen.add(path)
            paths.append(path)
    return paths


def direct_pytest(command):
    for index, word in enumerate(command[:-1]):
        if word == "-m" and command[index + 1] == "pytest":
            return True
    return False


def temp_values(command):
    values = []
    index = 0
    while index < len(command):
        word = command[index]
        if word == "--basetemp":
            values.append(command[index + 1] if index + 1 < len(command) else None)
            index += 2
            continue
        if word.startswith("--basetemp="):
            values.append(word.split("=", 1)[1])
        index += 1
    return values


def rooted_path(value, root):
    path = Path(value)
    if not path.is_absolute():
        path = root / path
    return path.resolve()


def inside(root, path):
    try:
        return os.path.commonpath((str(root), str(path))) == str(root)
    except ValueError:
        return False


def read_entries(result):
    try:
        data = json.loads(result.stdout)
    except json.JSONDecodeError as error:
        raise ValueError(f"invalid ctest JSON: {error}") from error
    entries = data.get("tests")
    if not isinstance(entries, list):
        raise ValueError("ctest JSON has no test list")
    return entries


def main(argv=None):
    parser = argparse.ArgumentParser()
    parser.add_argument("--ctest", required=True)
    parser.add_argument("--test-dir", required=True)
    parser.add_argument("--source-dir", required=True)
    args = parser.parse_args(argv)

    result = subprocess.run(
        [args.ctest, "--show-only=json-v1", "--test-dir", args.test_dir],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    if result.returncode:
        print(result.stderr.strip() or "ctest failed", file=sys.stderr)
        return result.returncode

    try:
        entries = read_entries(result)
        root = Path(args.test_dir).resolve()
        source_root = Path(args.source_dir).resolve()
    except (OSError, ValueError) as error:
        print(f"check_pytest_basetemp: {error}", file=sys.stderr)
        return 1

    commands = []
    for entry in entries:
        command = command_words(entry.get("command"))
        commands.append(command)
    source_files = source_paths(commands, source_root)
    source_flags = {}
    for path in source_files:
        try:
            source_flags[path] = source_starts_pytest(path.read_text(encoding="utf-8"))
        except (OSError, UnicodeError):
            source_flags[path] = False

    offenses = []
    roots = {}
    for entry, command in zip(entries, commands):
        if not command:
            continue
        is_pytest = direct_pytest(command)
        if not is_pytest:
            for word in command:
                path = Path(word.split("::", 1)[0])
                if path in source_flags and source_flags[path]:
                    is_pytest = True
                    break
        if not is_pytest:
            continue

        name = str(entry.get("name", "<unnamed>"))
        values = temp_values(command)
        if not values:
            offenses.append((name, "missing --basetemp"))
            continue
        if len(values) != 1:
            offenses.append((name, "multiple --basetemp values"))
            continue
        value = values[0]
        if value is None or not value or value.startswith("-"):
            offenses.append((name, "missing --basetemp value"))
            continue
        try:
            path = rooted_path(value, root)
        except (OSError, ValueError):
            offenses.append((name, "invalid --basetemp path"))
            continue
        if not inside(root, path):
            offenses.append((name, "--basetemp is outside the build tree"))
            continue
        roots.setdefault(str(path), []).append(name)

    for names in roots.values():
        if len(names) > 1:
            for name in names:
                offenses.append((name, "--basetemp is shared"))

    for name, reason in sorted(offenses):
        print(f"{name}: {reason}")
    return 1 if offenses else 0


if __name__ == "__main__":
    raise SystemExit(main())
