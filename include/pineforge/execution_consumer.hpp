#pragma once

#include <pineforge/bar.hpp>
#include <pineforge/magnifier.hpp>
#include <pineforge/strategy_handle.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace pineforge {

struct SymInfo;
namespace save {
class FileWriter;
class FileReader;
}

inline namespace engine_script_run_v23 {

// Constructor-bound execution consumer. NativeExecutionConsumer owns lifecycle,
// matching and the sole timeline allocator. It is not copyable.
class IExecutionConsumer {
public:
    IExecutionConsumer() = default;
    virtual ~IExecutionConsumer() = default;
    IExecutionConsumer(const IExecutionConsumer&) = delete;
    IExecutionConsumer& operator=(const IExecutionConsumer&) = delete;
    IExecutionConsumer(IExecutionConsumer&&) = delete;
    IExecutionConsumer& operator=(IExecutionConsumer&&) = delete;

    virtual void refuse_source_mutation(const char* operation) = 0;
    virtual bool stage_account_currency_fx_series(
            const std::vector<std::int64_t>& timestamps,
            const std::vector<double>& rates) = 0;
    virtual uint64_t continuation_hash() const noexcept = 0;

    virtual void run_simple(NativeStrategyHost& engine, const Bar* bars, int n) = 0;
    virtual void run_tf(NativeStrategyHost& engine,
                        const Bar* input_bars, int n_input,
                        const std::string& input_tf,
                        const std::string& script_tf,
                        int bar_magnifier,
                        int magnifier_samples,
                        MagnifierDistribution magnifier_dist) = 0;
    virtual void run_rich(NativeStrategyHost& engine,
                          const Bar* input_bars, int n_input,
                          const std::string& input_tf,
                          const std::string& script_tf,
                          const std::unordered_map<std::string, std::string>& inputs,
                          const SymInfo& syminfo,
                          // Opaque host-override handle, forwarded verbatim.
                          const void* overrides,
                          int bar_magnifier,
                          int magnifier_samples,
                          MagnifierDistribution magnifier_dist) = 0;

    virtual bool stream_begin(NativeStrategyHost& engine,
                              const Bar* warmup_bars, int n_warmup,
                              const std::string& input_tf,
                              const std::string& script_tf) = 0;
    virtual bool stream_push_bar(NativeStrategyHost& engine, const Bar& bar) = 0;
    virtual bool stream_push_tick(NativeStrategyHost& engine, const TradeTick& tick) = 0;
    virtual bool stream_push_ticks(NativeStrategyHost& engine, const TradeTick* ticks, int n) = 0;
    virtual bool stream_advance_time(NativeStrategyHost& engine, int64_t timestamp_ms) = 0;
    virtual bool stream_end(NativeStrategyHost& engine, bool finalize_partial_input_bar) = 0;

    // A live run, saved whole and loaded whole (pineforge/save/run.hpp). The answer
    // is empty, or the reason why it can't be done. Without a file it is only asked
    // whether the run can be saved.
    virtual std::string save_run(const NativeStrategyHost& engine, save::FileWriter* file);
    virtual std::string load_run(NativeStrategyHost& engine, const Bar* history, int n,
                                 const std::string& input_tf, const std::string& script_tf,
                                 save::FileReader& file);
};

std::unique_ptr<IExecutionConsumer> make_native_execution_consumer();

}  // inline namespace engine_script_run_v23
}  // namespace pineforge
