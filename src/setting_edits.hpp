#pragma once

// A setting that arrives while a run owns the settings is kept and installed when
// the run is over. Only the engine's own sources write settings this way, so this
// stands here and not in a header that every strategy compiles.

#include <pineforge/engine.hpp>
#include <pineforge/detail/disk_id_table.hpp>
#include <pineforge/detail/scratch_sequence.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace pineforge {
inline namespace engine_script_run_v23 {

// The host can publish accepted writes on exit and use them at the next
// start. Fold the arguments that will be installed, never a callback address.
struct SettingTarget {
    const char* name;
    // A write can cover several independent fields. Zero denotes an append.
    std::uint64_t fields;
    SettingTarget(const char* name, std::uint64_t fields = 1) : name(name), fields(fields) {}
};

class SettingEdits {
    using Sink = BrokerStateHashSink;
    struct Edit {
        std::string_view name;
        std::string key;
        std::uint64_t fields, position;
        std::function<void(Sink*)> apply;
    };
    std::vector<Edit> edits_;
    // So many wait there. New keys behind them go to the stream.
    static constexpr std::size_t kListed = CacheDefaults::default_order_bytes / sizeof(Edit);
    std::uint64_t position_ = 0;
    bool full_ = false;

    // Append-only inputs and keys outside the small working set share one
    // ordered stream. Each setting has one decoder, never one per row.
    struct Row {
        std::uint64_t position;
        std::size_t decoder, offset;
    };
    struct Stream {
        detail::ScratchSequence<Row> rows;
        detail::ScratchSequence<char> bytes;
        detail::DiskIdTable<std::size_t> latest;
        struct Decoder {
            std::string_view name;
            std::function<void(Sink*, const Stream&, std::size_t)> read;
        };
        std::vector<Decoder> decoders;
        std::size_t active = 0, inputs = 0, cleared = 0;

        Stream(const std::string& directory, ScratchIoPolicy io) : rows(io), bytes(io) {
            rows.set_directory(directory);
            bytes.set_directory(directory);
            latest.set_directory(directory);
        }

        template<class T>
        void store(const T& value) {
            if constexpr (std::is_same_v<T, std::string>) {
                store(value.size());
                for (char ch : value) bytes.push_back(ch);
            } else {
                static_assert(std::is_trivially_copyable_v<T>);
                const auto* p = reinterpret_cast<const char*>(&value);
                for (std::size_t i = 0; i < sizeof(T); ++i) bytes.push_back(p[i]);
            }
        }
        template<class T>
        T load(std::size_t& offset) const {
            T value{};
            if constexpr (std::is_same_v<T, std::string>) {
                value.resize(load<std::size_t>(offset));
                for (auto& ch : value) ch = bytes[offset++];
            } else {
                auto* p = reinterpret_cast<char*>(&value);
                for (std::size_t i = 0; i < sizeof(T); ++i) p[i] = bytes[offset++];
            }
            return value;
        }
    };
    std::unique_ptr<Stream> stream_;

public:
    std::size_t size() const noexcept {
        return edits_.size() + (stream_ ? stream_->active : 0);
    }
    bool empty() const noexcept { return !size(); }
    // What the list takes at most: under three places for each setting, as a full list doubles beside its old block,
    // and a block for the call that installs it, with the setting's name, its host, a key and a text.
    static constexpr std::size_t list_bytes() noexcept {
        return kListed * (3 * sizeof(Edit) + 2 * sizeof(void*) + 2 * sizeof(std::string));
    }
    // What the ordered stream holds in memory: a window of its rows and one of their values.
    static constexpr std::size_t stream_bytes() noexcept { return sizeof(Stream); }

    // The digest and the installer must see exactly the same surviving writes.
    class Cursor {
        const SettingEdits& owner_;
        std::size_t fixed_ = 0, index_ = 0;
        Row row_{};
        void advance() {
            const auto* stream = owner_.stream_.get();
            while (stream && index_ < stream->rows.size()) {
                row_ = stream->rows[index_++];
                if (!row_.position) continue;
                if (index_ <= stream->cleared && stream->decoders[row_.decoder].name == "set_input")
                    continue;
                return;
            }
            row_.position = 0;
        }
        bool resident() const {
            return fixed_ < owner_.edits_.size()
                && (!row_.position || owner_.edits_[fixed_].position < row_.position);
        }
    public:
        explicit Cursor(const SettingEdits& owner) : owner_(owner) { advance(); }
        bool operator!=(std::nullptr_t) const {
            return row_.position || fixed_ < owner_.edits_.size();
        }
        const Cursor& operator*() const { return *this; }
        Cursor& operator++() {
            if (resident()) ++fixed_;
            else advance();
            return *this;
        }
        void operator()(Sink* sink) const {
            if (resident()) return owner_.edits_[fixed_].apply(sink);
            const auto& stream = *owner_.stream_;
            stream.decoders[row_.decoder].read(sink, stream, row_.offset);
        }
    };
    Cursor begin() const { return Cursor(*this); }
    std::nullptr_t end() const { return nullptr; }

    template<class Apply, class... Values>
    void add(SettingTarget target, Apply apply, const std::string& directory,
             const ScratchIoPolicy& io, const Values&... values) {
        const std::string_view name(target.name);
        using Arguments = std::tuple<Values...>;
        constexpr bool keyed = std::is_same_v<Arguments, std::tuple<std::string, double>>
            || std::is_same_v<Arguments, std::tuple<std::string, std::string>>;
        std::string_view key;
        if constexpr (keyed) key = std::get<0>(std::tie(values...));
        const auto matches = [&](const Edit& edit) {
            return edit.name == name && edit.key == key;
        };
        // Invalid minimums update the supplied number, but the quantity
        // fallback still needs the last valid minimum. Keep both in order.
        if constexpr (std::is_same_v<Arguments, std::tuple<std::string, double>>) {
            if (key == "mincontract") {
                const auto number = std::get<1>(std::tie(values...));
                target.fields = std::isfinite(number) && number > 0 ? 1 : 2;
            }
        }
        if constexpr (((std::is_trivially_copyable_v<Values> ||
                        std::is_same_v<Values, std::string>) && ...)) {
            // Once full, new keys stay on scratch even after an input clear.
            // A resident key never needs an index lookup on overwrite.
            if (edits_.size() >= kListed) full_ = true;
            if (!target.fields || (keyed && key != "mincontract" && full_
                                    && std::none_of(edits_.begin(), edits_.end(), matches))) {
                if (!stream_) stream_ = std::make_unique<Stream>(directory, io);
                auto& log = *stream_;
                std::size_t kind = 0;
                while (kind < log.decoders.size() && log.decoders[kind].name != name) ++kind;
                if (kind == log.decoders.size()) {
                    log.decoders.push_back({name, [apply](Sink* sink, const Stream& source,
                                                         [[maybe_unused]] std::size_t offset) {
                        const Arguments args{source.load<Values>(offset)...};
                        std::apply([&](const auto&... decoded) { apply(sink, decoded...); }, args);
                    }});
                }
                const auto at = log.rows.size();
                const auto start = log.bytes.size();
                (log.store(values), ...);
                const Row row{++position_, kind, start};
                if (target.fields) {
                    // Names are literals. Separate the complete key, including
                    // any embedded zeroes, from the setting it belongs to.
                    std::string id(name);
                    id.push_back('\0');
                    id.append(key);
                    const auto entry = log.latest.insert(id, 0);
                    const auto old = entry.second ? 0 : log.latest.get(entry.first);
                    log.rows.push_back({});
                    log.latest.set(entry.first, at + 1);
                    log.rows.set(at, row);
                    if (old && (name != "set_input" || old > log.cleared)) {
                        log.rows.set(old - 1, {});
                        return;
                    }
                    if (name == "set_input") ++log.inputs;
                } else log.rows.push_back(row);
                ++log.active;
                return;
            }
        }
        // Construct the replacement before retiring anything. Move it to
        // its last call position, including across other writers of a field.
        edits_.push_back({name, std::string(key), target.fields, ++position_,
                          [apply, values...](Sink* sink) { apply(sink, values...); }});
        const bool clear = name == "clear_inputs";
        if (clear && stream_) {
            stream_->active -= stream_->inputs;
            stream_->inputs = 0;
            stream_->cleared = stream_->rows.size();
        }
        for (auto& edit : edits_) {
            if (edit.position == position_) break;
            if (clear && edit.name == "set_input") edit.fields = 0;
            else if (matches(edit)) edit.fields &= ~target.fields;
        }
        edits_.erase(std::remove_if(edits_.begin(), edits_.end(),
            [](const Edit& edit) { return !edit.fields; }), edits_.end());
    }
};
inline void fold_setting(BrokerStateHashSink& f, const std::string& value) { f.s(value); }
inline void fold_setting(BrokerStateHashSink& f, double value) { f.d(value); }
template<class T, std::enable_if_t<std::is_integral_v<T>, int> = 0>
void fold_setting(BrokerStateHashSink& f, T value) { f.i(value); }
template<class A, class B>
void fold_setting(BrokerStateHashSink& f, const std::pair<A, B>& value) {
    fold_setting(f, value.first);
    fold_setting(f, value.second);
}
template<class T>
void fold_setting(BrokerStateHashSink& f, const std::vector<T>& values) {
    f.u(values.size());
    for (const auto& value : values) fold_setting(f, value);
}
inline void fold_setting(BrokerStateHashSink& f, const PriceTickTable& table) {
    table.hash_into(f);
}

template<class Install, class... Values>
auto BacktestEngine::write_setting(SettingTarget target, Install install, Values&&... values) {
    auto* edits = pending_settings();
    if (!edits) return install(std::forward<Values>(values)...);
    const auto apply = [name = target.name, install](BrokerStateHashSink* sink,
                                                     const auto&... args) {
        if (sink) {
            sink->s(name);
            (fold_setting(*sink, args), ...);
        } else if constexpr (std::is_same_v<decltype(install(args...)), bool>) {
            if (!install(args...)) throw std::runtime_error("could not install setting");
        } else {
            install(args...);
        }
    };
    edits->add(target, apply, report_scratch_directory(), scratch_io_policy_config(), values...);
    if constexpr (std::is_same_v<decltype(install(values...)), bool>) return true;
}

template<class T, class Value>
void BacktestEngine::assign_setting(const char* name, T& field, Value&& value) {
    write_setting(name, [&field](auto&& next) {
        field = std::forward<decltype(next)>(next);
    }, std::forward<Value>(value));
}

template<class T>
void BacktestEngine::assign_symbol_fact(const char* name, T& field, const T& value, bool& supplied) {
    write_setting(name, [&field, &supplied](const T& next) {
        field = next;
        supplied = true;
    }, value);
}

} // inline namespace engine_script_run_v23
} // namespace pineforge
