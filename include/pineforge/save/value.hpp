#pragma once
// For the engine's own use: these names can change with any version.
//
// How each kind of value is written, and how it is read back.
//
// The bytes follow from the values alone, never from where a value lies in
// memory: two runs in the same state save the same bytes.
//
// A class goes member by member, by its line (line.hpp). A class without a line
// is refused when a save meets it, so a run that never saves compiles and runs
// as before.
#include <pineforge/owned_storage.hpp>
#include <pineforge/save/line.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace pineforge::save {

// The state can't be saved, or the saved bytes can't be loaded. The text is the
// reason, in words for the user.
class Refused : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// The unsigned number with as many bytes.
template<class Number>
using Bits = std::conditional_t<sizeof(Number) == 1, std::uint8_t,
             std::conditional_t<sizeof(Number) == 2, std::uint16_t,
             std::conditional_t<sizeof(Number) == 4, std::uint32_t, std::uint64_t>>>;

// Tells two types apart by an address of their own.
template<class T>
inline constexpr char type_mark = 0;

// Takes the bytes of a writer a block at a time, so that they need not all lie in
// memory at once. Gives back why a block could not be taken, or nothing: whoever takes
// them can be another program with a copy of this library of its own, and no exception
// goes from one copy into the other.
class Blocks {
public:
    static constexpr std::size_t size = 64 * 1024;
    virtual std::string take(std::string_view block) = 0;

protected:
    ~Blocks() = default;
};

class Writer {
    static constexpr std::size_t kNever = std::numeric_limits<std::size_t>::max();
    std::string bytes_;       // those that no block has taken
    std::size_t gone_ = 0;    // how many have gone
    Blocks* blocks_ = nullptr;
    std::size_t block_ = 0;
    std::size_t full_ = kNever; // with so many the next block goes
    std::size_t holds_ = 0;
    std::map<std::pair<const void*, const void*>, std::uint64_t> shared_;
    std::vector<std::shared_ptr<const void>> kept_;

    void add(const char* from, std::size_t count);
    void let_go();

    // Bit by bit, the lowest byte first on every machine.
    template<class Number>
    static std::array<char, sizeof(Number)> bytes_of(Number value) {
        static_assert(std::is_arithmetic_v<Number> && sizeof(Number) == sizeof(Bits<Number>));
        Bits<Number> bits;
        std::memcpy(&bits, &value, sizeof bits);
        std::array<char, sizeof(Number)> out;
        for (std::size_t i = 0; i < sizeof bits; ++i)
            out[i] = static_cast<char>(static_cast<unsigned char>(bits >> (8 * i)));
        return out;
    }

public:
    Writer() = default;
    explicit Writer(Blocks& blocks, std::size_t block = Blocks::size);

    // As long as this lives no block goes, so what was written since can be looked at
    // and taken back.
    class Hold {
        Writer& out_;

    public:
        explicit Hold(Writer& out) noexcept : out_(out) {
            ++out_.holds_;
            out_.full_ = kNever;
        }
        ~Hold() {
            if (!--out_.holds_ && out_.blocks_) out_.full_ = out_.block_;
        }
        Hold(const Hold&) = delete;
        Hold& operator=(const Hold&) = delete;
    };

    template<class Number>
    void number(Number value) {
        const auto out = bytes_of(value);
        add(out.data(), out.size());
    }
    void count(std::size_t count) { number(static_cast<std::uint64_t>(count)); }
    void text(std::string_view text) {
        count(text.size());
        add(text.data(), text.size());
    }
    // Bytes as they are, without how many.
    void append(std::string_view bytes) { add(bytes.data(), bytes.size()); }
    // The number of an object that several pointers may hold, from 1 on, and
    // whether this is the first of them. The object is kept until the writer is
    // gone. Else a value that is copied out only to be written could free its
    // object, and the next one could lie in the same place and pass for it.
    std::pair<std::uint64_t, bool> shared(std::shared_ptr<const void> object, const void* type);
    // The number of an object that has one by now, else 0. Without a type any
    // object in this place will do.
    std::uint64_t number_of(const void* object, const void* type) const;
    std::size_t size() const noexcept { return gone_ + bytes_.size(); }
    // Takes back what was written after the first `size` bytes, under a hold.
    void cut(std::size_t size) { bytes_.resize(size - gone_); }
    // What was written after the first `size` bytes, under a hold.
    std::string_view since(std::size_t size) const { return std::string_view(bytes_).substr(size - gone_); }
    const std::string& bytes() const noexcept { return bytes_; }
    // The bytes that no block has taken, fewer than a block. The writer counts anew
    // behind them, and the shared objects stay known.
    std::string take_rest();
    // The bytes. Lets go of the objects: some ask how many hold them.
    std::string take() noexcept;
};

