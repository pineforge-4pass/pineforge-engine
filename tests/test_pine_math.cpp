// math.asin, math.acos, math.atan and math.log10 of a running Pine script, to
// the last digit, through <pineforge/source/pine_math.hpp>.
//
// The four recorded tables come from TradingView (2026-12-23), from numbers
// made up for them, printed with room for forty places. The edges follow from
// what the functions are.
//
// Red-first control: built without the adapter header, the four names are the
// C library's functions, which is what a code generator without the adapter
// calls. They end in another digit in many rows of each recorded table.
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
using pineforge::source::pine_log10;
using pineforge::source::pine_math_detail::careful_log10;
}  // namespace bound
#else
namespace bound {
double pine_acos(double x) { return std::acos(x); }
double pine_asin(double x) { return std::asin(x); }
double pine_atan(double x) { return std::atan(x); }
double pine_log10(double x) { return std::log10(x); }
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

}  // namespace

int main() {
    check("asin_recorded", bound::pine_asin, kAsinRecorded);
    check("acos_recorded", bound::pine_acos, kAcosRecorded);
    check("atan_recorded", bound::pine_atan, kAtanRecorded);
    check("log10_recorded", bound::pine_log10, kLog10Recorded);
    check("asin_edges", bound::pine_asin, kAsinEdges);
    check("acos_edges", bound::pine_acos, kAcosEdges);
    check("atan_edges", bound::pine_atan, kAtanEdges);
    check("log10_edges", bound::pine_log10, kLog10Edges);
    powers_of_ten();
    every_row();
    if (failures != 0) {
        std::printf("FAILED: %d\n", failures);
        return 1;
    }
    std::printf("ok\n");
    return 0;
}
