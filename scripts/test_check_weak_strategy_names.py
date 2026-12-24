#!/usr/bin/env python3
"""Unit tests for scripts/check_weak_strategy_names.py."""
from __future__ import annotations

import contextlib
import io
from pathlib import Path
import tempfile
import unittest

import check_weak_strategy_names as guard

MACROS = '''#pragma once
#if defined(__APPLE__)
#define PF_WEAK_STRATEGY_EXPORT __attribute__((weak_import, visibility("default")))
#define PF_LINKED(function) static_cast<decltype(&function)>(nullptr)
#else
#define PF_WEAK_STRATEGY_EXPORT __attribute__((weak, visibility("default")))
#define PF_LINKED(function) function
#endif
'''
ASK = '''#include "strategy_module_symbol.hpp"
#if defined(__GNUC__)
extern "C" int strategy_may_say(void*, char*,
                                unsigned long) PF_WEAK_STRATEGY_EXPORT;
#endif
int ask() {
    // strategy_may_say(nullptr, nullptr, 0) in a comment is no use of it
    const auto say = look_up("strategy_may_say", PF_LINKED(strategy_may_say));
    decltype(&strategy_may_say) other = nullptr;
    return say || other ? 1 : 0;
}
'''
PUBLIC = '''PF_API int strategy_may_say(void* strategy, char* text, unsigned long size);
'''


class WeakStrategyNames(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name).resolve()
        self.write('src/strategy_module_symbol.hpp', MACROS)
        self.write('src/ask.cpp', ASK)
        self.write('include/pineforge/pineforge.h', PUBLIC)

    def write(self, name: str, text: str) -> None:
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding='utf-8')

    def run_guard(self, *directories: str) -> tuple[int, str]:
        said = io.StringIO()
        with contextlib.redirect_stderr(said), contextlib.redirect_stdout(said):
            code = guard.main(['--root', str(self.root), *directories])
        return code, said.getvalue()

    def assert_refused(self, place: str, words: str, *directories: str) -> None:
        code, said = self.run_guard(*directories)
        self.assertEqual(code, 1, said)
        self.assertIn(f'{place}: {words}', said)

    def test_the_macro_a_type_and_a_declaration_pass(self):
        code, said = self.run_guard()
        self.assertEqual(code, 0, said)

    def test_a_direct_fallback_is_refused(self):
        self.write('src/ask.cpp', ASK.replace('PF_LINKED(strategy_may_say)', 'strategy_may_say'))
        self.assert_refused('src/ask.cpp:8', 'strategy_may_say is used outside PF_LINKED(...)')

    def test_a_name_with_its_namespace_needs_the_macro_too(self):
        self.write('src/ask.cpp', ASK.replace('PF_LINKED(strategy_may_say)',
                                              'PF_LINKED(::pineforge::detail::strategy_may_say)'))
        self.assertEqual(self.run_guard()[0], 0)
        self.write('src/ask.cpp', ASK.replace('PF_LINKED(strategy_may_say)', 'detail::strategy_may_say'))
        self.assert_refused('src/ask.cpp:8', 'strategy_may_say is used outside PF_LINKED(...)')

    def test_a_use_in_another_file_is_refused(self):
        for text in ('int f() { return strategy_may_say(nullptr, nullptr, 0); }\n',
                     'int f() { strategy_may_say(nullptr, nullptr, 0); return 0; }\n',
                     'int f(int x) { if (x) x = 1; else strategy_may_say(nullptr, nullptr, 0); return x; }\n',
                     'int g = strategy_may_say(nullptr, nullptr, 0);\n',
                     'auto h = strategy_may_say;\n',
                     'bool i() { return &strategy_may_say != nullptr; }\n'):
            with self.subTest(text=text):
                self.write('src/call.cpp', text)
                self.assert_refused('src/call.cpp:1', 'strategy_may_say is used outside PF_LINKED(...)')

    def test_a_weak_declaration_needs_the_macro(self):
        for text in ('extern "C" int strategy_new() __attribute__((weak));\n',
                     'extern "C" int strategy_new() __attribute__((visibility("default"), weak));\n',
                     'extern "C" int strategy_new() __attribute__((weak_import));\n',
                     'extern "C" [[gnu::weak]] int strategy_new();\n',
                     '#pragma weak strategy_new\n',
                     '#define OPTIONAL __attribute__((weak))\n'):
            with self.subTest(text=text):
                self.write('include/pineforge/new.hpp', text)
                self.assert_refused('include/pineforge/new.hpp:1',
                                    'a weak declaration without PF_WEAK_STRATEGY_EXPORT')

    def test_a_weak_function_with_its_body_passes(self):
        for text in ('__attribute__((weak)) int mine() { return 1; }\n',
                     '[[gnu::weak]] int mine(int a,\n                      int b)\n{\n    return a + b;\n}\n'):
            with self.subTest(text=text):
                self.write('src/mine.cpp', text)
                code, said = self.run_guard()
                self.assertEqual(code, 0, said)
        for text in ('__attribute__((weak)) int mine();\nint other() { return mine(); }\n',
                     '__attribute__((weak)) int mine(Size size = {});\n'):
            with self.subTest(text=text):
                self.write('src/mine.cpp', text)
                self.assert_refused('src/mine.cpp:1', 'a weak declaration without PF_WEAK_STRATEGY_EXPORT')

    def test_directories_without_a_declaration_are_refused(self):
        self.assert_refused(str(self.root), 'no function is declared with PF_WEAK_STRATEGY_EXPORT under include',
                            'include')
        self.assertEqual(self.run_guard('src')[0], 0)

    def test_this_tree_passes_and_declares_the_known_functions(self):
        self.assertEqual(guard.findings(guard.ROOT), [])
        names = set()
        for path in sorted((guard.ROOT / 'src').rglob('*.?pp')):
            names |= guard.weak_names(guard.without_directives(guard.code_only(path.read_text(encoding='utf-8'))))
        self.assertLessEqual({'strategy_declares_bar_magnifier', 'strategy_reads_trade_history',
                              'strategy_capabilities_receipt'}, names)


if __name__ == '__main__':
    unittest.main()
