#pragma once

#include <pineforge/run_failure.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace pineforge {

// Specialize before the first use of T in a collection. The encoded record
// must stand alone: never persist an address or an owning C++ object image.
// write(const T&, Output&) calls out.write(data, byte_count) as often as
// needed. read(Input&) returns T and consumes exactly in.remaining() bytes
// via in.read(destination, byte_count). Neither stream may escape the call.
template<class T>
struct ElementSerialization {
    static constexpr bool enabled = false;
};

namespace detail {
class ObjectHandle;

template<class T>
constexpr auto reference_element(int) -> std::is_same<
    typename ElementSerialization<T>::object_handle, ObjectHandle>;
template<class T> constexpr std::false_type reference_element(...);
template<class T>
inline constexpr bool uses_object_handle =
    ElementSerialization<T>::enabled && decltype(reference_element<T>(0))::value;

// For a host aggregate with reference fields, set contains_handles = true.
// Plain byte codecs do not need a graph or a run scope.
template<class T>
constexpr auto needs_edges(int) -> std::bool_constant<ElementSerialization<T>::contains_handles>;
template<class T> constexpr std::false_type needs_edges(...);
template<class T>
inline constexpr bool needs_element_graph =
    uses_object_handle<T> || decltype(needs_edges<T>(0))::value;
} // namespace detail

template<>
struct ElementSerialization<std::string> {
    static constexpr bool enabled = true;
    template<class Output>
    static void write(const std::string& text, Output& out) {
        out.write(text.data(), text.size());
    }
    template<class Input>
    static std::string read(Input& in) {
        if (in.remaining() > std::string{}.max_size())
            throw coded<std::length_error>(RunFailureCode::scratch_capacity_exceeded,
                {{"resource", "layout"}}, "string record size is not representable");
        std::string text(static_cast<std::size_t>(in.remaining()), '\0');
        in.read(text.data(), text.size());
        return text;
    }
};

// Numeric vectors are one contiguous transfer. Nested collections and
// records use the same framed fields as a host's element specialization.
template<class T>
struct ElementSerialization<std::vector<T>> {
    static constexpr bool enabled = std::is_arithmetic_v<T> || std::is_enum_v<T>
        || ElementSerialization<T>::enabled;
    static constexpr bool contains_handles = enabled && detail::needs_element_graph<T>;
    template<class Output>
    static void write(const std::vector<T>& values, Output& out) {
        const std::uint64_t count = values.size();
        out.write(&count, sizeof(count));
        if constexpr (std::is_same_v<T, bool>) {
            for (bool bit : values) out.write(&bit, sizeof(bit));
        } else if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>) {
            out.write(values.data(), values.size() * sizeof(T));
        } else {
            for (const auto& value : values) out.element(value);
        }
    }
    template<class Input>
    static std::vector<T> read(Input& in) {
        std::uint64_t count;
        in.read(&count, sizeof(count));
        std::vector<T> result;
        if (count > result.max_size())
            throw coded<std::length_error>(RunFailureCode::scratch_capacity_exceeded,
                {{"resource", "layout"}}, "vector record size is not representable");
        if constexpr (std::is_same_v<T, bool>) {
            result.reserve(count);
            for (std::uint64_t i = 0; i < count; ++i) {
                bool bit;
                in.read(&bit, sizeof(bit));
                result.push_back(bit);
            }
        } else if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>) {
            result.resize(count);
            in.read(result.data(), result.size() * sizeof(T));
        } else {
            result.reserve(count);
            for (std::uint64_t i = 0; i < count; ++i)
                result.push_back(in.template element<T>());
        }
        return result;
    }
};

