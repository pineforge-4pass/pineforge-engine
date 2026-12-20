#include "pine_value_admit_doors.hpp"
#include "pine_value_admission.hpp"
#include <pineforge/engine.hpp>

#include <cmath>
#include <cstddef>
#include <string_view>

namespace pineforge::source {
namespace {

// Unicode scalar UTF-8, using the string's length rather than a C terminator.
// NUL is ASCII; the first continuation bounds exclude overlong encodings,
// surrogate code points and values beyond U+10FFFF.
bool valid_utf8(std::string_view text) noexcept {
    std::size_t index = 0;
    while (index < text.size()) {
        const auto lead = static_cast<unsigned char>(text[index++]);
        if (lead < 0x80) continue;
        std::size_t tails = 0;
        if (lead >= 0xc2 && lead <= 0xdf) tails = 1;
        else if (lead >= 0xe0 && lead <= 0xef) tails = 2;
        else if (lead >= 0xf0 && lead <= 0xf4) tails = 3;
        else return false;
        if (tails > text.size() - index) return false;
        for (std::size_t tail = 0; tail < tails; ++tail) {
            const auto byte = static_cast<unsigned char>(text[index + tail]);
            if (byte < 0x80 || byte > 0xbf) return false;
            if (tail == 0) {
                if (lead == 0xe0 && byte < 0xa0) return false;
                if (lead == 0xed && byte > 0x9f) return false;
                if (lead == 0xf0 && byte < 0x90) return false;
                if (lead == 0xf4 && byte > 0x8f) return false;
            }
        }
        index += tails;
    }
    return true;
}

void admit_text(const std::string& text, const char* field) {
    admit_comment(text, field);
    // IDs, entry selectors and OCA names feed separator-delimited adapter
    // keys. Inspect the entire string, including bytes after an embedded NUL.
    if (text.find('\x1f') != std::string::npos || text.find('\0') != std::string::npos) {
        const std::string_view name(field);
        const auto dot = name.find('.');
        throw coded<std::invalid_argument>(
            RunFailureCode::pine_invalid_argument,
            RunFailureArgs{{"function", std::string("strategy.") + std::string(name.substr(0, dot))},
                           {"argument", std::string(name.substr(dot + 1))},
                           {"rule", "unsupported_combination"}},
            "strategy identifiers cannot contain NUL or unit separator");
    }
}

} // namespace

void admit_comment(const std::string& text, const char* field) {
    if (!valid_utf8(text))
        throw_strategy_value_invalid(field, StrategyValueReason::invalid_unicode);
}

void admit_strategy_entry(const std::string& id, bool,
                          double, double, double,
                          const std::string& comment, const std::string& oca_name,
                          int, int) {
    admit_text(id, value_field::entry_id);
    admit_comment(comment, value_field::entry_comment);
    admit_text(oca_name, value_field::entry_oca_name);
}

void admit_strategy_close(const std::string& id, const std::string& comment,
                          double, double, bool) {
    admit_text(id, value_field::close_id);
    admit_comment(comment, value_field::close_comment);
}

void admit_strategy_close_token(const std::string& id, const std::string& comment,
                                double qty, double qty_percent, bool immediately,
                                std::uint64_t) {
    admit_strategy_close(id, comment, qty, qty_percent, immediately);
}

void admit_strategy_close_all() noexcept {}

void admit_strategy_exit(const std::string& id, const std::string& from_entry,
                         double, double, double, double, double,
                         double qty_percent, const std::string& comment, double,
                         const std::string& oca_name, double, double,
                         const std::optional<std::string>& comment_profit,
                         const std::optional<std::string>& comment_loss,
                         const std::optional<std::string>& comment_trailing) {
    admit_text(id, value_field::exit_id);
    admit_text(from_entry, value_field::exit_from_entry);
    admit_comment(comment, value_field::exit_comment);
    admit_exit_leg_comments(comment_profit, comment_loss, comment_trailing);
    admit_text(oca_name, value_field::exit_oca_name);
    if (std::isfinite(qty_percent) && qty_percent < 0)
        throw coded<std::runtime_error>(
            RunFailureCode::pine_invalid_argument,
            {{"function", "strategy.exit"}, {"argument", "RE10025"}, {"rule", "must_be_positive"}},
            run_error_bar_prefix() +
                "Invalid value of the 'qty_percent' argument in 'strategy.exit'. "
                "A positive value is required.");
}

void admit_strategy_exit_cancel_bracket(const std::string& exit_id,
                                        const std::string& from_entry,
                                        const std::string& comment) {
    admit_text(exit_id, value_field::exit_cancel_bracket_exit_id);
    admit_text(from_entry, value_field::exit_cancel_bracket_from_entry);
    admit_comment(comment, value_field::exit_cancel_bracket_comment);
}

void admit_strategy_cancel(const std::string& id) {
    admit_text(id, value_field::cancel_id);
}

void admit_strategy_cancel_all() noexcept {}

void admit_strategy_order(const std::string& id, bool, double,
                          double, double,
                          const std::string& oca_name, int, const std::string& comment) {
    admit_text(id, value_field::order_id);
    admit_comment(comment, value_field::order_comment);
    admit_text(oca_name, value_field::order_oca_name);
    // The CANCEL path retains non-finite qty for default host sizing and its
    // full-fill sibling cancellation predicate. Ordinary qty NaN is default.
}

} // namespace pineforge::source
