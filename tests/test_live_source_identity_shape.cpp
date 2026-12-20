#include <pineforge/source/live_source_identity.hpp>

#include <cstdio>

int main() {
    using Shape = pineforge::source::detail::LiveSourceIdentity::Shape;
    int failures = 0;
    const auto check = [&](Shape shape, unsigned expected) {
        const auto actual = static_cast<unsigned>(shape);
        if (actual != expected) {
            std::fprintf(stderr, "FAIL: expected Shape value %u, got %u\n", expected, actual);
            ++failures;
        }
    };

    check(Shape::Source, 0);
    check(Shape::PairFamily, 1);
    check(Shape::Bracket, 2);
    check(Shape::CloseId, 3);
    check(Shape::ShortHold, 4);
    check(Shape::CurrentExit, 5);
    check(Shape::MarginRevival, 6);
    check(Shape::Cover, 7);
    check(Shape::Spelling, 8);
    check(Shape::SeparatedFamily, 9);
    check(Shape::Unverified, 10);
    check(Shape::CloseLot, 11);
    return failures == 0 ? 0 : 1;
}
