// math.asin, math.acos, math.atan, math.log10, math.cos and math.tan of a running
// Pine script, to the last digit, through <pineforge/source/pine_math.hpp>.
//
// The recorded tables come from TradingView (2026-12-23), from numbers made up
// for them, printed with room for forty places. The edges follow from what the
// functions are.
//
// Red-first control: built without the adapter header, the names are the C
// library's functions, which is what a code generator without the adapter
// calls. They end in another digit in rows of each recorded table.
#include <pineforge/na.hpp>

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>

#if __has_include(<pineforge/source/pine_math.hpp>)
#include <pineforge/source/pine_math.hpp>
namespace bound {
using pineforge::source::pine_acos;
using pineforge::source::pine_asin;
using pineforge::source::pine_atan;
using pineforge::source::pine_cos;
using pineforge::source::pine_log10;
using pineforge::source::pine_tan;
using pineforge::source::pine_math_detail::careful_log10;
}  // namespace bound
#else
namespace bound {
double pine_acos(double x) { return std::acos(x); }
double pine_asin(double x) { return std::asin(x); }
double pine_atan(double x) { return std::atan(x); }
double pine_cos(double x) { return std::cos(x); }
double pine_log10(double x) { return std::log10(x); }
double pine_tan(double x) { return std::tan(x); }
double careful_log10(double part, double twos) { return std::log10(part * std::exp2(twos)); }
}  // namespace bound
#endif

