// SPDX-License-Identifier: Apache-2.0
#include "../runner/report.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>

using namespace pineforge::live;

namespace {
// The live wire format before the change: defaultfloat, no padding, 17
// significant digits. In particular, 0.1 is not the shortest round trip.
template<class T> std::string old_text(T value) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(17) << value;
    return out.str();
}

void spellings() {
    using D = std::numeric_limits<double>;
    for (double x : {0.0, -0.0, 1.0, 1.25, 0.1, 1e-4, 1e-5, 1e15, 1e16, 1e17,
                     1e100, 1e-100, 0x1p53, 0x1p64, D::max(), D::lowest(),
                     D::min(), D::denorm_min(), D::infinity(), -D::infinity(),
                     D::quiet_NaN(), -D::quiet_NaN()}) {
        assert(number_text(x) == old_text(x));
        assert(report_number(x).dump() == (std::isfinite(x) ? old_text(x) : "\"NaN\""));
    }
    for (int exponent = -1074; exponent <= 1023; ++exponent) {
        const auto power = std::ldexp(1.0, exponent);
        for (double x : {power, std::nextafter(power, 0.0), std::nextafter(power, D::max())}) {
            assert(number_text(x) == old_text(x));
            assert(number_text(-x) == old_text(-x));
        }
    }
    const auto integer = [](auto n) { assert(report_number(n).dump() == old_text(n)); };
    integer(INT32_MIN); integer(INT32_MAX); integer(INT64_MIN); integer(INT64_MAX);
    integer(UINT32_MAX); integer(UINT64_MAX);
}

void changes() {
    const auto na = std::numeric_limits<double>::quiet_NaN();
    const auto inf = std::numeric_limits<double>::infinity();
    const auto check = [](Json before, Json after) {
        const auto delta = changed_report_fields(Json::object({{"n", before}}),
                                                 Json::object({{"n", after}}));
        if (before.dump() == after.dump()) assert(delta.members.empty());
        else assert(delta.at("n").dump() == after.dump());
    };
    check(report_number(na), report_number(-inf));
    check(report_number(na), Json{});
    check(report_number(0), report_number(-0.0));
    check(report_number(1), report_number(1.0));
    check(report_number(1.0), parse_json("1.0"));
    check(report_number(1), Json::string("1"));
    check(report_number(UINT64_MAX), report_number(UINT64_MAX - 1));
    check(parse_json(R"([{"x":1},null])"), parse_json(R"([{"x":1.0},null])"));

    // Exercise the native comparison too, including a refused commit. The
    // next delta must still start at the last successfully published value.
    for (bool carried : {false, true}) {
        ReportDeltas deltas(true);
        pineforge::report::LiveReportPatch patch;
        const auto update = [&](double value, bool refuse = false) {
            patch.scalars.metrics.all.avg_trade = value;
            const auto commit = [&](const std::string&) {
                if (refuse) throw std::runtime_error("refused");
            };
            return parse_json(carried ? deltas.update(patch, "numbers", 1, 1, commit)
                : deltas.update(patch.scalars, "numbers", 1, 1, std::nullopt, commit));
        };
        update(na);
        for (double value : {inf, -inf, na}) assert(update(value).at("fields").members.empty());
        try { update(-0.0, true); assert(false); }
        catch (const std::runtime_error& e) { assert(std::string(e.what()) == "refused"); }
        for (double value : {-0.0, 0.0, 1.0, std::nextafter(1.0, 2.0), na}) {
            const auto delta = update(value);
            const auto expected = std::isfinite(value) ? old_text(value) : "\"NaN\"";
            assert(delta.at("fields").at("report").at("metrics").at("all").at("avg_trade").dump()
                   == expected);
            assert(update(value).at("fields").members.empty());
        }
    }
}
} // namespace

int main() {
    spellings();
    changes();
}
