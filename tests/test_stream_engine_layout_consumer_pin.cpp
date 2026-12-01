// SPDX-License-Identifier: Apache-2.0
#include <pineforge/pineforge.h>

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

namespace {

bool read_file(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream buf;
    buf << in.rdbuf();
    out = buf.str();
    return true;
}

bool load_c_abi_source(std::string& out, std::string& used_path) {
    std::vector<std::string> candidates;
    const std::string self(__FILE__);
    const std::size_t last_sep = self.find_last_of("/\\");
    if (last_sep != std::string::npos) {
        const std::string dir = self.substr(0, last_sep);
        const std::size_t parent_sep = dir.find_last_of("/\\");
        if (parent_sep != std::string::npos) {
            candidates.push_back(dir.substr(0, parent_sep) + "/src/c_abi.cpp");
        }
    }
    candidates.push_back("src/c_abi.cpp");
    candidates.push_back("../src/c_abi.cpp");
    candidates.push_back("../../src/c_abi.cpp");
    for (const auto& candidate : candidates) {
        if (read_file(candidate, out)) {
            used_path = candidate;
            return true;
        }
    }
    return false;
}

std::string strip_comments_and_literals(const std::string& src) {
    std::string out;
    out.reserve(src.size());
    const std::size_t n = src.size();
    for (std::size_t i = 0; i < n; ++i) {
        const char c = src[i];
        if (c == '/' && i + 1 < n && src[i + 1] == '/') {
            i += 2;
            while (i < n && src[i] != '\n') ++i;
            out.push_back(' ');
            if (i < n) out.push_back('\n');
            continue;
        }
        if (c == '/' && i + 1 < n && src[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(src[i] == '*' && src[i + 1] == '/')) ++i;
            if (i + 1 < n) ++i;
            out.push_back(' ');
            continue;
        }
        const bool is_digit_sep =
            c == '\'' && i > 0 && std::isalnum(static_cast<unsigned char>(src[i - 1]));
        if (c == '"' || (c == '\'' && !is_digit_sep)) {
            const char quote = c;
            out.push_back(quote);
            out.push_back(quote);
            ++i;
            while (i < n && src[i] != quote) {
                if (src[i] == '\\' && i + 1 < n) ++i;
                ++i;
            }
            continue;
        }
        out.push_back(c);
    }
    return out;
}

bool extract_function_body(const std::string& code, const std::string& name, std::string& body) {
    std::size_t pos = 0;
    while ((pos = code.find(name, pos)) != std::string::npos) {
        const bool left_ok =
            pos == 0 || !(std::isalnum(static_cast<unsigned char>(code[pos - 1])) || code[pos - 1] == '_');
        std::size_t cur = pos + name.size();
        const bool right_ok =
            cur == code.size() || !(std::isalnum(static_cast<unsigned char>(code[cur])) || code[cur] == '_');
        if (!left_ok || !right_ok) {
            pos = cur;
            continue;
        }
        while (cur < code.size() && std::isspace(static_cast<unsigned char>(code[cur]))) ++cur;
        if (cur >= code.size() || code[cur] != '(') {
            pos = cur;
            continue;
        }
        int parens = 0;
        while (cur < code.size()) {
            if (code[cur] == '(') ++parens;
            else if (code[cur] == ')') {
                --parens;
                if (parens == 0) {
                    ++cur;
                    break;
                }
            }
            ++cur;
        }
        while (cur < code.size() && std::isspace(static_cast<unsigned char>(code[cur]))) ++cur;
        if (cur >= code.size() || code[cur] != '{') {
            pos = cur;
            continue;
        }
        const std::size_t open_brace = cur;
        int braces = 0;
        while (cur < code.size()) {
            if (code[cur] == '{') ++braces;
            else if (code[cur] == '}') {
                --braces;
                if (braces == 0) {
                    body = code.substr(open_brace + 1, cur - open_brace - 1);
                    return true;
                }
            }
            ++cur;
        }
        return false;
    }
    return false;
}

std::vector<std::string> tokenize(const std::string& expr) {
    std::vector<std::string> tokens;
    const std::size_t n = expr.size();
    std::size_t i = 0;
    while (i < n) {
        const unsigned char ch = static_cast<unsigned char>(expr[i]);
        if (std::isspace(ch)) {
            ++i;
            continue;
        }
        if (std::isalpha(ch) || expr[i] == '_') {
            const std::size_t start = i;
            while (i < n && (std::isalnum(static_cast<unsigned char>(expr[i])) || expr[i] == '_')) ++i;
            tokens.push_back(expr.substr(start, i - start));
            continue;
        }
        if (std::isdigit(ch)) {
            const std::size_t start = i;
            while (i < n && (std::isalnum(static_cast<unsigned char>(expr[i])) || expr[i] == '\'')) ++i;
            tokens.push_back(expr.substr(start, i - start));
            continue;
        }
        if (i + 1 < n) {
            const std::string two = expr.substr(i, 2);
            if (two == ">=" || two == "<=" || two == "==" || two == "!=" || two == "&&" || two == "||") {
                tokens.push_back(two);
                i += 2;
                continue;
            }
        }
        tokens.emplace_back(1, expr[i]);
        ++i;
    }
    return tokens;
}

bool parse_positive_uint_literal(const std::string& token, uint64_t& value) {
    if (token.empty() || !std::isdigit(static_cast<unsigned char>(token[0]))) return false;
    std::size_t i = 0;
    uint64_t acc = 0;
    constexpr uint64_t kMax = std::numeric_limits<uint64_t>::max();
    while (i < token.size() && std::isdigit(static_cast<unsigned char>(token[i]))) {
        const uint64_t digit = static_cast<uint64_t>(token[i] - '0');
        if (acc > (kMax - digit) / 10u) return false;
        acc = acc * 10u + digit;
        ++i;
    }
    if (i == 0 || acc == 0) return false;
    for (; i < token.size(); ++i) {
        if (token[i] != 'u' && token[i] != 'U' && token[i] != 'l' && token[i] != 'L') return false;
    }
    value = acc;
    return true;
}

}  // namespace