namespace {

int failures = 0;

struct Row {
    double argument, value;
};

const double kMissing = pineforge::na<double>();
const double kEndless = std::numeric_limits<double>::infinity();
const double kAboveOne = std::nextafter(1.0, 2.0);
const double kQuarterTurn = 1.5707963267948966;

const Row kAsinRecorded[] = {
    {0.32, 0.32572948729463014}, {0.507, 0.5317007169557098}, {0.58, 0.6187286906722511},
    {0.96, 1.2870022175865685},  {0.987, 1.409375976646468},  {0.995, 1.4707546131833564},
};
const Row kAcosRecorded[] = {
    {-0.94, 2.793426632316832},  {-0.84, 2.568079549166696}, {-0.7, 2.34619382340565},
    {-0.32, 1.896525814089527},  {0.05, 1.5207754699891267}, {0.29, 1.2765694890459143},
    {0.558, 0.9788225856024486}, {0.795, 0.6517887472931206},
};
const Row kAtanRecorded[] = {
    {0.36, 0.3455555805817121}, {0.58, 0.5255837935516101}, {0.87, 0.7159911144163003},
    {2.4, 1.1760052070951352},  {4.4, 1.3473197256542635},  {4.7, 1.361156480920684},
    {9.6, 1.4670039863378537},  {138.1, 1.5635553237350575},
};
const Row kLog10Recorded[] = {
    {1.57, 0.19589965240923377}, {2.48, 0.3944516808262163},  {2.55, 0.4065401804339551},
    {3.23, 0.5092025223311029},  {3.25, 0.5118833609788743},  {4.51, 0.6541765418779605},
    {4.97, 0.696356388733332},   {5.6, 0.7481880270062004},   {5.75, 0.7596678446896304},
    {5.77, 0.7611758131557314},  {7.19, 0.8567288903828826},  {11.5, 1.0606978403536116},
    {50.0, 1.6989700043360187},  {996.27, 2.998377052900985}, {999.7, 2.999869692108268},
    {1000.0, 3.0},
};
const Row kCosRecorded[] = {
    {1.31, 0.25785003253266964},
};
const Row kTanRecorded[] = {
    {0.08, 0.08017110470807255}, {1.49, 12.3498564416258},
};

const Row kAsinEdges[] = {
    {1.0, kQuarterTurn},    {-1.0, -kQuarterTurn},  {0.0, 0.0},
    {-0.0, -0.0},           {-0.58, -0.6187286906722511},
    {kAboveOne, kMissing},  {-kAboveOne, kMissing}, {kEndless, kMissing},
    {kMissing, kMissing},
};
const Row kAcosEdges[] = {
    {1.0, 0.0},            {-1.0, 2.0 * kQuarterTurn}, {0.0, kQuarterTurn},
    {-0.0, kQuarterTurn},  {kAboveOne, kMissing},      {-kAboveOne, kMissing},
    {-kEndless, kMissing}, {kMissing, kMissing},
};
const Row kAtanEdges[] = {
    {1.0, 0.5 * kQuarterTurn}, {0.0, 0.0},
    {-0.0, -0.0},              {-9.6, -1.4670039863378537},
    {kEndless, kQuarterTurn},  {-kEndless, -kQuarterTurn},
    {kMissing, kMissing},
};
const Row kLog10Edges[] = {
    {1.0, 0.0},
    {0.0, -kEndless},
    {-0.0, -kEndless},
    {-1.0, kMissing},
    {kEndless, kEndless},
    {-kEndless, kMissing},
    {kMissing, kMissing},
    {std::numeric_limits<double>::denorm_min(), -323.3062153431158},
    // The largest number with fewer than 53 digits of its own.
    {2.225073858507201e-308, -307.6526555685888},
    // The number is taken apart at 0.70703125: the last one before it, and the first.
    {0.7070312499999999, -0.15056139044266512},
    {0.70703125, -0.15056139044266506},
    // So close to the middle between two numbers that the first steps can't decide.
    {45.46, 1.6576294313889521},
    {70.83, 1.8502172417983895},
};
const Row kCosEdges[] = {
    {0.0, 1.0},
    {-0.0, 1.0},
    {-1.31, 0.25785003253266964},
    // The double nearest to the exact value. TradingView ends in ...415 here.
    {823974.5, -0.7515358970452414},
    {kEndless, kMissing},
    {-kEndless, kMissing},
    {kMissing, kMissing},
};
const Row kTanEdges[] = {
    {0.0, 0.0},            {-0.0, -0.0},          {-1.49, -12.3498564416258},
    {kEndless, kMissing},  {-kEndless, kMissing}, {kMissing, kMissing},
};

void expect(const char* table, double argument, double actual, double expected) {
    const bool ok = std::isnan(expected)
                        ? std::isnan(actual)
                        : actual == expected && std::signbit(actual) == std::signbit(expected);
    if (ok) return;
    std::printf("  FAIL  %s, of %.17g: got %.17g, expected %.17g\n", table, argument, actual,
                expected);
    ++failures;
}

template <std::size_t N>
void check(const char* table, double (*function)(double), const Row (&rows)[N]) {
    std::printf("%s\n", table);
    for (const Row& row : rows) expect(table, row.argument, function(row.argument), row.value);
}

// The logarithm of the number nearest to a power of ten is the whole power.
void powers_of_ten() {
    std::printf("log10_powers_of_ten\n");
    for (int power = -307; power <= 308; ++power) {
        const double number = std::strtod(("1e" + std::to_string(power)).c_str(), nullptr);
        expect("log10_powers_of_ten", number, bound::pine_log10(number), power);
    }
}

// The table and the careful steps end in the same digit: four thousand numbers
// over all rows of the table, each at three sizes.
void every_row() {
    std::printf("log10_every_row\n");
    for (double part = 0.7070312499; part < 1.4140625; part += 0.000171) {
        for (const double twos : {-3.0, 0.0, 7.0}) {
            const double number = part * std::exp2(twos);
            expect("log10_every_row", number, bound::pine_log10(number),
                   bound::careful_log10(part, twos));
        }
    }
}

// The double nearest to a value that has more digits. Next to the middle between
// two doubles even those digits can't tell which one it is.
void nearest(const char* table, double argument, double actual, long double exact) {
    const double value = static_cast<double>(exact);
    const double other = std::nextafter(value, exact > value ? kEndless : -kEndless);
    const long double step = std::fabs(static_cast<long double>(other) - value);
    if (std::fabs(exact - value) < 0.498L * step) expect(table, argument, actual, value);
}

// Four thousand angles of every size, and a thousand next to whole quarter turns.
void every_angle() {
    std::printf("cos_tan_every_angle\n");
    if (std::numeric_limits<long double>::digits <= std::numeric_limits<double>::digits) {
        std::printf("  NOT COMPARED: long double has no more digits here\n");
        return;
    }
    const auto both_ways = [](double angle) {
        for (const double x : {angle, -angle}) {
            nearest("cos_every_angle", x, bound::pine_cos(x), std::cos(static_cast<long double>(x)));
            nearest("tan_every_angle", x, bound::pine_tan(x), std::tan(static_cast<long double>(x)));
        }
    };
    for (double angle = 0.0003; angle < 1.6e6; angle *= 1.0057) both_ways(angle);
    for (int turns = 1; turns < 1000000; turns += 977) both_ways(turns * kQuarterTurn);
}

}  // namespace

int main() {
    check("asin_recorded", bound::pine_asin, kAsinRecorded);
    check("acos_recorded", bound::pine_acos, kAcosRecorded);
    check("atan_recorded", bound::pine_atan, kAtanRecorded);
    check("log10_recorded", bound::pine_log10, kLog10Recorded);
    check("cos_recorded", bound::pine_cos, kCosRecorded);
    check("tan_recorded", bound::pine_tan, kTanRecorded);
    check("asin_edges", bound::pine_asin, kAsinEdges);
    check("acos_edges", bound::pine_acos, kAcosEdges);
    check("atan_edges", bound::pine_atan, kAtanEdges);
    check("log10_edges", bound::pine_log10, kLog10Edges);
    check("cos_edges", bound::pine_cos, kCosEdges);
    check("tan_edges", bound::pine_tan, kTanEdges);
    powers_of_ten();
    every_row();
    every_angle();
    if (failures != 0) {
        std::printf("FAILED: %d\n", failures);
        return 1;
    }
    std::printf("ok\n");
    return 0;
}
