// Values recorded on TradingView, rounded to ten decimal places.
#include <pineforge/detail/ta_lookback.hpp>
#include <pineforge/source/pine_ta_cci.hpp>
#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/source/pine_ta_series_ma.hpp>
#include <pineforge/source/pine_ta_series_osc.hpp>
#include <pineforge/source/pine_ta_series_stats.hpp>

#include <array>
#include <cmath>
#include <iostream>
#include <optional>

namespace {
namespace ta = pineforge::ta;
namespace src = pineforge::source;
const double N = pineforge::na<double>();
int failures = 0;

void expect(const char* name, int bar, double got, double want) {
    if (std::isnan(want) ? std::isnan(got) : std::abs(got - want) <= 1e-9) return;
    std::cerr << "FAIL " << name << " on bar " << bar << ": got " << got
              << ", expected " << want << '\n';
    ++failures;
}

// A replacement can change both the source and whether it is missing.
struct Call {
    int bar;
    double x;
    bool first_again = false;
    bool twice = false;

    template<class Indicator, class... Args>
    void check(const char* name, Indicator& indicator, double want, Args... args) const {
        const double value = first_again ? indicator.recompute(x, args...)
                                         : indicator.compute(x, args...);
        expect(name, bar, value, want);
        if (twice) {
            indicator.compute(-901.0, args...);
            expect(name, bar, indicator.compute(x, args...), want);
        }
        indicator.recompute(-123.0, args...);
        indicator.recompute(N, args...);
        expect(name, bar, indicator.recompute(x, args...), want);
    }
};

double source(int c) { return (11 * c * c + 17 * c) % 101 + 1; }
double sparse(int c) {
    return (c % 37 >= 20 && c % 37 <= 22) || (c % 53 >= 30 && c % 53 <= 36) ||
           (5 * c * c + 3 * c) % 11 < 2 ? N : source(c);
}

struct Row {
    int bar;
    double wma, hma, rci, dev, cci, line, cog, swma, alma, rank;
    // The last two columns are calculated from the source held five bars ago.
    double delta = N, rate = N;
};

const Row branch[] = {
    {0, N,N,N,N,N,N,N,N,N,N},
    {2, N,N,N,N,N,N,N,N,N,N},
    {5, N,N,44.72135955,N,N,47.4,N,37.3333333333,N,60},
    {8, N,N,11.1803398875,N,N,N,N,74.1666666667,67.3549948732,40,21,72.4137931034},
    {10, N,N,44.72135955,N,N,N,N,53.6666666667,47.4327565833,0,-36,-45.5696202532},
    {11, 52.7333333333,N,61.5587011251,9.16,45.1237263464,52,-3.4324324324,49,49.9698744702,60,-21,-26.5822784810},
    {13, N,N,61.5587011251,N,N,N,N,N,N,0},
    {16, 56.3333333333,N,67.082039325,N,N,N,N,N,N,0,-5,-8.6206896552},
    {19, 46.6666666667,N,5.1298917604,N,N,N,N,49.6666666667,N,0},
    {21, 37.6666666667,N,-10,9.88,-63.4278002699,N,-3.0495495495,36.6666666667,33.9696309172,40,-18,-33.9622641509},
    {22, 43.5333333333,N,90,11.72,64.8464163823,N,-2.6260504202,38,44.3642029476,100,6,11.3207547170},
    {24, N,N,90,N,N,N,N,N,N,0},
    {27, 63.3333333333,N,40,N,N,N,N,N,N,40,13,22.0338983051},
    {30, 67.4666666667,69.9333333333,30,N,N,61.6,N,70.1666666667,N,0},
    {32, 66.8666666667,68.0666666667,30,7.8,104.2735042735,56.8,-3.4280936455,64.6666666667,65.5065052511,100,0,0},
    {33, 45.6666666667,48.0777777778,-30,20.24,-163.372859025,26.2,-3.4888059701,55.1666666667,43.2237806259,0,-68,-94.4444444444},
    {35, 35.2,24.8555555556,15.3896752813,26.08,13.8036809816,53.2,-2.5074626866,24.5,26.6396627887,40,-2,-3.2786885246},
    {38, N,N,15.3896752813,N,N,N,N,N,N,0},
    {41, 50.3333333333,34.0666666667,-10.2597835209,N,N,N,N,N,N,0,-26,-44.0677966102},
    {43, 44.8666666667,42.5666666667,50,N,N,62,N,N,N,40},
    {44, N,N,50,N,N,N,N,N,N,0},
    {46, N,N,50,N,N,N,N,N,N,0},
    {49, N,N,50,N,N,N,N,N,N,0},
    {52, 52,44.6333333333,-60,N,N,N,N,N,N,0},
    {54, 60.2666666667,58.9,30,N,N,N,N,N,N,40},
};

struct Five {
    ta::WMA wma{5};
    ta::HMA hma{9};
    ta::RCI rci{5};
    ta::Dev dev{5};
    ta::CCI cci{5};
    src::PineCci pine_cci{5};
    src::PineRci pine_rci{5};
    src::SeriesWma sw;
    src::SeriesDev sd;
    src::SeriesCci sc;