int main() {
    std::string source;
    std::string source_path;
    if (!load_c_abi_source(source, source_path)) {
        std::cerr << "FAIL: unable to open src/c_abi.cpp\n";
        return 1;
    }
    const std::string code = strip_comments_and_literals(source);
    std::string body;
    if (!extract_function_body(code, "strategy_stream_engine_layout_version", body)) {
        std::cerr << "FAIL: strategy_stream_engine_layout_version body not found in "
                  << source_path << "\n";
        return 1;
    }

    const std::string needle = "static_assert";
    bool found_layout_assert = false;
    uint64_t min_stamp = 0;
    std::size_t pos = 0;
    while ((pos = body.find(needle, pos)) != std::string::npos) {
        const bool left_ok =
            pos == 0 || !(std::isalnum(static_cast<unsigned char>(body[pos - 1])) || body[pos - 1] == '_');
        std::size_t cur = pos + needle.size();
        const bool right_ok =
            cur == body.size() || !(std::isalnum(static_cast<unsigned char>(body[cur])) || body[cur] == '_');
        if (!left_ok || !right_ok) {
            pos = cur;
            continue;
        }
        while (cur < body.size() && std::isspace(static_cast<unsigned char>(body[cur]))) ++cur;
        if (cur >= body.size() || body[cur] != '(') {
            pos = cur;
            continue;
        }
        const std::size_t open_paren = cur;
        int depth = 0;
        std::size_t comma_pos = std::string::npos;
        std::size_t close_paren = std::string::npos;
        for (; cur < body.size(); ++cur) {
            if (body[cur] == '(') {
                ++depth;
            } else if (body[cur] == ')') {
                --depth;
                if (depth == 0) {
                    close_paren = cur;
                    break;
                }
            } else if (body[cur] == ',' && depth == 1 && comma_pos == std::string::npos) {
                comma_pos = cur;
            }
        }
        if (close_paren == std::string::npos) {
            std::cerr << "FAIL: unterminated static_assert in strategy_stream_engine_layout_version\n";
            return 1;
        }
        const std::size_t cond_end = comma_pos != std::string::npos ? comma_pos : close_paren;
        const std::string cond = body.substr(open_paren + 1, cond_end - open_paren - 1);
        const auto tokens = tokenize(cond);
        bool mentions_layout = false;
        for (const auto& tok : tokens) {
            if (tok == "PF_STREAM_ENGINE_LAYOUT_VERSION") {
                mentions_layout = true;
                break;
            }
        }
        if (mentions_layout) {
            found_layout_assert = true;
            uint64_t parsed = 0;
            if (tokens.size() != 3 || tokens[0] != "PF_STREAM_ENGINE_LAYOUT_VERSION"
                || tokens[1] != ">=" || !parse_positive_uint_literal(tokens[2], parsed)) {
                std::cerr << "FAIL: strategy_stream_engine_layout_version must require a lower bound "
                             "(PF_STREAM_ENGINE_LAYOUT_VERSION >= <stamp>), found: "
                          << cond << "\n";
                return 1;
            }
            if (parsed > min_stamp) min_stamp = parsed;
        }
        pos = close_paren + 1;
    }

    if (!found_layout_assert) {
        std::cerr << "FAIL: strategy_stream_engine_layout_version has no static_assert on "
                     "PF_STREAM_ENGINE_LAYOUT_VERSION\n";
        return 1;
    }

    const uint32_t runtime_stamp = strategy_stream_engine_layout_version();
    if (runtime_stamp != PF_STREAM_ENGINE_LAYOUT_VERSION) {
        std::cerr << "FAIL: strategy_stream_engine_layout_version() returned " << runtime_stamp
                  << ", expected header stamp " << PF_STREAM_ENGINE_LAYOUT_VERSION << "\n";
        return 1;
    }
    if (static_cast<uint64_t>(runtime_stamp) < min_stamp) {
        std::cerr << "FAIL: runtime layout stamp " << runtime_stamp
                  << " is below consumer lower bound " << min_stamp << "\n";
        return 1;
    }
    return 0;
}
