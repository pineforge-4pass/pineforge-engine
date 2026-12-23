#include <pineforge/aux_finer_feed.hpp>
#include <pineforge/engine.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <type_traits>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::size_t n = 262144;
constexpr auto missing = std::numeric_limits<std::size_t>::max();

// Use the layout probe's member access convention. Count stored entries,
// including those in scratch, rather than just the resident page capacity.
template<class Tag, auto Member> struct Access {
    friend auto offset(Tag) { return Member; }
};
struct Begin { friend auto offset(Begin); };
struct End { friend auto offset(End); };
template struct Access<Begin, &AuxFinerFeed::chart_begin_>;
template struct Access<End, &AuxFinerFeed::chart_end_>;

template<class T>
std::size_t bytes(const T& offsets) {
    if constexpr (std::is_same_v<T, std::size_t>) return sizeof(offsets);
    else return offsets.size() * sizeof(std::size_t);
}

// Each four chart bars own 2, 0, 1, 1 rows. One earlier row shifts every
// nonempty start to i + 1. The row at the last close is outside the chart.
std::size_t length(std::size_t i) {
    constexpr std::size_t lengths[] = {2, 0, 1, 1};
    return lengths[i % 4];
}

bool measure(bool calendar, std::size_t count, std::size_t& kept) {
    const char* tf = calendar ? "D" : "5";
    const std::int64_t period = calendar ? 86'400'000 : 300'000;
    auto bar = [](std::int64_t t) { return Bar{10, 11, 9, 10, 1, t}; };
    std::vector<Bar> chart, finer;
    chart.reserve(count);
    finer.reserve(count + 2);
    finer.push_back(bar(-60'000));
    std::int64_t open = 0;
    for (std::size_t i = 0; i < count; ++i) {
        chart.push_back(bar(open));
        if (length(i)) finer.push_back(bar(open));
        // Only a calendar bar can own a row past its nominal close.
        if (length(i) == 2) finer.push_back(bar(open + (calendar ? period : 0) + 60'000));
        open += length(i) == 2 ? 2 * period : period;
    }
    finer.push_back(bar(open));

    AuxFinerFeed feed;
    const auto installed = feed.install(finer.data(), static_cast<int>(finer.size()), "1");
    const auto unprepared = feed.digest();
    const auto prepared = feed.prepare_ranges(chart.data(), static_cast<int>(count), tf, "2");
    if (installed != AuxFinerFeed::Refusal::none || prepared != AuxFinerFeed::Refusal::none
        || feed.rows().size() != count + 2) {
        std::cerr << "NOT COMPARED " << tf << " install " << int(installed) << "/0 prepare "
                  << int(prepared) << "/0 rows " << feed.rows().size() << '/' << count + 2 << '\n';
        return false;
    }

    BrokerStateHashSink expected;
    expected.h = feed.rows().digest();
    expected.s("1");  // the feed's word is over its bars, its timeframe and its ranges
    for (bool ends : {false, true}) {
        expected.u(count);
        for (std::size_t i = 0; i < count; ++i)
            expected.u(length(i) ? i + 1 + (ends ? length(i) : 0) : missing);
    }
    auto check = [&](std::size_t i) {
        std::size_t begin = missing, end = missing;
        const bool found = feed.slice(i, begin, end);
        const auto rows = i < count ? length(i) : 0;
        const auto first = rows ? i + 1 : missing;
        const auto last = rows ? first + rows : missing;
        if (found == (rows != 0) && begin == first && end == last) return true;
        std::cerr << "NOT COMPARED " << tf << " chart " << i << " found " << found << '/'
                  << (rows != 0) << " begin " << begin << '/' << first << " end " << end
                  << '/' << last << '\n';
        return false;
    };
    for (std::size_t i = 0; i < count; ++i)
        if (!check(i)) return false;
    for (auto i : {count, count / 2, count / 2, count / 2 + 1, count - 1, n - 3, n - 2,
                   std::size_t{0}})
        if (!check(i)) return false;
    if (feed.digest() != expected.h) {
        std::cerr << "NOT COMPARED " << tf << " count " << count << " digest "
                  << feed.digest() << '/' << expected.h << '\n';
        return false;
    }
    kept = bytes(feed.*offset(Begin{})) + bytes(feed.*offset(End{}));

    // The same long first interval has a forbidden gap on a fixed chart.
    // A refusal, like an explicit clear, must retire the last lookup too.
    if (calendar) {
        const auto refused = feed.prepare_ranges(chart.data(), static_cast<int>(count), "1440", "2");
        if (refused != AuxFinerFeed::Refusal::unmapped) {
            std::cerr << "NOT COMPARED gap refusal " << int(refused) << '/'
                      << int(AuxFinerFeed::Refusal::unmapped) << '\n';
            return false;
        }
    } else {
        feed.clear_ranges();
    }
    std::size_t begin = 0, end = 0;
    const bool stale = feed.slice(0, begin, end);
    if (stale || feed.digest() != unprepared) {
        std::cerr << "NOT COMPARED " << tf << " stale slice " << stale << "/0 digest "
                  << feed.digest() << '/' << unprepared << '\n';
        return false;
    }
    return true;
}
} // namespace

int main() {
    bool flat = true;
    for (bool calendar : {false, true}) {
        std::size_t small = 0, large = 0;
        if (!measure(calendar, n, small) || !measure(calendar, 2 * n, large)) return 2;
        std::cout << (small == large ? "PASS " : "FAIL ") << (calendar ? "calendar" : "fixed")
                  << " offset bytes N=" << n << ": " << small << " 2N=" << 2 * n << ": " << large
                  << (small && large == 2 * small ? " doubled" : "") << '\n';
        flat &= small == large;
    }
    return flat ? 0 : 1;
}