namespace detail {

// A child field uses the parent's stream. Backpatch its byte length rather
// than evaluating a host encoder twice or materializing a nested buffer.
template<class Transfer, class Bind>
class ElementOutput {
    Transfer& transfer_;
    Bind& bind_;
    std::uint64_t size_ = 0;
public:
    ElementOutput(Transfer& transfer, Bind& bind) : transfer_(transfer), bind_(bind) {}
    void write(const void* bytes, std::size_t count) {
        if (!count) return;
        if (count > std::numeric_limits<std::uint64_t>::max() - size_)
            throw coded<std::length_error>(RunFailureCode::scratch_capacity_exceeded,
                {{"resource", "layout"}}, "encoded element size is not representable");
        transfer_(size_, bytes, count);
        size_ += count;
    }
    template<class T>
    void element(const T& value) {
        const auto start = size_;
        std::uint64_t n = 0;
        write(&n, sizeof(n));
        if constexpr (uses_object_handle<T>) {
            const std::uint64_t edge = bind_(ElementSerialization<T>::handle(value));
            write(&edge, sizeof(edge));
        } else if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>)
            write(&value, sizeof(value));
        else
            ElementSerialization<T>::write(value, *this);
        n = size_ - start - sizeof(n);
        transfer_(start, &n, sizeof(n));
    }
    std::uint64_t size() const noexcept { return size_; }
};

template<class Transfer, class Lookup>
class ElementInput {
    Transfer& transfer_;
    Lookup& lookup_;
    std::uint64_t size_;
    std::uint64_t position_ = 0;
public:
    ElementInput(Transfer& transfer, Lookup& lookup, std::uint64_t size)
        : transfer_(transfer), lookup_(lookup), size_(size) {}
    std::uint64_t remaining() const noexcept { return size_ - position_; }
    void read(void* bytes, std::size_t count) {
        if (!count) return;
        if (count > remaining())
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                          "element decoder read past record end");
        transfer_(position_, bytes, count);
        position_ += count;
    }
    template<class T>
    T element() {
        std::uint64_t n;
        read(&n, sizeof(n));
        if (n > remaining())
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                          "nested element exceeds record");
        const auto parent_end = size_;
        size_ = position_ + n;
        auto result = [&]() -> T {
            if constexpr (uses_object_handle<T>) {
                std::uint64_t edge;
                read(&edge, sizeof(edge));
                return ElementSerialization<T>::from_handle(lookup_(edge));
            } else if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>) {
                T value;
                read(&value, sizeof(value));
                return value;
            } else {
                return ElementSerialization<T>::read(*this);
            }
        }();
        if (remaining())
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                          "nested element decoder left unread bytes");
        size_ = parent_end;
        return result;
    }
};

template<class T, class Transfer, class Bind = std::nullptr_t>
std::uint64_t write_element(const T& value, Transfer transfer, Bind bind = nullptr) {
    ElementOutput<Transfer, Bind> output(transfer, bind);
    ElementSerialization<T>::write(value, output);
    return output.size();
}

template<class T, class Transfer, class Lookup = std::nullptr_t>
T read_element(std::uint64_t size, Transfer transfer, Lookup lookup = nullptr) {
    // One page for the entire outer record, shared by all nested decoders.
    // Long contiguous fields go straight into the owning result.
    std::array<std::byte, 4096> block;
    std::uint64_t start = 0;
    std::size_t used = 0;
    auto range = [&](std::uint64_t pos, void* bytes, std::size_t n) {
        auto* target = static_cast<std::byte*>(bytes);
        while (n) {
            if (pos < start || pos - start >= used) {
                if (n >= block.size()) {
                    transfer(pos, target, n);
                    return;
                }
                start = pos;
                used = static_cast<std::size_t>(std::min<std::uint64_t>(block.size(), size - pos));
                transfer(start, block.data(), used);
            }
            const auto offset = static_cast<std::size_t>(pos - start);
            const auto take = std::min(n, used - offset);
            std::memcpy(target, block.data() + offset, take);
            pos += take;
            target += take;
            n -= take;
        }
    };
    ElementInput<decltype(range), Lookup> input(range, lookup, size);
    auto value = ElementSerialization<T>::read(input);
    if (input.remaining())
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "element decoder left unread bytes");
    return value;
}

} // namespace detail
} // namespace pineforge