    void check(Call call, double w, double h, double r, double d, double c, double native) {
        call.check("wma", wma, w);
        call.check("hma", hma, h);
        // ta::RCI has no answer on a bar without a source; the converted call
        // (PineRci) repeats the one before it.
        call.check("rci", rci, std::isnan(call.x) ? N : native);
        call.check("dev", dev, d);
        call.check("cci", cci, c);
        call.check("PineCci", pine_cci, c);
        call.check("PineRci", pine_rci, r);
        call.check("SeriesWma", sw, w, 5);
        call.check("SeriesDev", sd, d, 5);
        call.check("SeriesCci", sc, c, 5);
    }
};

void in_branch(int origin, bool again) {
    Five five;
    ta::Linreg line(5);
    ta::COG cog(5);
    ta::SWMA swma;
    ta::ALMA alma(5);
    ta::PercentRank rank(5);
    ta::Change change(5);
    src::PineMom mom(5);
    src::PineRoc roc(5);
    src::SeriesLinreg sl;
    src::SeriesCog sg;
    src::SeriesAlma sa;
    src::SeriesPercentrank sp;
    src::SeriesMom sm;
    src::SeriesRoc sr;
    int c = 0;
    for (const auto& row : branch) {
        ta::BarContextScope at(origin + row.bar, origin);
        Call call{origin + row.bar, sparse(c++), again, again};
        five.check(call, row.wma, row.hma, row.rci, row.dev, row.cci, row.rci);
        call.check("linreg", line, row.line, 0);
        call.check("cog", cog, row.cog);
        call.check("swma", swma, row.swma);
        call.check("alma", alma, row.alma);
        call.check("percentrank", rank, row.rank);
        call.check("change", change, row.delta, 5);
        call.check("PineMom", mom, row.delta);
        call.check("PineRoc", roc, row.rate);
        call.check("SeriesLinreg", sl, row.line, 0, 5);
        call.check("SeriesCog", sg, row.cog, 5);
        call.check("SeriesAlma", sa, row.alma, 0.85, 6, 5);
        call.check("SeriesPercentrank", sp, row.rank, 5);
        call.check("SeriesMom", sm, row.delta, 5);
        call.check("SeriesRoc", sr, row.rate, 5);
    }
}

void every_bar(bool context) {
    struct Pair { double w1,h1,r1, w2,h2,r2,d2,c2; };
    const Pair rows[] = {
        {N,N,N, N,N,N,N,N}, {N,N,N, N,N,N,N,N}, {N,N,N, N,N,N,N,N},
        {N,N,N, N,N,N,N,N}, {N,N,N, N,N,N,N,N},
        {N,N,N, 53.2666666667,N,30,13.36,30.9381237525},
        {60.3333333333,N,46.1690258438, N,N,30,N,N},
        {60.6666666667,N,50, 53.8,N,10,N,N},
        {N,N,50, 47.3333333333,N,-30,N,N},
        {51.9333333333,N,-5.1298917604, 42.6666666667,N,-30,N,N},
        {53,N,-30, 46.5333333333,N,70,N,N},
        {N,N,-30, N,N,70,N,N},
        {59.7333333333,N,56.4288093647, 58.4,N,90,N,N},
        {61.5333333333,N,60, 61.5333333333,65.8185185185,80,N,N},
        {N,N,60, 66.4666666667,72.7148148148,71.818484646,N,N},
        {43.3333333333,49.1222222222,-5.1298917604, 46.2666666667,54.7148148148,-20.5195670417,N,N},
        {45.8666666667,39.4851851852,-60, 48.0666666667,44.0518518519,-71.818484646,19.84,18.1451612903},
        {N,N,-60, N,N,-71.818484646,N,N},
        {43.1333333333,37.3111111111,35.909242323, 43.8666666667,38.2666666667,-40,N,N},
        {46.4,43.6703703704,20, 46.4,43.2962962963,10,N,N},
        {N,N,20, N,N,10,N,N},
        {52.4,52.9222222222,56.4288093647, N,N,10,N,N},
        {49.6666666667,53.2074074074,30, N,N,10,N,N},
        {N,N,30, 52,51.0333333333,-30,N,N},
        {57.6666666667,57.8,46.1690258438, 60.8666666667,60.0444444444,30,N,N},
    };
    Five a, b;
    int i = 0;
    for (const auto& r : rows) {
        std::optional<ta::BarContextScope> at;
        if (context) at.emplace(i, 0);
        // Native RCI starts a bar earlier. Both sums of squared rank
        // distances are 8 on bar 4; the first series then holds 60.
        a.check({i, i % 3 == 2 ? N : source(i)}, r.w1,r.h1,r.r1,N,N,
                i == 4 || i == 5 ? 60 : r.r1);
        b.check({i, sparse(i)}, r.w2,r.h2,r.r2,r.d2,r.c2, i == 4 ? 60 : r.r2);
        ++i;
    }
}

void short_rows(bool context) {
    ta::WMA wma(2);
    ta::Dev dev(2);
    src::SeriesWma sw;
    src::SeriesDev sd;
    ta::RCI native(5);
    src::PineRci rci(5);
    ta::Linreg line(1);
    src::SeriesLinreg series;
    const double w[] = {3,6,N,12}, d[] = {1,3,N,5}, r[] = {1,2,N,4,5,6,7,8};
    const double rank[] = {N,N,N,N,N,90,100,100};
    for (int i = 0; i < 8; ++i) {
        std::optional<ta::BarContextScope> at;
        if (context) at.emplace(i, 0);
        if (i < 4) {
            const double weighted = i == 1 ? 5 : i == 3 ? 10 : N;
            const double deviation = i == 1 ? 1 : N;
            Call{i, w[i]}.check("short wma", wma, weighted);
            Call{i, w[i]}.check("short series wma", sw, weighted, 2);
            Call{i, d[i]}.check("short dev", dev, deviation);
            Call{i, d[i]}.check("short series dev", sd, deviation, 2);
        }
        // On bar four the native ranks are 1, 2, 0, 3, 4 (squared distance 6).
        // On bar two it has no source.
        Call{i, r[i]}.check("short native rci", native, i == 4 ? 70 : rank[i]);
        Call{i, r[i]}.check("short rci", rci, rank[i]);
        if (i < 3) {
            const int offset = i == 0 ? 0 : i + 1;
            Call{i, source(i)}.check("one point", line, N, offset);
            Call{i, source(i)}.check("series one point", series, N, offset, 1);
        }
    }
    if (context) {
        src::PineRoc roc(3);
        src::SeriesRoc rates;
        for (int i = 0; i <= 9; i += 3) {
            ta::BarContextScope at(i, 0);
            const double rate = i ? 300.0 / (i - 2) : N;
            Call{i, i + 1.0}.check("every third bar", roc, rate);
            Call{i, i + 1.0}.check("series every third bar", rates, rate, 3);
        }
    }
}

void late_rows() {
    struct Late { int bar; double line, cog, dev, cci; };
    const Late rows[] = {
        {1347,73.2,-2.56,14.6,136.9863013699},
        {1350,69,-4.0066889632,22.84,-19.8482194980},
        {1352,53.4,-4.0886524823,21.48,-72.6256983240},
        {1353,30.8,-3.4562043796,17.08,-77.2833723653},
        {1355,43.8,-2.2945454545,13.6,19.6078431373},
    };
    ta::Linreg line(5);
    ta::COG cog(5);
    ta::Dev dev(5);
    src::PineCci cci(5);
    int c = 0, k = 0;
    for (int i = 0; i <= 1355; ++i) {
        if (i * 7 % 11 >= 5) continue;
        ta::BarContextScope at(i, 0);
        const double x = source(c++);
        const Late got{i, line.compute(x, 0), cog.compute(x), dev.compute(x), cci.compute(x)};
        if (i < rows[0].bar) continue;
        const auto& want = rows[k++];
        expect("late bar", i, i, want.bar);
        expect("late linreg", i, got.line, want.line);
        expect("late cog", i, got.cog, want.cog);
        expect("late dev", i, got.dev, want.dev);
        expect("late cci", i, got.cci, want.cci);
    }
    expect("late calls", 1355, k, 5);
}

struct Fixed {
    int n;
    ta::WMA w{n};
    ta::ALMA a{n};
    ta::Linreg l{n};
    ta::COG g{n};
    ta::Dev d{n};
    src::PineCci c{n};
    ta::PercentRank p{n};
    src::PineMom m{n};
    src::PineRoc r{n};
};

void changing_length() {
    Fixed fixed[] = {{3}, {5}, {7}};
    src::SeriesWma w;
    src::SeriesAlma a;
    src::SeriesLinreg l;
    src::SeriesCog g;
    src::SeriesDev d;
    src::SeriesCci c;
    src::SeriesPercentrank p;
    src::SeriesMom m;
    src::SeriesRoc r;
    ta::Change change(7);
    int i = 0;
    for (int bar = 0; i < 60; ++bar) {
        if (bar * 7 % 11 >= 5) continue;
        ta::BarContextScope at(bar, 0);
        const double x = sparse(i);
        const int n = fixed[i++ % 3].n;
        for (auto& f : fixed) {
            const std::array<double, 9> want{
                f.w.compute(x), f.a.compute(x), f.l.compute(x, 0), f.g.compute(x),
                f.d.compute(x), f.c.compute(x), f.p.compute(x), f.m.compute(x), f.r.compute(x)};
            if (f.n != n) continue;
            expect("changing wma", bar, w.compute(x, n), want[0]);
            expect("changing alma", bar, a.compute(x, 0.85, 6, n), want[1]);
            expect("changing linreg", bar, l.compute(x, 0, n), want[2]);
            expect("changing cog", bar, g.compute(x, n), want[3]);
            expect("changing dev", bar, d.compute(x, n), want[4]);
            expect("changing cci", bar, c.compute(x, n), want[5]);
            expect("changing percentrank", bar, p.compute(x, n), want[6]);
            expect("changing mom", bar, m.compute(x, n), want[7]);
            expect("changing change", bar, change.compute(x, n), want[7]);
            expect("changing roc", bar, r.compute(x, n), want[8]);
        }
    }
}

void far_apart() {
    ta::PercentRank rank(5);
    ta::Change lag(5);
    ta::Linreg line(5);
    ta::SWMA average;
    {
        ta::BarContextScope at(0, 0);
        rank.compute(2);
        lag.compute(2, 5);
        line.compute(2, 0);
        average.compute(2);
    }
    constexpr int bar = 100001;
    ta::BarContextScope at(bar, 0);
    expect("long gap rank", bar, rank.compute(8), 100);
    expect("long gap lag", bar, lag.compute(8, 5), 6);
    expect("long gap swma", bar, average.compute(8), 3);
    // Bar 100001 writes slot 5; slots 1..4 have never been written.
    expect("long gap line", bar, line.compute(8, 0), 4.8);
}
}  // namespace

int main() {
    in_branch(0, false);
    in_branch(700, false);
    in_branch(0, true);
    for (bool context : {false, true}) {
        every_bar(context);
        short_rows(context);
    }
    late_rows();
    changing_length();
    {
        // Length seven is still allowed. An older write can outlive
        // seven calls when several calls reach the same regression slot.
        pineforge::detail::TaLookbackScope limit(6);
        changing_length();
    }
    far_apart();
    return failures ? 1 : 0;
}
