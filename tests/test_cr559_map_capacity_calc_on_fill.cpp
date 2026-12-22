// Expected red on a3e7822e: on_source_bar reaches the fixed 50,000 refusal
// before twelve bars complete, so last_error() is not empty.
// This drives real fill recalculations, in addition to the Store rollback TU.
#include "p2_a5strmap_fixture.hpp"
#include "cr559_map_capacity_fixture.hpp"

#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstring>
#include <optional>
#include <vector>

namespace {
constexpr int kSliceCount = 5;
struct Part { int slice; };
constexpr auto kParts = [] {
    std::array<Part, kSliceCount> parts{};
    for (int i = 0; i < kSliceCount; ++i) parts[i].slice = i + 1;
    return parts;
}();

class GrowthFillHost final : public pineforge::source::PineStrategyHost {
public:
    explicit GrowthFillHost(int selected_slice) : slice(selected_slice) {
        a5_fixture::configure(*this, true, false);
        map_ = cr559::Map::new_();
        alias_ = map_;
        cr559::append(map_, model_, 0, 4096);
        next_ = 4096;
    }
    void snapshot_script_state() override {
        checkpoint_.emplace(map_.snapshot());
        saved_model_ = model_;
        saved_next_ = next_;
        ++captures;
    }
    void restore_script_state() override {
        cr559::require(checkpoint_.has_value(), "calc-on-fill restored before checkpoint");
        model_ = saved_model_;
        next_ = saved_next_;
        if (owns_bar()) {
            map_.restore(*checkpoint_);
            cr559::exact(map_, model_);
            cr559::exact(alias_, model_);
            ++own_restores;
        } else {
            pending_.clear();
        }
        ++restores;
    }
    void commit_script_state() override {
        for (const auto& change : pending_) apply(change);
        pending_.clear();
        checkpoint_.emplace(map_.snapshot());
        saved_model_ = model_;
        saved_next_ = next_;
        ++commits;
    }
    void on_source_bar(const pineforge::Bar&) override {
        ++callbacks;
        const auto first = model_.front();
        const auto end = next_ + 4097;
        const Calculation change{next_, end, first.first, first.second, -end};
        for (auto i = change.begin; i < change.end; ++i)
            model_.emplace_back(cr559::key_for(i), cr559::value_for(i));
        next_ = end;
        model_.erase(model_.begin());
        model_.emplace_back(change.key, change.replacement);
        if (owns_bar()) apply(change);
        else pending_.push_back(change);
        if (pine_bar_index() % 2 == 0 && live_position_size() == 0)
            strategy_entry("cr559-growth-fill", true, pineforge::na<double>(),
                           pineforge::na<double>(), 1.0);
        if (pine_bar_index() % 2 != 0 && live_position_size() != 0)
            strategy_close("cr559-growth-fill");
    }
    void verify() const {
        cr559::require(captures > 0 && restores > 0 && commits > 0 &&
                           callbacks > 12 && trade_count() > 0,
                       "growth fixture did not execute actual calc-on-fill hooks");
        cr559::require(own_restores > 0, "calc-on-fill part did not restore the map");
        cr559::exact(map_, model_);
        cr559::exact(alias_, model_);
    }
    void hash_host_extension(pineforge::BrokerStateHashSink& sink) const override {
        PineStrategyHost::hash_host_extension(sink);
        sink.s("cr559/growing-map");
        sink.i(next_);
        map_.hash_into(sink, [](auto& out, cr559::Scalar key) { out.i(key); },
                       [](auto& out, cr559::Scalar value) { out.i(value); });
    }

    int callbacks = 0;
    int captures = 0;
    int restores = 0;
    int own_restores = 0;
    int commits = 0;

private:
    // The number of completed bars is stable across all recalculations.
    // With no slice requested, every part participates in this run.
    bool owns_bar() const {
        for (const auto& part : kParts) {
            if (slice != 0 && part.slice != slice) continue;
            if (commits % kSliceCount == part.slice - 1) return true;
        }
        return false;
    }

    struct Calculation {
        cr559::Scalar begin, end;
        cr559::Scalar key, previous, replacement;
    };

    void apply(const Calculation& change) {
        for (auto i = change.begin; i < change.end; ++i) {
            const auto previous = map_.put(cr559::key_for(i), cr559::value_for(i));
            cr559::require(pineforge::is_na(previous), "distinct insertion returned an old value");
        }
        cr559::require(map_.remove(change.key) == change.previous,
                       "fill calculation remove changed the previous value");
        (void)map_.put(change.key, change.replacement);
    }

    const int slice;
    // Other bars only write the calculations that survive to commit.
    std::vector<Calculation> pending_;
    cr559::Map map_, alias_;
    cr559::Model model_, saved_model_;
    std::optional<cr559::Map::Snapshot> checkpoint_;
    cr559::Scalar next_ = 0;
    cr559::Scalar saved_next_ = 0;
};
} // namespace

int main(int argc, char** argv) {
    int slice = 0;  // No argument runs the complete original population.
    if (argc != 1) {
        if (argc != 3 || std::strcmp(argv[1], "--slice") != 0
                || std::strlen(argv[2]) != 3
                || argv[2][0] < '1' || argv[2][0] > '0' + kSliceCount
                || argv[2][1] != '/' || argv[2][2] != '0' + kSliceCount) {
            std::fprintf(stderr, "usage: %s [--slice I/%d], 1 <= I <= %d\n",
                         argv[0], kSliceCount, kSliceCount);
            return 2;
        }
        slice = argv[2][0] - '0';
    }

    try {
        cr559::Session session;
        // expectation corrected: no setting -> 0, because a script's map ends at 50,000 pairs, as
        // on TradingView, and the map that this host's constructor makes grows past them.
        const std::int64_t no_end = 0;
        char refusal[256]{};
        cr559::require(pf_map_pairs_limit_set_checked(&no_end, refusal, sizeof refusal)
                           == PF_SETTINGS_OK, refusal);
        GrowthFillHost host(slice);
        cr559::require(pf_map_pairs_limit_set_checked(nullptr, refusal, sizeof refusal)
                           == PF_SETTINGS_OK, refusal);
        const auto bars = a5_fixture::bars(12);
        host.run(bars.data(), static_cast<int>(bars.size()));
        cr559::require(host.last_error().empty(), host.last_error().c_str());
        cr559::require(host.last_run_status() == 0, "growth calc-on-fill run did not complete");
        host.verify();
        cr559::require(session.store.arena_growths > 1 && session.store.index_growths > 1,
                       "calc-on-fill row never grew and rehashed actual map roots");
        std::printf("CR559 fill callbacks=%d captures=%d restores=%d commits=%d\n",
                    host.callbacks, host.captures, host.restores, host.commits);
        std::printf("CR559 fill restores own=%d seen=%d\n", host.own_restores, host.restores);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "CR559 fill FAIL: %s\n", error.what());
        return 1;
    }
}
