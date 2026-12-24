#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace pineforge {

// A text that the engine keeps, lent to a reader: the name or the comment of a trade. It is read
// where it lies, so a script that asks for every trade on every bar makes no text anew. Where the
// engine can't promise the place, the text comes with a copy of its own. Whoever keeps it takes a
// std::string, and it turns into one by itself.
//
// It is good until the script's calculation ends. Trades come, change and leave between two of them.
// A program that trades inside its own call keeps the text of an open trade only until that trade,
// and that of a closed one until 256 more trades have closed.
class LentText : public std::string_view {
    std::unique_ptr<char[]> own_; // null: the text lies with the engine

    void show(std::string_view text) noexcept { static_cast<std::string_view&>(*this) = text; }

public:
    // The empty text.
    LentText() noexcept : std::string_view("", 0) {}
    // A text that stays where it lies.
    explicit LentText(std::string_view place) noexcept : std::string_view(place) {}
    // A copy of so many bytes. `write` puts them into its room.
    template<class Write>
    static LentText copy_of(std::size_t size, Write&& write) {
        LentText text;
        if (size == 0) return text;
        text.own_.reset(new char[size]);
        write(text.own_.get());
        text.show({text.own_.get(), size});
        return text;
    }
    static LentText copy_of(std::string_view place) {
        return copy_of(place.size(), [&](char* room) { place.copy(room, place.size()); });
    }

    LentText(const LentText& other) : LentText(other.own_ ? copy_of(other) : LentText(std::string_view(other))) {}
    LentText(LentText&& other) noexcept : std::string_view(other), own_(std::move(other.own_)) {
        if (own_) other.show({"", 0});
    }
    LentText& operator=(LentText other) noexcept {
        std::string_view::swap(other);
        own_.swap(other.own_);
        return *this;
    }
    ~LentText() = default;

    operator std::string() const { return std::string(data(), size()); }

    // The length tells most texts apart before anybody reads one.
    friend bool operator==(const LentText& a, std::string_view b) noexcept {
        return a.size() == b.size() && traits_type::compare(a.data(), b.data(), b.size()) == 0;
    }
    friend bool operator==(std::string_view a, const LentText& b) noexcept { return b == a; }
    friend bool operator==(const LentText& a, const LentText& b) noexcept { return a == std::string_view(b); }
    friend bool operator!=(const LentText& a, std::string_view b) noexcept { return !(a == b); }
    friend bool operator!=(std::string_view a, const LentText& b) noexcept { return !(b == a); }
    friend bool operator!=(const LentText& a, const LentText& b) noexcept { return !(a == b); }
    // There is no `+` here: who joins texts keeps the result. A converted script checks the length
    // of what it joins in a `+` of its own for std::string, and one for this type would go past it.
};

// As for a std::string: the empty text, and the byte that stands for a missing one (na.hpp).
inline bool is_na(const LentText& text) noexcept {
    return text.empty() || (text.size() == 1 && text.front() == '\xff');
}

} // namespace pineforge
