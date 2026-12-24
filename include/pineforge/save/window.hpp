#pragma once
// For the engine's own use: these names can change with any version.
//
// The stores in which indicators and series keep their values.
//
// Whether a store lies in one block, in pages or in a work file follows from the
// memory of the run. That is never saved: a store that is loaded lies where the
// run that loads it has room.
#include <pineforge/detail/ta_sample_storage.hpp>
#include <pineforge/save/value.hpp>
#include <pineforge/series.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>

namespace pineforge::save {
struct Unwritten {};
} // namespace pineforge::save

namespace pineforge::detail {

// The slots of an indicator are friends of a window. These slots hold nothing;
// they only tell what the window answers for a place that was never written.
template<>
class TaSlots<save::Unwritten> {
public:
    template<class T>
    static const T& of(const WindowValues<T, false>& window) noexcept { return window.initial_; }
};

} // namespace pineforge::detail

namespace pineforge::save {

// All places of a window, page by page. A page in which nothing was written
// takes one byte, and no memory once it is loaded.
template<class T>
struct Kind<detail::WindowValues<T, false>> {
    using Window = detail::WindowValues<T, false>;
    static_assert(std::is_trivially_copyable_v<T>, "a list of texts or lists is saved by its values");
    static void write(Writer& out, const Window& window) {
        const T unwritten = detail::TaSlots<Unwritten>::of(window);
        Writer known;
        save::write(known, unwritten);
        out.count(window.size());
        save::write(out, unwritten);
        for (std::size_t start = 0; start < window.size(); start += Window::kChunk) {
            const std::size_t end = std::min(window.size(), start + Window::kChunk);
            const Writer::Hold hold(out);
            const std::size_t page = out.size();
            out.number(true);
            bool written = false;
            for (std::size_t i = start; i < end; ++i) {
                const T one = window.read(i);
                const std::size_t before = out.size();
                save::write(out, one);
                written = written || out.since(before) != known.bytes();
            }
            if (written) continue;
            out.cut(page);
            out.number(false);
        }
    }
    static void read(Reader& in, Window& window) {
        const auto size = in.number<std::uint64_t>();
        T unwritten{};
        save::read(in, unwritten);
        if (size / Window::kChunk > in.left())
            throw Refused("the saved state names a longer window than it holds");
        window.reset(static_cast<std::size_t>(size), unwritten);
        for (std::size_t start = 0; start < window.size(); start += Window::kChunk) {
            if (!in.number<bool>()) continue;
            const std::size_t end = std::min(window.size(), start + Window::kChunk);
            for (std::size_t i = start; i < end; ++i) {
                T one{};
                save::read(in, one);
                window.write(i, one);
            }
        }
    }
};

// All slots of an indicator, also those that hold no value now.
template<class T>
struct Kind<detail::TaSlots<T>> {
    static void write(Writer& out, const detail::TaSlots<T>& slots) {
        const std::size_t count = slots.size();
        out.count(count);
        for (std::size_t i = 0; i < count; ++i) {
            const T one = slots[i];
            save::write(out, one);
        }
    }
    static void read(Reader& in, detail::TaSlots<T>& slots) {
        const std::size_t count = in.count();
        slots.reset(count);
        for (std::size_t i = 0; i < count; ++i) {
            T one{};
            save::read(in, one);
            slots.write(i, one);
        }
    }
};

// The values of a ring, the oldest first. The slot in which the ring begins
// tells nobody anything, so it is not saved.
template<class T>
struct Kind<DynamicRingBuffer<T>> {
    static void write(Writer& out, const DynamicRingBuffer<T>& ring) {
        out.number(static_cast<std::uint64_t>(ring.capacity()));
        out.count(ring.size());
        for (std::size_t back = ring.size(); back-- > 0;) {
            const T one = ring[back];
            save::write(out, one);
        }
    }
    static void read(Reader& in, DynamicRingBuffer<T>& ring) {
        const auto capacity = in.number<std::uint64_t>();
        const std::size_t count = in.count();
        if (count > capacity) throw Refused("the saved state holds a ring with more values than places");
        ring.clear();
        ring.resize(static_cast<std::size_t>(capacity));
        for (std::size_t i = 0; i < count; ++i) {
            T one = blank<T>();
            save::read(in, one);
            ring.push_front(std::move(one));
        }
    }
};

// The lines of these classes stand in src/save_ta_lines.hpp.
//
// A script that keeps the history of a type of its own adds the line for it.
PF_SAVED_APART(Series<double>);
PF_SAVED_APART(Series<bool>);
PF_SAVED_APART(Series<int>);
PF_SAVED_APART(Series<std::int64_t>);
PF_SAVED_APART(Series<std::string>);

} // namespace pineforge::save
