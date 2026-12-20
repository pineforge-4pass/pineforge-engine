/*
 * engine_lower_tf.cpp — finer-timeframe sub-bar synthesis: fixed intraday
 * timeframe parsing, the input : requested ratio, and evenly sampled
 * sub-bars carved from one input bar. Which flag combinations a source
 * language admits on such a request is that language's policy and lives with
 * its evaluator (src/source/pine_security_eval.cpp), not here.
 */

#include "engine_internal.hpp"
#include <pineforge/runtime_children.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <unordered_set>

namespace pineforge {
namespace internal {


bool is_fixed_intraday_minute_tf(const std::string& tf) {
    if (tf.empty()) {
        return false;
    }
    // Accept all-digit minute TFs ("1", "5", "15") and digit-prefixed
    // seconds TFs ("15S", "30S", "45S"). The seconds form must be
    // exactly one or more digits followed by a single trailing 'S'
    // (case-insensitive); a bare "S" with no digits is rejected.
    std::size_t digit_end = tf.size();
    char last = tf.back();
    if (last == 'S' || last == 's') {
        digit_end = tf.size() - 1;
        if (digit_end == 0) {
            return false;  // bare "S"
        }
    }
    for (std::size_t i = 0; i < digit_end; ++i) {
        if (std::isdigit(static_cast<unsigned char>(tf[i])) == 0) {
            return false;
        }
    }
    return true;
}


bool supports_lower_tf_emulation(const std::string& input_tf,
                                        const std::string& requested_tf,
                                        int* out_ratio,
                                        int* out_requested_seconds) {
    if (!is_fixed_intraday_minute_tf(input_tf) || !is_fixed_intraday_minute_tf(requested_tf)) {
        return false;
    }

    int input_seconds = tf_to_clock_seconds(input_tf);
    int requested_seconds = tf_to_clock_seconds(requested_tf);
    if (input_seconds <= 0 || requested_seconds <= 0 || requested_seconds >= input_seconds) {
        return false;
    }
    if (input_seconds % requested_seconds != 0) {
        return false;
    }

    int ratio = input_seconds / requested_seconds;
    if (ratio <= 1) {
        return false;
    }

    if (out_ratio != nullptr) {
        *out_ratio = ratio;
    }
    if (out_requested_seconds != nullptr) {
        *out_requested_seconds = requested_seconds;
    }
    return true;
}


#ifndef NDEBUG
thread_local std::uint64_t lower_tf_syntheses_for_test = 0;
#endif
std::vector<Bar> synthesize_lower_tf_bars(const Bar& input_bar,
                                                 int ratio,
                                                 int requested_seconds) {
    if (ratio <= 1 || requested_seconds <= 0) return {};
    const auto children = runtime_children(input_bar, {ratio, requested_seconds});
    std::vector<Bar> out;
    out.reserve(children.size());
    for (const auto& child : children) out.push_back(child);
    return out;
}


}  // namespace internal
}  // namespace pineforge
