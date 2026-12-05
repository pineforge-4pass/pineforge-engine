#include <pineforge/ta.hpp>

#include <cmath>
#include <cstdio>

namespace {

struct Sample {
    double k;
    double d;
    bool crossover;
    bool crossunder;
};

class StochRsiChain {
public:
    Sample move(double change) {
        close_ += change;
        const double r = rsi_.compute(close_);
        const double k = k_.compute(stoch_.compute(r, r, r));
        const double d = d_.compute(k);
        return {k, d, crossover_.compute(k, d), crossunder_.compute(k, d)};
    }

private:
    double close_ = 100.0;
    pineforge::ta::RSI rsi_{14};
    pineforge::ta::Stoch stoch_{14};
    pineforge::ta::SMA k_{3};
    pineforge::ta::SMA d_{3};
    pineforge::ta::Crossover crossover_;
    pineforge::ta::Crossunder crossunder_;
};

// Two windows of unit moves establish a steady RSI. One opposite move
// balances its smoothed gain and loss (each previous mean has weight 13).
// Flat closes preserve that balance while the earlier extreme is still in
// the Stoch window. Both three-bar means then see a constant input.
Sample plateau(StochRsiChain& chain, double trend) {
    chain.move(0.0);
    for (int i = 0; i < 28; ++i) chain.move(trend);
    Sample last = chain.move(-13.0 * trend);
    for (int i = 0; i < 5; ++i) last = chain.move(0.0);
    return last;
}

bool check_cross(const char* name, Sample bar, bool upward) {
    if ((upward ? bar.k > bar.d : bar.k < bar.d) &&
        bar.crossover == upward && bar.crossunder == !upward) return true;
    std::fprintf(stderr, "FAIL %s: expected %s only, got K=%.17g D=%.17g over=%d under=%d\n",
                 name, upward ? "crossover" : "crossunder", bar.k, bar.d,
                 bar.crossover, bar.crossunder);
    return false;
}

bool check_plateau_exit(const char* name, double direction) {
    StochRsiChain chain;
    const Sample tie = plateau(chain, direction);
    if (!std::isfinite(tie.k) || tie.k != tie.d || tie.crossover || tie.crossunder) {
        std::fprintf(stderr, "FAIL %s: expected K=D with no cross, got "
                     "K=%.17g D=%.17g over=%d under=%d\n",
                     name, tie.k, tie.d, tie.crossover, tie.crossunder);
        return false;
    }
    return check_cross(name, chain.move(direction), direction > 0);
}

// measured on TradingView with owned scripts (2026-12-05)
bool upward_cross_after_exact_plateau_tie() {
    return check_plateau_exit("upward plateau exit", 1.0);
}

// measured on TradingView with owned scripts (2026-12-05)
bool downward_cross_after_exact_plateau_tie() {
    return check_plateau_exit("downward plateau exit", -1.0);
}

// measured on TradingView with owned scripts (2026-12-05)
bool cross_control_without_a_tie() {
    StochRsiChain chain;
    plateau(chain, 1.0);
    chain.move(1.0);
    chain.move(1.0);
    // The two gains lift Stoch off its floor. A large loss puts Stoch back
    // at its floor while the previous K and D values remain unequal.
    const Sample before = chain.move(-100.0);
    if (!(before.k > before.d)) {
        std::fprintf(stderr, "FAIL ordinary cross: expected K>D before the cross, "
                     "got K=%.17g D=%.17g\n", before.k, before.d);
        return false;
    }
    return check_cross("ordinary cross", chain.move(-1.0), false);
}

}  // namespace

int main() {
    return upward_cross_after_exact_plateau_tie() &&
           downward_cross_after_exact_plateau_tie() &&
           cross_control_without_a_tie() ? 0 : 1;
}