// Gives a reader its bytes a block at a time. A block stays until the next one is
// asked for. Gives back why there is none, or nothing.
class BlockSource {
public:
    virtual std::string next_block(std::string_view& block) = 0;

protected:
    ~BlockSource() = default;
};

class Reader {
    struct Shared {
        std::shared_ptr<void> object;
        const void* type;
    };
    std::string_view bytes_;           // those that lie ready
    BlockSource* source_ = nullptr;
    std::size_t behind_ = 0;           // how many the source still has
    std::string joined_;               // a value that lies in more than one block
    std::vector<Shared> shared_;

    void next_block();
    void fetch(std::size_t count);
    // Good until the next value is read.
    std::string_view next(std::size_t count) {
        if (count > bytes_.size()) fetch(count);
        const auto found = bytes_.substr(0, count);
        bytes_.remove_prefix(count);
        return found;
    }

public:
    // The bytes stay with the caller for as long as they are read.
    explicit Reader(std::string_view bytes) noexcept;
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;

    template<class Number>
    Number number() {
        static_assert(std::is_arithmetic_v<Number> && sizeof(Number) == sizeof(Bits<Number>));
        const auto in = next(sizeof(Number));
        Bits<Number> bits = 0;
        for (std::size_t i = 0; i < sizeof bits; ++i)
            bits = static_cast<Bits<Number>>(
                bits | static_cast<Bits<Number>>(
                           static_cast<Bits<Number>>(static_cast<unsigned char>(in[i])) << (8 * i)));
        if constexpr (std::is_same_v<Number, bool>) {
            if (bits > 1) throw Refused("the saved state holds a yes or no that is neither");
            return bits != 0;
        } else {
            Number value;
            std::memcpy(&value, &bits, sizeof bits);
            return value;
        }
    }
    // How many values follow. Each takes a byte at least, so a number that can't
    // be true is refused before any memory is asked for.
    std::size_t count();
    // A view that is good until the next value is read.
    std::string_view text() { return next(count()); }
    // Whether the shared object of this number is the next one to come.
    bool is_new(std::uint64_t number) const noexcept { return number == shared_.size() + 1; }
    void share(std::shared_ptr<void> object, const void* type);
    // The object of a number from 1 on. Without a type any object will do.
    const std::shared_ptr<void>& shared(std::uint64_t number, const void* type) const;
    std::size_t left() const noexcept { return bytes_.size() + behind_; }
    // Whoever reads a whole state asks this at its end, before the run goes on.
    // Lets go of the objects: some ask how many hold them.
    void done();
    // Goes on in other bytes: these, or as many as the source will give. The shared
    // objects that came so far stay known.
    void go_on(std::string_view bytes) noexcept {
        bytes_ = bytes;
        behind_ = 0;
    }
    void go_on(BlockSource& source, std::size_t bytes) noexcept {
        source_ = &source;
        bytes_ = {};
        behind_ = bytes;
    }
};

template<class T, class = void>
struct Kind;

template<class T>
void write(Writer& out, const T& value) { Kind<T>::write(out, value); }
// Reads over what `value` holds. Should it throw, the value is half read and of no use.
template<class T>
void read(Reader& in, T& value) { Kind<T>::read(in, value); }

// The name of a type, for a reason that a user reads.
template<class T>
std::string type_name() {
    const std::string_view text = __PRETTY_FUNCTION__;
    const auto from = text.find("T = ");
    if (from == std::string_view::npos) return std::string(text);
    return std::string(text.substr(from + 4, text.find_first_of(";]", from) - from - 4));
}

// Refuses a type that can't be saved, which the compiler knows already. A run meets it only
// once it holds such an object, so scripts/check_saved_members.py --library looks for the
// name of this function in the library, and finds every such type there.
template<class T>
[[noreturn, gnu::noinline]] void refuse_type(const char* before, const char* after = "") {
    throw Refused(before + type_name<T>() + after);
}

