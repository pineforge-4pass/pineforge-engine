// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "report_spool.hpp"

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

namespace pineforge::live {

// Stored reports have two shapes: the first delta has arrays.<name>.items;
// a checkpoint has closed_trades and arrays under report. Only these lists
// grow with the run. Frame one item at a time and let the normal JSON reader
// validate its strings, numbers and nested values, even across buffer cuts.
class StoredReportReader {
public:
    using Next = std::function<std::string_view()>;

    explicit StoredReportReader(Next next) : next_(std::move(next)) {}

    // Return the object without the streamed items. With no destination this
    // is a syntax check, for a checkpoint about to be replayed.
    Json read(SpooledReportDocument* destination, bool first) {
        destination_ = destination;
        Json root = object([&](const std::string& name, Json& member) {
            if (first && name == "arrays") {
                member = object([&](const std::string& array, Json& patch) {
                    patch = object([&](const std::string& key, Json& field) {
                        if (key == "items") {
                            items(array, 4);
                            field.kind = Json::Kind::Array;
                        } else field = value(3);
                    });
                });
            } else if (name == "closed_trades" && peek() == '[') {
                items(name, 2);
            } else if (name == "report" && peek() == '{') {
                member = object([&](const std::string& key, Json& field) {
                    if (peek() == '[' && key != "closed_trades") items(key, 3);
                    else field = value(2);
                });
                remove_arrays(member, false);
            } else member = value(1);
        });
        if (peek() != -1) invalid();
        remove_arrays(root, true);
        return root;
    }

private:
    [[noreturn]] static void invalid() { throw std::runtime_error("invalid stored report"); }

    int current() {
        if (chunk_.empty()) chunk_ = next_();
        return chunk_.empty() ? -1 : static_cast<unsigned char>(chunk_.front());
    }
    int peek() {
        for (;;) {
            const int c = current();
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r') return c;
            chunk_.remove_prefix(1);
        }
    }
    bool take(char c) {
        if (peek() != c) return false;
        chunk_.remove_prefix(1);
        return true;
    }

    // An unquoted delimiter at the original nesting level ends the value.
    // Keeping the raw token also preserves decimal spellings through dump().
    Json value(unsigned depth, bool item = false) {
        token_.clear();
        bool quoted = false, escaped = false;
        unsigned nested = 0;
        peek();
        for (;;) {
            const auto c = current();
            if (c == -1) break;
            if (quoted) {
                if (escaped) escaped = false;
                else if (c == '\\') escaped = true;
                else if (c == '"') quoted = false;
            } else if (!nested && (c == ',' || c == ':' || c == '}' || c == ']' ||
                                    c == ' ' || c == '\t' || c == '\n' || c == '\r')) {
                break;
            } else if (c == '"') quoted = true;
            else if (c == '[' || c == '{') ++nested;
            else if (c == ']' || c == '}') --nested;
            if (depth + nested > 32 || token_.size() == frame_bytes) invalid();
            token_ += static_cast<char>(c);
            chunk_.remove_prefix(1);
        }
        // A damaged object must not turn the small scalar tree into a list
        // of unbounded size. Only the array items have independent frames.
        if (!item) {
            if (token_.size() > remaining_) invalid();
            remaining_ -= token_.size();
        }
        return parse_own_json(token_);
    }

    template<class Member>
    Json object(Member member) {
        if (!take('{')) invalid();
        Json result = Json::object({});
        if (take('}')) return result;
        do {
            if (peek() != '"') invalid();
            const auto name = value(0).text();
            if (!take(':')) invalid();
            auto inserted = result.members.try_emplace(name);
            if (!inserted.second) invalid();
            member(name, inserted.first->second);
        } while (take(','));
        if (!take('}')) invalid();
        return result;
    }
    void items(const std::string& name, unsigned depth) {
        if (!take('[')) invalid();
        if (destination_) destination_->append(name, {});
        if (!take(']')) {
            do {
                auto item = value(depth, true);
                if (destination_) destination_->append(name, {item.dump()});
            } while (take(','));
            if (!take(']')) invalid();
        }
    }
    void remove_arrays(Json& object, bool root) {
        if (!destination_) return;
        for (auto it = object.members.begin(); it != object.members.end();) {
            if ((it->first == "closed_trades") == root && destination_->array(it->first))
                it = object.members.erase(it);
            else ++it;
        }
    }

    Next next_;
    static constexpr std::size_t frame_bytes = 1024 * 1024;
    std::size_t remaining_ = frame_bytes;
    std::string_view chunk_;
    std::string token_;
    SpooledReportDocument* destination_ = nullptr;
};

} // namespace pineforge::live
