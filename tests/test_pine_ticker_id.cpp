// Ticker IDs taken apart and put together (pine_ticker_id.hpp). The rule: first
// the symbol that data settings hold; its prefix stands before the first colon
// and its ticker behind it; without a colon the whole symbol is the ticker. The
// escapes are JSON's own (RFC 8259, section 7). Made-up names only.

#include <pineforge/source/pine_ticker_id.hpp>

#include <cstdio>
#include <string>

namespace {

namespace source = pineforge::source;

int failures = 0;

void same_part(const std::string& id, const char* part, const std::string& got,
               const std::string& expected) {
    if (got == expected) return;
    ++failures;
    std::printf("FAIL %s of %s: '%s', expected '%s'\n", part, id.c_str(), got.c_str(),
                expected.c_str());
}

void names(const std::string& id, const std::string& symbol) {
    same_part(id, "symbol", source::ticker_id_symbol(id), symbol);
}

void parts(const std::string& id, const std::string& symbol, const std::string& prefix,
           const std::string& ticker) {
    names(id, symbol);
    same_part(id, "prefix", source::ticker_id_prefix(id), prefix);
    same_part(id, "ticker", source::ticker_id_ticker(id), ticker);
}

void plain_ids() {
    parts("XEX:ABC", "XEX:ABC", "XEX", "ABC");
    parts("ABC", "ABC", "", "ABC");
    parts("A:B:C", "A:B:C", "A", "B:C");
    parts(":ABC", ":ABC", "", "ABC");
    parts("XEX:", "XEX:", "", "");
    parts("", "", "", "");
}

void ids_with_data_settings() {
    parts(R"(={"session":"extended","symbol":"XEX:ABC"})", "XEX:ABC", "XEX", "ABC");
    parts(R"(={"symbol":"XEX:ABC","session":"extended"})", "XEX:ABC", "XEX", "ABC");
    parts(R"(={ "symbol" : "XEX:ABC" })", "XEX:ABC", "XEX", "ABC");
    parts(R"(={"session":"extended","symbol":"ABC"})", "ABC", "", "ABC");
    // One setting around another.
    parts(R"(={"inputs":{},"symbol":{"session":"extended","symbol":"XEX:ABC"},"type":"candles"})",
          "XEX:ABC", "XEX", "ABC");
    // The word as a value is no member's name.
    parts(R"(={"type":"symbol","symbol":"XEX:ABC"})", "XEX:ABC", "XEX", "ABC");
}

void escapes() {
    parts(R"(={"symbol":"X\"E\\X:\/A\u0042C"})", R"(X"E\X:/ABC)", R"(X"E\X)", "/ABC");
    names(R"(={"symbol":"\b\f\n\r\t"})", "\b\f\n\r\t");
    // One, two, three and four bytes of UTF-8.
    names(R"(={"symbol":"\u007a\u00e9\u20AC\ud83d\ude00"})",
          "z\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80");
}

// A text whose settings hold no symbol, or cannot be read, stays whole.
void ids_that_hold_no_symbol() {
    for (const char* id : {"={}", R"(={"session":"extended"})", R"(={"symbol":7})",
                           R"(={"symbol":"XEX:ABC)", R"(={"symbol":"\x"})", R"(={"symbol":"\u12"})",
                           R"(={"symbol":"\ud83d"})", R"(={"symbol":"\ude00"})", "=XEX:ABC"})
        names(id, id);
}

void put_together() {
    same_part("XEX and ABC", "id", source::make_ticker_id("XEX", "ABC"), "XEX:ABC");
    same_part("no exchange and ABC", "id", source::make_ticker_id("", "ABC"), "ABC");
    // The parts of a symbol give the symbol back.
    for (const char* id : {"XEX:ABC", "ABC", "A:B:C"})
        same_part(id, "id", source::make_ticker_id(source::ticker_id_prefix(id),
                                                   source::ticker_id_ticker(id)), id);
}

}  // namespace

int main() {
    plain_ids();
    ids_with_data_settings();
    escapes();
    ids_that_hold_no_symbol();
    put_together();
    return failures == 0 ? 0 : 1;
}
