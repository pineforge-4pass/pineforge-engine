inline double _pf_whole_steps(double value, double step) {
    // Recorded on TradingView 2026-12-13: whole steps use the exact half.
    if (step == std::floor(step)) return std::round(value / step);

    // Recorded on TradingView 2026-12-13: distance below half in decimal steps.
    constexpr double half_step_margin = 1e-10;
    // Divide only the remainder by the step to keep precision at large prices.
    const double magnitude = std::abs(value);
    const double steps_per_block = std::max(1.0, std::floor(1.0 / step + 0.5));
    const double block = steps_per_block * step;
    const double blocks = std::floor(magnitude / block);
    const double remainder = magnitude - blocks * block;
    // Add the margin to the exact distance of the part over a whole count from the half.
    // Added to a count of millions it is lost, and the half of a very small step would go down.
    const double count = remainder / step, full = std::floor(count);
    const double steps = blocks * steps_per_block + full
        + std::ceil(count - full - 0.5 + half_step_margin);
    return std::copysign(steps, value);
}

// Recorded on TradingView 2026-12-22, to the last bit: on a step below 1 the whole part
// stands apart, and the fraction is its count of steps over the inverse of the step.
inline double _pf_on_step(double value, double step) {
    const double size = std::abs(value), whole = std::floor(size);
    return std::copysign(whole + _pf_whole_steps(size - whole, step) / (1.0 / step), value);
}

inline double _pf_round_digits(double value, double digits) {
    if (std::isnan(digits)) return digits;
    if (!std::isfinite(value)) return value;
    const double scale = std::pow(10.0, digits), step = 1.0 / scale;
    // Adding 0.0 keeps zero positive.
    return (step < 1.0 ? _pf_on_step(value, step) : _pf_whole_steps(value, step) / scale) + 0.0;
}
