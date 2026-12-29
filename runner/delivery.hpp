#pragma once

#include "routing.hpp"
#include "store.hpp"

#include <atomic>
#include <chrono>
#include <exception>
#include <functional>
#include <map>
#include <mutex>
#include <thread>

namespace pineforge::live {

// The number by which a receiver knows an order. With --order-events its place in the ledger is another one.
std::uint64_t order_number(const StoredEvent& order);
// What the program at the address has to leave out. Each run counts from 1, so the number alone doesn't tell.
inline constexpr const char* kHadBefore = "a number of the same run (its \"deployment\") that it has had";
// 1000 is "1 second", 1500 is "1.5 seconds".
std::string seconds_text(long milliseconds);

// Orders out of prices from before the start. Another ledger can have sent them already, and else they are late. None
// leaves before it has been named for `wait`: they are gathered until the feed ends or pauses, for a second at the most.
// What comes later is a group of its own. A new order behind them waits, too, for the sequence stays.
struct OldOrders {
    // Said by the sender: so many orders, the time of the oldest price, the market's clock then, and whether it is a later group.
    // Without it nothing is kept back.
    std::function<std::string(std::uint64_t orders, std::uint64_t oldest, const std::string& clock, bool more)> words;
    std::chrono::seconds wait{0};
    std::uint64_t after = 0; // the last place in the ledger at the start: what stands up to there has been named already
};

class DeliveryWorker {
public:
    DeliveryWorker(Ledger& ledger, DeliveryOptions settings,
                   std::map<std::string, HttpOptions> targets,
                   std::optional<std::vector<StoredEvent>> redeliver = std::nullopt,
                   std::function<bool()> stopped = {},
                   std::string control_dir = {}, std::string deployment = {}, OldOrders old = {});
    ~DeliveryWorker();
    DeliveryWorker(const DeliveryWorker&) = delete;
    DeliveryWorker& operator=(const DeliveryWorker&) = delete;
    void finish(bool cancel = false);
    void limit_drain();
    // For the intake, before it commits old orders: up to which place, how many, and the time of their price. The market's clock
    // is asked for here, on the intake's thread, and only for the first ones of a group.
    void old_orders(std::uint64_t through, std::uint64_t orders, std::uint64_t time, const std::function<std::string()>& clock);
    void check() const;
    std::uint64_t delivered() const { return delivered_.load(); }
    std::uint64_t failed() const { return failed_.load(); }
    std::uint64_t queue_bytes() const { return queue_bytes_.load(); }
    std::uint64_t control_errors() const { return control_errors_.load(); }
private:
    // tests/test_native_live_service.cpp sets finishing_ from the worker's own stop callback, where finish()
    // cannot be called because it joins that thread.
    friend struct DeliveryWorkerTestAccess;
    void run();
    Ledger& ledger_;
    DeliveryOptions settings_;
    std::map<std::string, HttpOptions> targets_;
    std::optional<std::vector<StoredEvent>> redeliver_;
    std::function<bool()> stopped_;
    std::string control_dir_, deployment_;
    OldOrders old_;
    std::mutex old_mutex_;
    struct { std::uint64_t through = 0, orders = 0, oldest = 0; std::string clock; } unnamed_; // since the last group was named
    std::atomic<std::uint64_t> old_through_{0};
    std::atomic<bool> finishing_{false}, cancelling_{false};
    std::atomic<bool> worker_failed_{false};
    std::atomic<std::int64_t> drain_until_{0};
    std::atomic<std::uint64_t> delivered_{0}, failed_{0};
    std::atomic<std::uint64_t> queue_bytes_{0};
    std::atomic<std::uint64_t> control_errors_{0};
    std::exception_ptr error_;
    std::thread worker_;
};

}
