#pragma once

#include <string_view>

namespace pineforge::source::detail {

// The currency that strategy() names for the account, as a code: currency.EUR and "EUR" are the
// same one. Empty without a name and for currency.NONE, which leave the account in the symbol's.
inline std::string_view declared_currency(std::string_view spelling) {
    constexpr std::string_view prefix = "currency.";
    if (spelling.substr(0, prefix.size()) == prefix) spelling.remove_prefix(prefix.size());
    return spelling == "NONE" ? std::string_view{} : spelling;
}

// An account in the symbol's own currency needs no rate, any other one does.
inline bool account_uses_quote(std::string_view declared, std::string_view quote) {
    const auto account = declared_currency(declared);
    return account.empty() || account == quote;
}

} // namespace pineforge::source::detail
