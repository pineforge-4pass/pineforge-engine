#pragma once

#include "declared_currency.hpp"
#include "../strategy_module_symbol.hpp"
#include "../../runner/json.hpp"
#include <pineforge/run_failure.hpp>

#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace pineforge::source::detail {

extern "C" std::uint32_t strategy_capabilities_api_version() PF_WEAK_STRATEGY_EXPORT;
extern "C" int strategy_capabilities_receipt(pf_strategy_t, char*, std::size_t, std::size_t*,
                                             char*, std::size_t) PF_WEAK_STRATEGY_EXPORT;

[[noreturn]] static void refuse_currency_receipt(const char* message) {
    throw coded<std::runtime_error>(RunFailureCode::strategy_library_incompatible,
                                    {{"reason", "capabilities_receipt_invalid"}}, message);
}

// Resolve a field only when the module supplied a definite declaration.
static std::optional<live::Json> compiled_declaration(const BacktestEngine& host, std::string_view name) {
    using ::pineforge::detail::strategy_module_symbol;
    const auto version = strategy_module_symbol(host, "strategy_capabilities_api_version",
                                                PF_LINKED(strategy_capabilities_api_version));
    if (!version || version() != PF_CAPABILITIES_API_VERSION) return {};
    const auto read = strategy_module_symbol(host, "strategy_capabilities_receipt",
                                             PF_LINKED(strategy_capabilities_receipt));
    const pf_strategy_t handle = const_cast<BacktestEngine*>(&host); // the C export has no const handle
    std::size_t required = 0;
    if (!read || read(handle, nullptr, 0, &required, nullptr, 0) != PF_SETTINGS_BUFFER_TOO_SMALL ||
        required < 2 || required > 1024 * 1024)
        refuse_currency_receipt("cannot read the compiled strategy's currency declaration");
    std::vector<char> receipt(required, '\1'); // The exporter must write the terminating NUL.
    std::size_t written = 0;
    if (read(handle, receipt.data(), receipt.size(), &written, nullptr, 0) != PF_SETTINGS_OK ||
        written != required || receipt.back() != '\0')
        refuse_currency_receipt("incomplete compiled strategy currency declaration");

    constexpr auto invalid = "invalid compiled strategy currency declaration";
    live::Json document;
    try {
        document = live::parse_json(std::string_view(receipt.data(), written - 1));
        if (document.at("version").integer<unsigned>() != 1) return {};
    } catch (const std::runtime_error&) {
        refuse_currency_receipt(invalid);
    }
    const auto* unresolved = document.find("unresolved");
    if (!unresolved || unresolved->kind != live::Json::Kind::Array)
        refuse_currency_receipt(invalid);
    bool pending = false;
    for (const auto& field : unresolved->items) {
        if (field.kind != live::Json::Kind::String) refuse_currency_receipt(invalid);
        if (field.value == name) pending = true;
    }
    const auto* declarations = document.find("declarations");
    if (!declarations || declarations->kind != live::Json::Kind::Object)
        refuse_currency_receipt(invalid);
    if (pending) return {};
    const auto* field = declarations->find(std::string(name));
    return field ? *field : live::Json{};
}

// The account's currency as a code, empty for the symbol's own. Null where the module doesn't say.
static std::optional<std::string> compiled_account_currency(const BacktestEngine& host) {
    const auto currency = compiled_declaration(host, "currency");
    if (!currency) return {};
    if (currency->kind != live::Json::Kind::String)
        refuse_currency_receipt("invalid compiled strategy currency declaration");
    return std::string(declared_currency(currency->value));
}

static bool compiled_account_uses_quote(const BacktestEngine& host, const std::string& quote) {
    const auto account = compiled_account_currency(host);
    return account && account_uses_quote(*account, quote);
}

} // namespace pineforge::source::detail
