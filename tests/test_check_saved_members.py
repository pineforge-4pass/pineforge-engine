#!/usr/bin/env python3
"""The gate on saved members: green on this tree, red without any one member."""
from __future__ import annotations

from dataclasses import replace
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import check_saved_members as gate


HEADER = """
#pragma once
#define PLUS(a, \\
             b) a + b
namespace pineforge {
namespace ta {
enum class Kind : unsigned char { One, Two };
template<class T> struct Later;
template<class T>
class Base {
    std::vector<T> kept_;
};
/* class Hidden { int not_there_; }; */
class Full : public Base<int> {
    struct Bar { double high = na<double>(), low; };
    struct Defined_elsewhere;
public:
    explicit Full(int length, Kind kind = Kind::One) : length_(length), pairs_{1, 2} { if (length < 3) {} }
    Full(const Full&) = default;
    ~Full() {}
    Full& operator=(const Full& other) { return *this; }
    bool operator()(int a) const noexcept { return a > length_; }
    explicit operator bool() const { return true; }
    [[nodiscard]] static int count() { return seen_; }
    template<class I> auto compute(I src) -> std::enable_if_t<(sizeof(I) > 1), double> { return src; }
    friend bool same(const Full& a, const Full& b) { return a.length_ == b.length_; }
private:
    friend class Other;
    using Pair = std::pair<int, int>;
    static constexpr int limit_ = 3;
    inline static thread_local int seen_ = 0;
    int length_;            // int commented_;
    Pair pairs_;
    std::map<int, std::vector<double>> table_{{1, {2.0, 3.0}}};
    long long first_ = -1, second_ = std::max<int>(1, 2), big_ = 1'000;
    mutable double levels_[11], *pointer_ = nullptr;
    double (*turn_)(double, int) = nullptr;
    unsigned flag_ : 1, other_ : 3;
    std::uint32_t : 32;
    std::uint32_t : 32;
    bool less_ = 1 < 2;
    Bar bar_, saved_bar_;
    struct { int inner; } nameless_;
    const Full& made_from_;
    static Full none();
};
struct Empty { void nothing() {} };
template<class T, bool Large = (sizeof(T) > 8)> class Store { T value_; };
template<class T> class Store<T, true> { int number_; };
}
}
"""

LINES = """
namespace pineforge {
using Alias = ta::Full;
// PF_SAVED(ta::Commented, a);
PF_SAVED(Alias, kept_, length_, pairs_, table_, first_, second_, big_,
         levels_, pointer_, turn_, flag_, other_, bar_, saved_bar_, nameless_);
PF_SAVED_NOT(ta::Full, less_, "a (made-up) reason, with a comma");
PF_SAVED(Alias::Bar, high, low);
PF_SAVED(ta::Base<int>, kept_);
PF_NEVER_SAVED(ta::Full::(unnamed), "a record of this test");
PF_SAVED(ta::Store<int>, value_);
using LargeStore = ta::Store<int, true>;
PF_SAVED(LargeStore, number_);
}
"""

# The engine itself: only a class with a line or a Kind of its own is compared.
ENGINE = """
namespace pine::orders {
class Desk : public om::Machine, Listener { int pending_ = 0; };
}
namespace pineforge { namespace detail { class Motor { int turns_; }; }
inline namespace engine_script_run_v23 {
class Part { std::unique_ptr<detail::Motor> motor_; };
class Engine : public Part { double price_, room_[2]; void (*free_)(void*) noexcept = nullptr; int used_; Engine& self_; };
class Nobody { int asks_for_it_; };
struct Other { int told_; };
Other::Other() try : told_(1) {} catch (...) { throw; }
}
}
"""
ENGINE_LINES = """
using pineforge::Engine;
PF_SAVED_BASE(::pine::orders::Desk, order_machine::Machine);
PF_SAVED(::pine::orders::Desk, pending_);
PF_SAVED(Engine, price_);
PF_SAVED_BY_HAND(Engine, free_, motor_);
PF_SAVED_NONE(Engine, "a reason, for two", room_, used_);
template<>
struct Kind<Other> { static void write(Writer& out, const Other& other); };
"""


