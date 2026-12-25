// Every kind of value comes back as it was, bit by bit, and what can't be true
// is refused.
#include "../src/save_ta_lines.hpp"
#include "saved_and_played_on.hpp"

#include <pineforge/save/strategy.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace saved_test {

enum class Side : signed char { sell = -1, none = 0, buy = 1 };

struct Fill {
    double price = 0;
    Side side = Side::none;
    std::string name;
    bool operator==(const Fill& other) const {
        return price == other.price && side == other.side && name == other.name;
    }
};

// Two holders of one object, and an object that names itself.
struct Owner {
    std::shared_ptr<Fill> first, second;
    std::shared_ptr<const Fill> alone;
    std::shared_ptr<Owner> self;
};

struct Hidden {
    virtual ~Hidden() = default;
};

// Every copy has an object of its own.
struct Deep {
    std::shared_ptr<int> held;
    explicit Deep(int value = 0) : held(std::make_shared<int>(value)) {}
    Deep(const Deep& other) : Deep(*other.held) {}
    Deep& operator=(const Deep& other) {
        held = std::make_shared<int>(*other.held);
        return *this;
    }
};

// Counts its elements in reverse, as a hash of a table could.
struct Backwards {
    std::size_t operator()(int key) const { return static_cast<std::size_t>(-key); }
};

// A class template with its line inside.
template<class T>
class Levels {
    std::vector<T> prices_;
    int drawn_ = 0;
    PF_SAVED_INSIDE(Levels) {
        visit(self.prices_);
        // not saved: drawn_, the test looks for it
    }

public:
    void add(T price) {
        prices_.push_back(price);
        ++drawn_;
    }
    bool same_prices(const Levels& other) const { return prices_ == other.prices_; }
    int drawn() const { return drawn_; }
};
// Made from another class, whose line it hands on.
struct Named : Levels<double> {
    std::string name;
    PF_SAVED_INSIDE(Named) {
        saved_members(pineforge::save::MembersOf<Levels<double>>(), self, visit);
        visit(self.name);
    }
};
// Made from another class, and nobody says what became of the count.
struct Counted : Levels<double> {
    int count = 0;
};

// The members of a strategy, some of which name others.
struct Members {
    const double* chosen = nullptr;
    double open = 0, close = 0;
    std::shared_ptr<Fill> fill;
    Fill* same = nullptr;
    const void* anything = nullptr;
    PF_SAVED_INSIDE(Members) {
        visit(self.chosen);
        visit(self.open);
        visit(self.close);
        visit(self.fill);
        visit(self.same);
        visit(self.anything);
    }
};

} // namespace saved_test

namespace pineforge::save {

PF_SAVED(saved_test::Fill, price, side, name);
PF_SAVED(saved_test::Owner, first, second, alone, self);
PF_SAVED(saved_test::Deep, held);

} // namespace pineforge::save