// An object to read into. It is read over whole, so the numbers here mean nothing.
template<class T>
T blank() {
    if constexpr (std::is_default_constructible_v<T>) return T();
    else if constexpr (std::is_constructible_v<T, int>) return T(1);
    else if constexpr (std::is_constructible_v<T, int, int>) return T(1, 1);
    else if constexpr (std::is_constructible_v<T, int, int, int>) return T(1, 1, 1);
    else refuse_type<T>("the saved state holds a ", " that can't be built");
}
// A pointer to a base class does not say which class its object is.
template<class T>
void refuse_hidden_class() {
    if constexpr (std::is_polymorphic_v<T>) refuse_type<T>("the state holds a ", " that can be another class");
}

// Member by member, by the line of the class.
template<class T>
void write_by_line(Writer& out, const T& value) {
    each_member(value, [&out](const auto& member) { save::write(out, member); });
}
template<class T>
void read_by_line(Reader& in, T& value) {
    each_member(value, [&in](auto& member) { save::read(in, member); });
}

// Numbers, enums, and classes by their line. An empty class takes one byte, so
// that every value takes at least one.
template<class T, class>
struct Kind {
    static void write(Writer& out, const T& value) {
        if constexpr (std::is_arithmetic_v<T>) {
            out.number(value);
        } else if constexpr (std::is_enum_v<T>) {
            out.number(static_cast<std::underlying_type_t<T>>(value));
        } else if constexpr (has_line<T>) {
            write_by_line(out, value);
        } else if constexpr (std::is_empty_v<T>) {
            out.number(std::uint8_t{0});
        } else {
            refuse_type<T>("no line names the members of ");
        }
    }
    static void read(Reader& in, T& value) {
        if constexpr (std::is_arithmetic_v<T>) {
            value = in.template number<T>();
        } else if constexpr (std::is_enum_v<T>) {
            value = static_cast<T>(in.template number<std::underlying_type_t<T>>());
        } else if constexpr (has_line<T>) {
            read_by_line(in, value);
        } else if constexpr (std::is_empty_v<T>) {
            if (in.template number<std::uint8_t>() != 0)
                throw Refused("the saved state holds something where nothing belongs");
        } else {
            refuse_type<T>("no line names the members of ");
        }
    }
};

template<>
struct Kind<std::string> {
    static void write(Writer& out, const std::string& text) { out.text(text); }
    static void read(Reader& in, std::string& text) { text = std::string(in.text()); }
};

// Lists: how many, then one after the other.
template<class List>
struct ListKind {
    using T = typename List::value_type;
    static void write(Writer& out, const List& list) {
        out.count(list.size());
        for (const auto& one : list) save::write(out, one);
    }
    static void read(Reader& in, List& list) {
        const std::size_t count = in.count();
        list.clear();
        for (std::size_t i = 0; i < count; ++i) {
            T one = blank<T>();
            save::read(in, one);
            list.push_back(std::move(one));
        }
    }
};
template<class T, class A>
struct Kind<std::vector<T, A>> : ListKind<std::vector<T, A>> {};
template<class T, class A>
struct Kind<std::deque<T, A>> : ListKind<std::deque<T, A>> {};
template<class T>
struct Kind<OwnedDeque<T>> : ListKind<OwnedDeque<T>> {};

// So many as the type says, one after the other.
template<class Row>
struct RowKind {
    static void write(Writer& out, const Row& row) {
        for (const auto& one : row) save::write(out, one);
    }
    static void read(Reader& in, Row& row) {
        for (auto& one : row) save::read(in, one);
    }
};
template<class T, std::size_t N>
struct Kind<std::array<T, N>> : RowKind<std::array<T, N>> {};
template<class T, std::size_t N>
struct Kind<T[N]> : RowKind<T[N]> {};

template<class A, class B>
struct Kind<std::pair<A, B>> {
    static void write(Writer& out, const std::pair<A, B>& value) {
        save::write(out, value.first);
        save::write(out, value.second);
    }
    static void read(Reader& in, std::pair<A, B>& value) {
        save::read(in, value.first);
        save::read(in, value.second);
    }
};
template<class... T>
struct Kind<std::tuple<T...>> {
    static void write(Writer& out, const std::tuple<T...>& value) {
        std::apply([&out](const auto&... one) { (save::write(out, one), ...); }, value);
    }
    static void read(Reader& in, std::tuple<T...>& value) {
        std::apply([&in](auto&... one) { (save::read(in, one), ...); }, value);
    }
};

template<class T>
struct Kind<std::optional<T>> {
    static void write(Writer& out, const std::optional<T>& value) {
        out.number(value.has_value());
        if (value) save::write(out, *value);
    }
    static void read(Reader& in, std::optional<T>& value) {
        if (!in.number<bool>()) {
            value.reset();
            return;
        }
        if (!value) value.emplace(blank<T>());
        save::read(in, *value);
    }
};