class Reading(unittest.TestCase):
    def setUp(self) -> None:
        self.classes = gate.ClassReader("made_up.hpp", HEADER).classes
        self.lines = gate.read_lines("lines.hpp", LINES, {})

    def test_members(self) -> None:
        self.assertEqual(sorted(self.classes), [
            "pineforge::ta::Base", "pineforge::ta::Empty", "pineforge::ta::Full",
            "pineforge::ta::Full::(unnamed)", "pineforge::ta::Full::Bar",
            "pineforge::ta::Store", "pineforge::ta::Store<T,true>"])
        full = self.classes["pineforge::ta::Full"]
        self.assertEqual(list(full.members), [
            "length_", "pairs_", "table_", "first_", "second_", "big_", "levels_", "pointer_",
            "turn_", "flag_", "other_", "less_", "bar_", "saved_bar_", "nameless_"])
        self.assertIn(" table_{", HEADER.splitlines()[full.members["table_"] - 1])
        self.assertEqual(list(self.classes["pineforge::ta::Full::Bar"].members), ["high", "low"])

    def test_lines(self) -> None:
        self.assertEqual(self.lines[0].type, "pineforge::ta::Full")
        self.assertEqual(self.lines[1].members, ["less_"])
        self.assertEqual(self.lines[1].reason, "a (made-up) reason, with a comma")
        self.assertEqual(gate.compare(self.classes, self.lines, {}), [])

    def test_macro_is_never_passed_over(self) -> None:
        for text in ("class A { MACRO(1) int a_; };", "MACRO(1) class A { int a_; };"):
            with self.assertRaises(gate.Unreadable, msg=text):
                gate.ClassReader("made_up.hpp", text)

    def test_problems(self) -> None:
        def problems(old: str, new: str, waiting: dict[str, int] | None = None) -> str:
            self.assertEqual(LINES.count(old), 1, old)
            lines = gate.read_lines("lines.hpp", LINES.replace(old, new), {})
            return "\n".join(gate.compare(self.classes, lines, waiting or {}))

        full = "pineforge::ta::Full"
        self.assertIn(f"{full} has no member lost_", problems("first_,", "first_, lost_,"))
        self.assertIn(f"{full} names first_ twice", problems("first_,", "first_, first_,"))
        self.assertIn(f"{full} names less_ and leaves it out", problems("first_,", "first_, less_,"))
        self.assertIn(f"{full}::less_ is neither", problems("PF_SAVED_NOT(ta::Full, less_,",
                                                            "PF_SAVED_NOT(ta::Full, gone_,"))
        self.assertIn(f"{full} leaves out gone_", problems("PF_SAVED_NOT(ta::Full, less_,",
                                                           "PF_SAVED_NOT(ta::Full, gone_,"))
        self.assertIn(f"{full}::kept_ is neither in its line (lines.hpp:5)", problems("Alias, kept_,", "Alias,"))
        self.assertIn(f"{full}::Bar has no line", problems("PF_SAVED(Alias::Bar, high, low);", ""))
        self.assertIn("there is no class pineforge::ta::Gone", problems("ta::Base<int>", "ta::Gone"))
        self.assertIn("pineforge::ta::Store<T,true>::number_ is neither", problems("number_", "value_"))
        self.assertIn(f"{full} has two lines", problems("PF_SAVED(ta::Base<int>, kept_);",
                                                        "PF_SAVED(ta::Base<int>, kept_);"
                                                        "PF_SAVED(ta::Full, kept_);"))
        self.assertIn("waits no longer", problems("Alias, kept_,", "Alias, kept_,", {full: 1}))
        self.assertIn("there is no class pineforge::ta::Gone",
                      problems("Alias, kept_,", "Alias, kept_,", {"pineforge::ta::Gone": 1}))

    def test_the_engine_itself(self) -> None:
        classes = gate.ClassReader("made_up.cpp", ENGINE).classes
        for info in classes.values():
            info.always = False
        self.assertEqual(gate.compare(classes, gate.read_lines("lines.hpp", ENGINE_LINES, {}), {}), [
            "made_up.cpp:3: pine::orders::Desk is made from Listener, which this gate does not read",
            "lines.hpp:6: pineforge::Engine brings motor_ back by hand, and its class pineforge::detail::Motor "
            "(turns_) has no line",
            "made_up.cpp:10: pineforge::Other has a Kind of its own and no line, and no reason to have none"])

    def test_a_built_library(self) -> None:
        saves = "0000 T pineforge::save::save_run(pineforge::BacktestEngine const&)\n"
        refuses = "0010 {} void pineforge::save::refuse_type<{}>(char const*, char const*){}\n"
        self.assertEqual(gate.refused_types(saves), [])
        self.assertEqual(gate.refused_types(
            saves + refuses.format("W", "std::vector<pf_bar_s, std::allocator<pf_bar_s> >", "")
            + refuses.format("t", "Other", " [clone .constprop.0]") + refuses.format("t", "Other", "")),
            ["Other", "std::vector<pf_bar_s, std::allocator<pf_bar_s> >"])
        with self.assertRaises(gate.Unreadable):
            gate.refused_types("0000 T main\n")


class ThisTree(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.classes = gate.read_classes(ROOT)
        cls.lines = gate.read_all_lines(ROOT)
        cls.waiting = gate.read_waiting(ROOT)

    def test_green(self) -> None:
        problems = gate.compare(self.classes, self.lines, self.waiting)
        if problems:  # All of them: assertEqual cuts a long list short.
            self.fail("\n".join(["", *problems, gate.HELP]))

    def test_red_without_any_one_member(self) -> None:
        tried = 0
        for name, own in gate.by_class(self.classes, self.lines)[0].items():
            for at, line in enumerate(own):
                if line.kind not in ("PF_SAVED", "PF_SAVED_BY_HAND"):
                    continue
                for member in line.members:
                    fewer = replace(line, members=[other for other in line.members if other != member])
                    problems = gate.check(name, self.classes, own[:at] + [fewer] + own[at + 1:], False)
                    self.assertTrue(any(f"::{member} is neither" in problem for problem in problems),
                                    f"{line.type} without {member}: {problems}")
                    tried += 1
        self.assertGreater(tried, 0)


if __name__ == "__main__":
    unittest.main()
