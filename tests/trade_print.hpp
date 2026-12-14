// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/version.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace trade_print {

inline const char* output() { return std::getenv("PINEFORGE_TRADE_PRINT"); }

inline std::string quote(std::string_view text) {
    constexpr char hex[] = "0123456789abcdef";
    std::string result = "\"";
    for (unsigned char c : text) {
        if (c < 32) {
            result += "\\u00";
            result += hex[c >> 4];
            result += hex[c & 15];
        } else {
            if (c == '"' || c == '\\') result += '\\';
            result += static_cast<char>(c);
        }
    }
    return result + '"';
}

inline std::string text(const std::string& s) { return s.empty() ? "null" : quote(s); }

inline std::string number(double value) {
    if (!std::isfinite(value)) return "null";
    char buffer[64];
    const auto end = std::to_chars(buffer, buffer + sizeof buffer, value);
    return {buffer, end.ptr};
}

using Number = std::optional<double>;

inline std::string number(Number value) { return value ? number(*value) : "null"; }

inline Number decimal(std::string_view token) {
    if (!token.empty() && token.front() == '+') token.remove_prefix(1);
    if (token.empty()) return {};
    double n = 0;
    const auto end = token.data() + token.size();
    const auto read = std::from_chars(token.data(), end, n);
    if (read.ec != std::errc{} || read.ptr != end || !std::isfinite(n)) return {};
    return n;
}

inline void append(std::string& items, const std::string& item) {
    if (!items.empty()) items += ',';
    items += item;
}

struct Trade {
    std::string entry, exit;
    Number entry_price, exit_price, size;
    std::string side{}, entry_time{}, exit_time{};

    std::string json() const {
        std::string result = "{\"entry\":" + text(entry) + ",\"exit\":" + text(exit)
            + ",\"entry_price\":" + number(entry_price) + ",\"exit_price\":" + number(exit_price)
            + ",\"size\":" + number(size);
        if (!side.empty()) result += ",\"side\":" + quote(side);
        if (!entry_time.empty()) result += ",\"entry_time\":" + entry_time;
        if (!exit_time.empty()) result += ",\"exit_time\":" + exit_time;
        return result + "}";
    }
};

struct Side {
    std::optional<std::vector<Trade>> trades;
    Number end_position, average;
    std::string fills, closes;

    // The tables use '-' for an observed empty list. A missing column
    // never creates a vector. Keep every occurrence in its input order.
    void pieces(const std::vector<std::string>& words, Number price = {}) {
        trades.emplace();
        for (const auto& word : words) {
            if (word == "-") continue;
            const auto gt = word.find('>'), colon = word.rfind(':');
            if (gt >= colon || colon == std::string::npos) return trades.reset();
            const auto exit = word.substr(gt + 1, colon - gt - 1);
            trades->push_back({word.substr(0, gt), exit, price, exit == "Z" ? Number{} : price,
                               decimal(word.substr(colon + 1))});
        }
    }

    template<class T>
    void host_trade(const T& t, const std::string& entry, const std::string& exit, bool open) {
        trades->push_back({entry, open ? "Z" : exit, t.entry_price, open ? Number{} : Number{t.exit_price},
                           t.qty, t.is_long ? "long" : "short", std::to_string(t.entry_time),
                           open ? "" : std::to_string(t.exit_time)});
    }

    template<class Host>
    void closed(const Host& host) {
        trades.emplace();
        for (std::size_t i = 0; i < host.closed_trade_count(); ++i) {
            const auto t = host.closed_trade(i);
            host_trade(t, t.entry_comment, t.exit_comment, t.open_at_end);
        }
    }

    template<class Host>
    void position(const Host& host) {
        const auto current = host.physical_position();
        end_position = current.signed_units;
        average = current.average_price;
    }

    template<class Machine>
    void holding(const Machine& machine, const std::string& units) {
        end_position = decimal(units);
        const auto held = machine.held();
        if (!held) return;
        double total = 0;
        for (const auto& lot : machine.lots()) total += lot.steps * lot.opened_at;
        average = total / held;
    }

    std::string json() const {
        std::string rows;
        if (trades) for (const auto& trade : *trades) append(rows, trade.json());
        std::string result = "{\"trades\":" + (trades ? "[" + rows + "]" : "null")
            + ",\"end_position\":" + number(end_position) + ",\"average_price\":" + number(average);
        if (!fills.empty()) result += ",\"fills\":" + quote(fills);
        if (!closes.empty()) result += ",\"close_positions\":" + quote(closes);
        return result + "}";
    }
};