// A choice: which of the types, then its value.
template<class... T>
struct Kind<std::variant<T...>> {
    static void write(Writer& out, const std::variant<T...>& value) {
        if (value.valueless_by_exception())
            throw Refused("a choice of the state lost its value in an earlier failure");
        out.number(static_cast<std::uint8_t>(value.index()));
        std::visit([&out](const auto& one) { save::write(out, one); }, value);
    }
    static void read(Reader& in, std::variant<T...>& value) {
        static_assert(sizeof...(T) < 256);
        const std::size_t index = in.number<std::uint8_t>();
        if (index >= sizeof...(T)) throw Refused("the saved state holds a choice that does not exist");
        if (index != value.index()) choose(value, index, std::index_sequence_for<T...>{});
        std::visit([&in](auto& one) { save::read(in, one); }, value);
    }

private:
    template<std::size_t... I>
    static void choose(std::variant<T...>& value, std::size_t index, std::index_sequence<I...>) {
        ((index == I ? void(value.template emplace<I>(blank<T>())) : void()), ...);
    }
};

template<class T>
struct Kind<std::unique_ptr<T>> {
    static void write(Writer& out, const std::unique_ptr<T>& value) {
        refuse_hidden_class<T>();
        out.number(value != nullptr);
        if (value) save::write(out, *value);
    }
    static void read(Reader& in, std::unique_ptr<T>& value) {
        refuse_hidden_class<T>();
        if (!in.number<bool>()) {
            value.reset();
            return;
        }
        if (!value) value.reset(new T(blank<T>()));
        save::read(in, *value);
    }
};

// An object that several pointers hold is written once, behind the first of
// them. The others name its number, so that they share one object again.
template<class T>
struct Kind<std::shared_ptr<T>> {
    using Object = std::remove_const_t<T>;
    static void write(Writer& out, const std::shared_ptr<T>& value) {
        refuse_hidden_class<Object>();
        if (!value) {
            out.number(std::uint64_t{0});
            return;
        }
        const auto [number, first] = out.shared(value, &type_mark<Object>);
        out.number(number);
        if (first) save::write(out, static_cast<const Object&>(*value));
    }
    static void read(Reader& in, std::shared_ptr<T>& value) {
        refuse_hidden_class<Object>();
        const auto number = in.number<std::uint64_t>();
        if (!number) {
            value.reset();
        } else if (in.is_new(number)) {
            const std::shared_ptr<Object> object(new Object(blank<Object>()));
            in.share(object, &type_mark<Object>);
            save::read(in, *object);
            value = object;
        } else {
            value = std::static_pointer_cast<Object>(in.shared(number, &type_mark<Object>));
        }
    }
};

// A pointer that owns nothing names an object that has its number by then: a
// variable, or an object that a shared pointer ahead of it holds.
template<class T>
struct Kind<T*, std::enable_if_t<!std::is_function_v<T>>> {
    static constexpr const void* type = std::is_void_v<T> ? nullptr : &type_mark<std::remove_const_t<T>>;
    static void write(Writer& out, T* value) {
        const auto number = value ? out.number_of(value, type) : 0;
        if (value && !number)
            throw Refused("the state points at a " + type_name<T>() + " that is not saved ahead of it");
        out.number(number);
    }
    static void read(Reader& in, T*& value) {
        const auto number = in.number<std::uint64_t>();
        value = number ? static_cast<T*>(in.shared(number, type).get()) : nullptr;
    }
};

// Gives a variable its number, so that pointers can name it.
template<class T>
void give_number(Writer& out, const T& variable) {
    out.shared({std::shared_ptr<const void>(), &variable}, &type_mark<T>);
}
template<class T>
void give_number(Reader& in, T& variable) {
    in.share({std::shared_ptr<void>(), &variable}, &type_mark<T>);
}

