#pragma once

#include <cmath>

namespace pineforge::internal {

// A reciprocal grid can spell the same tick as either k / scale or k * tick.
// The reciprocal test determines the grid, never how close a price may be.
inline double decimal_tick_price(double count, double tick) noexcept {
    const double inverse = 1.0 / tick;
    const double scale = std::floor(inverse + 0.5);
    if (scale > 0.0 && std::abs(inverse - scale) <= 1e-6 * scale)
        return count / scale;
    return count * tick;
}

// Adjacent levels must have disjoint bands.
inline double level_slack(double tick, double slack) noexcept {
    return 2 * slack < tick ? slack : 0;
}

struct PriceGrid {
    double tick;
    double unit = 0; // Without a separate price step, one tick is one step.

    bool active() const noexcept { return tick > 0 && std::isfinite(tick); }
    double step() const noexcept { return unit == 0 ? tick : unit; }
    double minmove() const noexcept { return std::round(tick / step()); }

    // Rule 12a: compare the difference in price steps before rounding.
    double directional_ticks(double price, bool above, double move, double band) const noexcept {
        const double direction = above ? 1 : -1;
        const double y = direction * (price / step());
        const double k = std::floor(y / move);
        const double last = k * move;
        const double ticks = y - last <= band ? k : k + 1;
        return direction * ticks;
    }

    double directional(double price, bool above, double move, double band) const noexcept {
        if (!active() || !std::isfinite(price)) return price;
        return directional_ticks(price, above, move, band) * tick;
    }

    double directional(double price, bool above, double slack) const noexcept {
        if (!active()) return price;
        return directional(price, above, minmove(), level_slack(tick, slack) / step());
    }

    // Recognize an existing grid point without moving a price outside the band.
    double nearby(double price, double band) const noexcept {
        return project(price, [&](double points) {
            const double k = std::floor(points + 0.5);
            return std::abs(points - k) <= band ? decimal_tick_price(k, step()) : price;
        });
    }

private:
    template<class Projection>
    double project(double price, Projection convert) const noexcept {
        if (!active() || !std::isfinite(price)) return price;
        return convert(price / step());
    }
};

// Order placement uses the declared scale for all levels, including
// trail starts. Only an absent declaration uses the order grid fallback.
struct LevelSpacing {
    static constexpr double band_points = 0.01;
    double unit, slack;

    static int decimals(double tick) noexcept {
        if (tick <= 0.0) return -1;
        double scaled = tick;
        for (int n = 0; n <= 10; ++n) {
            const double k = std::floor(scaled + 0.5);
            if (k >= 1.0 && std::abs(scaled - k) <= 1e-6 * k) return n;
            scaled *= 10.0;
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
        return {1.0 / scale, band_points / (scale * scale)};
    }
};

} // namespace pineforge::internal