// Only the two snapshots feed this result. The original test can accept
// another order, sum pieces, or fail on a field outside this comparison.
inline std::string comparison(const Side& recorded, const Side& played) {
    const auto& a = recorded.trades;
    const auto& b = played.trades;
    std::string compared, missing;
    bool equal = true;
    const auto check = [&](const std::string& name, bool have, bool same, const std::string& why) {
        if (have) {
            append(compared, quote(name));
            if (!same) equal = false;
        } else {
            append(missing, quote(name + ": " + why));
        }
    };
    const auto absent = [](bool left, bool right) {
        return !left && !right ? "both sides lack " : !left ? "recording lacks " : "replay lacks ";
    };
    const std::string no_list = std::string(absent(bool(a), bool(b))) + "a trade list";
    check("trades", a && b, a && b && a->size() == b->size(), no_list);
    const auto pairs = a && b ? std::min(a->size(), b->size()) : 0;
    const auto present = [](const std::string& value) { return !value.empty(); };
    const auto finite = [](Number n) { return n && std::isfinite(*n); };
    const auto column = [&](const std::string& name, auto member, auto available) {
        bool seen = false, same = true;
        std::size_t skipped = 0;
        std::string why = !a || !b ? no_list : "no paired trades";
        for (std::size_t i = 0; i < pairs; ++i) {
            const auto& left = (*a)[i].*member;
            const auto& right = (*b)[i].*member;
            if (!available(left) || !available(right)) {
                ++skipped;
                why = std::string(absent(available(left), available(right))) + name;
                continue;
            }
            seen = true;
            if (left != right) same = false;
        }
        check(name, seen, same, why);
        if (seen && skipped)
            append(missing, quote(name + ": unavailable for " + std::to_string(skipped) + " paired trades"));
    };
    column("entry", &Trade::entry, present);
    column("exit", &Trade::exit, present);
    column("entry_price", &Trade::entry_price, finite);
    column("exit_price", &Trade::exit_price, finite);
    column("size", &Trade::size, finite);
    const bool left = finite(recorded.end_position), right = finite(played.end_position);
    check("end_position", left && right, recorded.end_position == played.end_position,
          std::string(absent(left, right)) + "a signed end position");
    return "\"compared\":[" + compared + "],\"not_compared\":[" + missing + "],\"verdict\":"
        + quote(!a || !b ? "not compared" : equal ? "equal" : "different");
}

struct Record {
    std::string test, table, program, player;
    Side recorded, played;
    std::string note, reason;
    Number tick;
    std::size_t line = 0;

    std::string json(const char* status, const char* grade) const {
        std::string result = "{\"family\":" + quote(table) + ",\"program\":" + quote(program)
            + ",\"revision\":" + quote(PINEFORGE_GIT_SHA) + ",\"test\":" + quote(test)
            + ",\"player\":" + quote(player) + ",\"line\":" + std::to_string(line)
            + ",\"status\":" + quote(status) + ",\"recorded\":" + recorded.json()
            + ",\"played\":" + played.json() + "," + comparison(recorded, played)
            + ",\"test_grade\":" + quote(grade);
        if (tick) result += ",\"tick\":" + number(tick);
        if (!note.empty()) result += ",\"note\":" + quote(note);
        if (!reason.empty()) result += ",\"reason\":" + quote(reason);
        return result + "}\n";
    }
};

// Save the original operands while they are in scope. Append once, after
// the reader has taken its own verdict branch, including early returns.
class Row {
    const char* path_;
    std::optional<Record> record_;

public:
    const char* status = "not played";
    const char* grade = "NOT COMPARED";

    template<class Save>
    void capture(Save save) noexcept {
        if (!record_) return;
        try {
            save(*record_);
        } catch (...) {
            // A diagnostic failure must not become a replay failure.
            record_.reset();
        }
    }

    void key(const std::vector<std::string>& fields) noexcept {
        capture([&](Record& out) {
            if (fields.size() >= 3)
                out.program = fields[0] + " " + fields[1] + " n=" + fields[2];
        });
    }

    Row(const char* test, std::string_view table, const char* player, std::size_t line,
        const std::vector<std::string>* fields = nullptr, const char* path = output()) noexcept
        : path_(path) {
        if (!path_ || !*path_) return;
        record_.emplace();
        capture([&](Record& out) {
            out.line = line;
            out.test = test;
            out.table = table;
            out.player = player;
            out.program = "program " + std::to_string(line);
        });
        if (fields) key(*fields);
    }

    Row(const Row&) = delete;
    Row& operator=(const Row&) = delete;

    void error(const char* message) noexcept {
        capture([&](Record& out) { out.reason = message; });
    }

    ~Row() {
        capture([&](Record& out) {
            std::ofstream(path_, std::ios::app) << out.json(status, grade);
        });
    }
};

} // namespace trade_print