namespace {

using namespace saved_test;
namespace save = pineforge::save;

// Saves `value`, loads it into `other`, and saves that again.
template<class T>
bool comes_back(const T& value, T other = T()) {
    const auto bytes = bytes_of(value);
    load(bytes, other);
    return other == value && bytes_of(other) == bytes;
}

void numbers() {
    for (const double value : {0.0, -0.0, 0.1, -1e308, 5e-324, std::numeric_limits<double>::infinity()}) {
        double other = 7;
        load(bytes_of(value), other);
        expect(std::memcmp(&other, &value, sizeof value) == 0, "a number: " + std::to_string(value));
    }
    // A missing value has a payload of its own.
    const std::uint64_t bits = 0x7ff8000000001234ull;
    double missing, other = 0;
    std::memcpy(&missing, &bits, sizeof bits);
    load(bytes_of(missing), other);
    expect(std::memcmp(&other, &bits, sizeof bits) == 0, "the bits of a missing value");

    expect(bytes_of(std::int32_t{-2}) == std::string("\xfe\xff\xff\xff", 4), "the lowest byte comes first");
    expect(comes_back(std::numeric_limits<std::int64_t>::min()), "the smallest whole number");
    expect(comes_back('x') && comes_back(true) && comes_back(1.5f), "a letter, a yes, a short number");
    expect(comes_back(Side::sell), "a named value");
    bool yes = false;
    expect(refuses("\x02", yes), "a yes or no that is neither");
}

void lists() {
    const Fill fill{12.5, Side::buy, std::string("a\0b", 3)};
    expect(comes_back(fill), "a class by its line");
    expect(comes_back(std::string()) && comes_back(std::string(300, 'x')), "a text");
    expect(comes_back(std::vector<Fill>{fill, {}, fill}, {fill}), "a list of a class");
    expect(comes_back(std::vector<bool>{true, false, true}), "a list of yes and no");
    expect(comes_back(std::vector<std::vector<int>>{{1, 2}, {}, {3}}), "a list of lists");
    expect(comes_back(std::deque<int>{1, 2, 3}, {4, 5, 6, 7}), "a list that is open at both ends");
    expect(comes_back(std::array<std::string, 2>{{"one", "two"}}), "a row");
    int row[2][2] = {{1, 2}, {3, 4}}, other[2][2] = {};
    load(bytes_of(row), other);
    expect(std::memcmp(row, other, sizeof row) == 0, "a row of rows");

    pineforge::OwnedDeque<double> owned, back(3);
    owned.push_back(1);
    owned.push_front(2);
    load(bytes_of(owned), back);
    expect(back == owned, "a list with its own memory");

    std::vector<int> many;
    expect(refuses(std::string("\xff\xff\xff\xff\xff\xff\xff\x7f", 8), many), "more values than bytes");
}

void choices() {
    using Choice = std::variant<std::monostate, int, std::string>;
    expect(comes_back(Choice{}, Choice{3}) && comes_back(Choice{"text"}, Choice{3}) && comes_back(Choice{4}, Choice{3}),
           "a choice");
    Choice choice;
    expect(refuses("\x03", choice), "a choice that does not exist");
    expect(comes_back(std::optional<int>{}, std::optional<int>{5}) && comes_back(std::optional<int>{5}),
           "a value that may be missing");
    expect(comes_back(std::make_pair(1, std::string("two"))) && comes_back(std::make_tuple(1, 2.5, true)),
           "values side by side");
}

void tables() {
    expect(comes_back(std::map<std::string, int>{{"b", 2}, {"a", 1}}, {{"c", 3}}), "a table in order");
    expect(comes_back(std::set<int>{3, 1, 2}, {9}), "a set in order");
    expect(comes_back(std::unordered_map<std::string, Fill>{{"b", {}}, {"a", {1, Side::buy, "x"}}}), "a table");
    expect(comes_back(std::unordered_set<int>{3, 1, 2}, {9}), "a set");

    // Equal tables save equal bytes, whatever order they were filled in.
    std::unordered_map<int, int> up, down;
    std::unordered_map<int, int, Backwards> backwards;
    for (int key = 0; key < 100; ++key) backwards[key] = up[key] = key * key;
    for (int key = 100; key-- > 0;) down[key] = key * key;
    expect(bytes_of(up) == bytes_of(down) && bytes_of(up) == bytes_of(backwards), "a table in another order");

    std::map<int, int> twice;
    save::Writer out;
    out.count(2);
    for (int i = 0; i < 4; ++i) out.number(1);
    expect(refuses(out.bytes(), twice), "a key that comes twice");
}

void pointers() {
    std::unique_ptr<Fill> one(new Fill{1, Side::sell, "one"}), other;
    load(bytes_of(one), other);
    expect(other && *other == *one, "an object with one owner");
    load(bytes_of(std::unique_ptr<Fill>()), other);
    expect(!other, "an owner without an object");

    auto owner = std::make_shared<Owner>();
    owner->first = owner->second = std::make_shared<Fill>(Fill{2, Side::buy, "shared"});
    owner->alone = std::make_shared<const Fill>(*owner->first);
    owner->self = owner;
    std::shared_ptr<Owner> loaded;
    load(bytes_of(owner), loaded);
    expect(loaded && loaded->first && loaded->first == loaded->second, "one object with two holders");
    expect(loaded && loaded->alone && loaded->alone != loaded->first && *loaded->alone == *owner->first,
           "an equal object of its own");
    expect(loaded && loaded->self == loaded, "an object that names itself");
    expect(bytes_of(loaded) == bytes_of(owner), "the same bytes again");
    owner->self.reset();
    if (loaded) loaded->self.reset();

    // A ring gives out copies. Each is gone before the next one is made, and its
    // object could lie in the same place.
    pineforge::DynamicRingBuffer<Deep> ring(3), back(1);
    for (int i = 1; i <= 3; ++i) ring.push_front(Deep(i));
    load(bytes_of(ring), back);
    expect(back.size() == 3 && *back[0].held == 3 && *back[1].held == 2 && *back[2].held == 1,
           "objects that live only while they are saved");

    save::Writer out;
    out.number(std::uint64_t{2});
    std::shared_ptr<Fill> never;
    expect(refuses(out.bytes(), never), "a shared object that never came");
    bool refused = false;
    try {
        bytes_of(std::make_shared<Hidden>());
    } catch (const save::Refused&) {
        refused = true;
    }
    expect(refused, "a pointer that hides a class");

    // Some objects ask how many hold them, so nobody else may when a run goes on.
    const auto held = std::make_shared<Fill>();
    save::Writer writer;
    save::write(writer, held);
    const auto bytes = writer.take();
    std::shared_ptr<Fill> back_again;
    save::Reader reader(bytes);
    save::read(reader, back_again);
    reader.done();
    expect(held.use_count() == 1 && back_again.use_count() == 1, "whoever is done lets go of the objects");
}

template<class T>
bool can_be_saved(const T& value) {
    try {
        bytes_of(value);
    } catch (const save::Refused&) {
        return false;
    }
    return true;
}

void lines_inside() {
    Named named, loaded;
    named.add(1.5);
    named.add(2.5);
    named.name = "two";
    loaded.add(7);
    load(bytes_of(named), loaded);
    expect(loaded.same_prices(named) && loaded.name == "two", "a class with its line inside");
    expect(loaded.drawn() == 1, "a member that its line leaves out");
    expect(!can_be_saved(Counted()), "a class made from another one, without a line of its own");
}

void members() {
    const auto save_all = [](const saved_test::Members& all) {
        save::Writer out;
        save::write_members(out, all);
        return out.take();
    };
    saved_test::Members all, loaded;
    all.close = 4;
    all.chosen = &all.close;
    all.fill = std::make_shared<Fill>(Fill{2, Side::buy, "held"});
    all.same = all.fill.get();
    all.anything = &all.open;
    loaded.chosen = &loaded.open;
    const auto bytes = save_all(all);
    save::Reader in(bytes);
    save::read_members(in, loaded);
    in.done();
    expect(loaded.chosen == &loaded.close && loaded.close == 4, "a pointer to a member that comes later");
    expect(loaded.fill && loaded.same == loaded.fill.get() && *loaded.fill == *all.fill,
           "a pointer to an object that another one holds");
    expect(loaded.anything == &loaded.open, "a pointer that does not say its type");
    expect(save_all(loaded) == bytes, "the same bytes of all members again");

    const double elsewhere = 0;
    all.chosen = &elsewhere;
    bool refused = false;
    try {
        save_all(all);
    } catch (const save::Refused&) {
        refused = true;
    }
    expect(refused, "a pointer to something that is not saved");
}

void windows() {
    using Window = pineforge::detail::WindowValues<double>;
    const auto same = [](const Window& a, const Window& b) {
        bool equal = a.size() == b.size();
        for (std::size_t i = 0; equal && i < a.size(); ++i) equal = a.read(i) == b.read(i);
        return equal;
    };
    const auto check = [&](const Window& window, const char* what, bool in_memory = true) {
        for (const std::size_t size : {std::size_t{0}, std::size_t{5}, std::size_t{4000}}) {
            Window other(size, 9);
            for (std::size_t i = 0; i < size; i += 3) other.write(i, 8);
            load(bytes_of(window), other);
            expect(same(window, other) && bytes_of(other) == bytes_of(window), what);
            // A page that is given up answers again what it did before it was
            // written. A work file keeps its old values instead.
            if (!window.size() || !in_memory) continue;
            auto first = window;
            first.retire_page(0);
            other.retire_page(0);
            expect(same(first, other), std::string(what) + ", a page given up");
        }
    };
    check(Window(0, 1), "an empty window");
    check(Window(50, -1), "a window that nobody wrote");
    Window flat(50, -1);
    flat.write(7, 70);
    check(flat, "a window in one block");
    Window paged(5000, -1);
    paged.write(4500, 45);
    check(paged, "a window in pages");
    expect(bytes_of(paged).size() < 1024 * 8 * 2, "a page that nobody wrote takes no room");
    // Without a page of its own the window lies in a work file.
    Window filed(1200, -1, pineforge::WindowCacheCapacity{0});
    for (std::size_t i = 0; i < 1200; i += 7) filed.write(i, static_cast<double>(i));
    check(filed, "a window in a work file", false);

    pineforge::DynamicRingBuffer<double> ring(5), back(3);
    for (int i = 0; i < 8; ++i) ring.push_front(i);
    back.push_front(1);
    load(bytes_of(ring), back);
    ring.push_front(8);
    back.push_front(8);
    bool equal = back.size() == 5 && back.capacity() == 5;
    for (std::size_t i = 0; equal && i < 5; ++i) equal = back[i] == ring[i];
    expect(equal, "a ring");

    pineforge::detail::TaSamples samples, other;
    for (int i = 0; i < 20; ++i) samples.push_back(i);
    for (int i = 0; i < 6; ++i) samples.pop_front();
    other.push_back(3);
    load(bytes_of(samples), other);
    equal = other.size() == samples.size();
    for (std::size_t i = 0; equal && i < samples.size(); ++i) equal = other[i] == samples[i];
    expect(equal, "the samples of an indicator");
}

// Loaded into a history of another length with other values in it, and gone on.
template<class T, class Make>
void history(const std::string& what, Make make) {
    pineforge::Series<T> kept(4), loaded(9);
    for (int i = 0; i < 3; ++i) loaded.push(make(20 + i));
    load(bytes_of(kept), loaded);
    expect(loaded.size() == 0 && bytes_of(loaded) == bytes_of(kept), "an empty history of " + what);
    for (int i = 0; i < 6; ++i) kept.push(make(i));
    load(bytes_of(kept), loaded);
    for (int i = 6; i < 12; ++i) {
        kept.push(make(i));
        loaded.push(make(i));
        kept.update(make(i + 1));
        loaded.update(make(i + 1));
        bool equal = loaded.size() == 4;
        for (int back = 0; back <= 4; ++back) equal = equal && bytes_of(loaded[back]) == bytes_of(kept[back]);
        expect(equal && bytes_of(loaded) == bytes_of(kept), "a history of " + what);
    }
}

void histories() {
    history<double>("numbers", [](int i) { return i / 8.0; });
    history<bool>("yes and no", [](int i) { return i % 3 == 0; });
    history<int>("whole numbers", [](int i) { return -i; });
    history<std::int64_t>("times", [](int i) { return std::int64_t{1700000000000} + i; });
    history<std::string>("texts", [](int i) { return std::string(static_cast<std::size_t>(i * i), 'x'); });
}

void check_numbers() {
    const std::string bytes = "a saved state";
    for (std::size_t at = 0; at < bytes.size(); ++at) {
        for (int turn = 1; turn < 256; ++turn) {
            auto changed = bytes;
            changed[at] = static_cast<char>(changed[at] ^ turn);
            expect(save::check_number(changed) != save::check_number(bytes), "one changed byte");
        }
    }
}

} // namespace

int main() {
    numbers();
    lists();
    choices();
    tables();
    pointers();
    lines_inside();
    members();
    windows();
    histories();
    check_numbers();
    std::printf("%d failures\n", failures);
    return failures != 0;
}
