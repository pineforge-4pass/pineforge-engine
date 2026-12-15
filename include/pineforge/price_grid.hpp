#pragma once

#include <cmath>
#include <cstdint>
#include <limits>

namespace pineforge::internal {

// A reciprocal grid can spell the same tick as either k / scale or k * tick.
// The reciprocal test determines the grid, never how close a price may be.
inline double decimal_tick_price(double count, double tick) noexcept {
    const double inverse = 1.0 / tick;
    const double scale = std::round(inverse);
    if (scale > 0.0 && 1.0 / scale == tick)
        return count / scale;
    return count * tick;
}

struct PriceGrid {
    double tick;
    double unit = 0;
    double declared_move = 0, declared_scale = 0;
    static constexpr double band_points = 0.01;

    bool active() const noexcept { return tick > 0 && std::isfinite(tick); }
    // Use the declared price step, otherwise the host's default of one tick.
    double step() const noexcept { return unit == 0 ? tick : unit; }
    double pricescale() const noexcept {
        if (declared_scale > 0) return declared_scale;
        const double inverse = 1.0 / step();
        const double scale = std::round(inverse);
        return scale > 0 && 1.0 / scale == step() ? scale : inverse;
    }
    double minmove() const noexcept {
        return declared_move > 0 ? declared_move : std::round(tick / step());
    }

    // Division only proposes an index. Either spelling of the tick must
    // match the price exactly, even when price / step() lost its last bit.
    double exact_index(double price) const noexcept {
        if (active() && std::isfinite(price)) {
            const double k = std::round(price / tick);
            if (k * tick == price || decimal_tick_price(k, tick) == price) return k;
        }
        return std::numeric_limits<double>::quiet_NaN();
    }

    // Drop fractional ticks of distance without dropping a whole tick whose
    // price divides back to just below its count.
    double whole_distance(double distance) const noexcept {
        if (!active()) return distance;
        const double exact = exact_index(distance);
        return (std::isnan(exact) ? std::trunc(distance / tick) : exact) * tick;
    }

    bool has_distance(double distance) const noexcept {
        return distance > 0 && (!active() || distance >= tick);
    }

    // A print at the working tick reaches the level from either direction.
    static bool reached(double price, double level, bool above) noexcept {
        return above ? price >= level : price <= level;
    }

    // At an exact touch the print and the working tick can have different
    // spellings. Book the print when it already names the fill tick.
    double fill_at_print(double print, double level, double fill) const noexcept {
        if (fill == level && print != fill && exact_index(print) == exact_index(level))
            return print;
        return fill;
    }

    // A level goes to the farther tick unless the difference in price
    // steps is at most 0.01 / pricescale.
    double directional(double price, bool above) const noexcept {
        if (!active() || !std::isfinite(price)) return price;
        return (static_cast<double>(count(price, above)) / minmove()) * tick;
    }

    // An exit's working price is counted a second time from count / pricescale.
    double exit_level(double price, bool above) const noexcept {
        if (!active() || !std::isfinite(price)) return price;
        return directional(static_cast<double>(count(price, above)) / pricescale(), above);
    }

    // Recognize an existing grid point without moving a price outside the band.
    double nearby(double price, double band) const noexcept {
        return project(price, [&](double points) {
            const double k = std::floor(points + 0.5);
            return std::abs(points - k) <= band ? decimal_tick_price(k, step()) : price;
        });
    }

private:
    // A double is cut towards zero and held at the signed 64-bit endpoints.
    static std::int64_t cut(double value) noexcept {
        if (value >= 0x1p63) return std::numeric_limits<std::int64_t>::max();
        if (value <= -0x1p63) return std::numeric_limits<std::int64_t>::min();
        return static_cast<std::int64_t>(value);
    }

    // Sums and products wrap at 64 bits. Interpret the result as signed.
    static std::int64_t signed_count(std::uint64_t bits) noexcept {
        if (bits <= std::uint64_t(std::numeric_limits<std::int64_t>::max()))
            return static_cast<std::int64_t>(bits);
        return -1 - static_cast<std::int64_t>(~bits);
    }

    std::int64_t count(double price, bool above) const noexcept {
        const double move = minmove();
        const double exact = exact_index(price);
        const double quotient = price / tick;
        const auto ticks = cut(std::isnan(exact) ? quotient : exact);
        auto index = static_cast<std::uint64_t>(ticks);
        if (quotient >= 0x1p63 || quotient < -0x1p63) {
            if (above) index += price < 0 ? -1 : 1;
        } else if (std::isnan(exact)) {
            const double y = price / step();
            const int direction = above ? 1 : -1;
            double k = static_cast<double>(ticks) * move;
            // From the falling side the last tick passed is the upper one.
            if (direction * (y - k) < 0) {
                k -= direction * move;
                index -= direction;
            }
            if (direction * (y - k) > band_points / pricescale()) index += direction;
        }
        return signed_count(index * static_cast<std::uint64_t>(cut(move)));
    }

    template<class Projection>
    double project(double price, Projection convert) const noexcept {
        if (!active() || !std::isfinite(price)) return price;
        return convert(price / step());
    }
};

// Order placement uses the declared scale for all levels, including
// trail starts. Only an absent declaration uses the order grid fallback.
struct LevelSpacing {
    static constexpr double band_points = PriceGrid::band_points;
    double unit;

    static int decimals(double tick) noexcept {
        if (tick <= 0.0) return -1;
        double scale = 1;
        for (int n = 0; n <= 10; ++n) {
            const double k = std::round(tick * scale);
            if (k >= 1.0 && k / scale == tick) return n;
            scale *= 10.0;
        }
        return -1;
    }

    static double inferred_scale(double tick) noexcept {
        const int n = decimals(tick);
        const double inverse = std::round(1.0 / tick);
        if (inverse > 0 && 1.0 / inverse == tick && (n < 0 || n > 2))
            return inverse;
        return n < 0 ? 0 : std::pow(10.0, n);
    }

    static LevelSpacing for_tick(double tick, double declared) noexcept {
        const double scale = declared > 0 ? declared : inferred_scale(tick);
        if (!(scale > 0)) return {};
        return {1.0 / scale};
    }
};

} // namespace pineforge::internal