// A handle names an object that other handles can name, too, and a change by one
// is seen by all. The first handle that is written brings its object along, the
// others give its number. The line of a handle names its pointer to the object.
template<class Handle>
struct HandleKind {
    // Says which object the handle names. True when the object has to follow.
    static bool write_name(Writer& out, const Handle& handle) {
        if constexpr (has_line<Handle>) {
            std::shared_ptr<const void> object;
            each_member(handle, [&object](const auto& pointer) { object = pointer; });
            if (!object) {
                out.number(std::uint64_t{0});
                return false;
            }
            const auto [number, first] = out.shared(std::move(object), &type_mark<Handle>);
            out.number(number);
            return first;
        } else {
            refuse_type<Handle>("no line names the members of ");
        }
    }
    // Lets the handle name its object. False when the object follows: the caller
    // builds it, calls `share` and reads what is in it.
    static bool read_name(Reader& in, Handle& handle) {
        const auto number = in.number<std::uint64_t>();
        if (number && in.is_new(number)) return false;
        if (number) handle = *std::static_pointer_cast<const Handle>(in.shared(number, &type_mark<Handle>));
        else handle = Handle();
        return true;
    }
    static void share(Reader& in, const Handle& handle) {
        in.share(std::make_shared<Handle>(handle), &type_mark<Handle>);
    }
};

// Tables: how many rows, then the rows. One that keeps no order of its own is
// written in the order of its keys.
template<class Table, bool Ordered>
struct TableKind {
    using Key = typename Table::key_type;
    static constexpr bool has_values = !std::is_same_v<Key, typename Table::value_type>;
    static const Key& key(const typename Table::value_type& row) {
        if constexpr (has_values) return row.first;
        else return row;
    }
    static void write(Writer& out, const Table& table) {
        std::vector<const typename Table::value_type*> rows;
        rows.reserve(table.size());
        for (const auto& row : table) rows.push_back(&row);
        if constexpr (!Ordered)
            std::sort(rows.begin(), rows.end(),
                      [](const auto* a, const auto* b) { return key(*a) < key(*b); });
        out.count(rows.size());
        for (const auto* row : rows) {
            save::write(out, key(*row));
            if constexpr (has_values) save::write(out, row->second);
        }
    }
    static void read(Reader& in, Table& table) {
        const std::size_t count = in.count();
        table.clear();
        for (std::size_t i = 0; i < count; ++i) {
            Key one = blank<Key>();
            save::read(in, one);
            if constexpr (has_values) {
                using Value = typename Table::mapped_type;
                Value value = blank<Value>();
                save::read(in, value);
                table.emplace(std::move(one), std::move(value));
            } else {
                table.insert(std::move(one));
            }
        }
        if (table.size() != count) throw Refused("the saved state holds a key of a table twice");
    }
};
template<class K, class V, class C, class A>
struct Kind<std::map<K, V, C, A>> : TableKind<std::map<K, V, C, A>, true> {};
template<class K, class C, class A>
struct Kind<std::set<K, C, A>> : TableKind<std::set<K, C, A>, true> {};
template<class K, class V, class H, class E, class A>
struct Kind<std::unordered_map<K, V, H, E, A>> : TableKind<std::unordered_map<K, V, H, E, A>, false> {};
template<class K, class H, class E, class A>
struct Kind<std::unordered_set<K, H, E, A>> : TableKind<std::unordered_set<K, H, E, A>, false> {};
template<class K, class V>
struct Kind<OwnedUnorderedMap<K, V>> : TableKind<OwnedUnorderedMap<K, V>, false> {};

// The check number of some bytes, eight at a time. One changed byte always changes it,
// and so does another number to begin with.
inline std::uint64_t check_number(std::string_view bytes, std::uint64_t begin = 0) noexcept {
    std::uint64_t value = 14695981039346656037ull;
    const auto take = [&value](std::uint64_t word) {
        value = (value ^ word) * 1099511628211ull;
        value ^= value >> 32;
    };
    const auto word = [&bytes](std::size_t at, std::size_t count) {
        std::uint64_t found = 0;
        for (std::size_t i = 0; i < count; ++i)
            found |= std::uint64_t{static_cast<unsigned char>(bytes[at + i])} << (8 * i);
        return found;
    };
    take(begin);
    take(bytes.size());
    std::size_t at = 0;
    for (; bytes.size() - at >= 8; at += 8) take(word(at, 8));
    take(word(at, bytes.size() - at));
    return value;
}

} // namespace pineforge::save

// A type whose line stands in a source file of the library. A strategy with a member of
// it calls the library, and compiles neither the line nor all that it leads to.
#define PF_SAVED_APART(Type) \
    template<> \
    struct Kind<Type> { \
        static void write(Writer& out, const Type& value); \
        static void read(Reader& in, Type& value); \
    }
// In that source file, behind the line.
#define PF_SAVED_HERE(Type) \
    void Kind<Type>::write(Writer& out, const Type& value) { write_by_line(out, value); } \
    void Kind<Type>::read(Reader& in, Type& value) { read_by_line(in, value); } \
    static_assert(has_line<Type>, "the line of this type stands above")
