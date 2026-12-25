// SPDX-License-Identifier: Apache-2.0
// Maps, arrays and texts in a store that keeps them in plain memory while they fit.
//   fits      50,000 puts, 50,000 pushes and 1,000 joined texts don't call the backing
//             once. Without plain memory a hundredth of it does.
//   owners    a run's store and a thread's own one have plain memory. A run that is only
//             watched has none.
//   limited   a memory limit leaves a share to the script, and plain memory is a part of
//             it. A map that fits doesn't write one page of the backing. The store takes
//             no more of the share than its pages alone would, whatever the map holds.
//   snapshot  a snapshot is laid back after its map went into the backing.
//   outlives  a map is used after its run is over, and in another run.
//   threads   two threads work at a time, each on its own run.
#include <pineforge/array.hpp>
#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/live_memory.hpp>
#include <pineforge/detail/scratch_backing.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/detail/script_store.hpp>
#include <pineforge/detail/store_memory.hpp>
#include <pineforge/map.hpp>
#include <pineforge/script_string.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using pineforge::CacheCapacity;
using pineforge::ScriptArray;
using pineforge::ScriptCachePolicy;
using pineforge::ScriptCacheScope;
using pineforge::ScriptString;
using pineforge::detail::ElementStore;
using pineforge::detail::LiveMemory;
using pineforge::detail::MapStoreHolder;
using pineforge::detail::MapStoreScope;
using pineforge::detail::ScratchBacking;
using pineforge::detail::ScratchBackingKind;
using pineforge::detail::ScratchBuffer;
using pineforge::detail::ScratchBytes;
using pineforge::detail::ScratchDurability;
using pineforge::detail::ScratchPageId;
using pineforge::detail::ScratchRun;
using pineforge::detail::ScratchStatus;
using pineforge::detail::ScriptCacheBudget;
using pineforge::detail::ScriptRunScope;
using pineforge::detail::StoreMemory;
using pineforge::detail::script_store_minimum;
using pineforge::detail::o1::Shape;
using Map = pineforge::PineMap<int, double>;

#define REQUIRE(condition)                                                    \
  do {                                                                        \
    if (!(condition))                                                         \
      throw std::runtime_error(std::string(#condition) + ", line " +          \
                               std::to_string(__LINE__));                     \
  } while (false)

// Memory that counts its calls.
class Counted final : public ScratchBacking {
 public:
  explicit Counted(std::uint64_t& calls)
      : ScratchBacking(ScratchBackingKind::test_memory, sizeof(Page)), calls_(calls) {}
  std::uint64_t page_count() const noexcept override { return pages_.size(); }

 protected:
  ScratchStatus do_read_page(ScratchPageId id, ScratchBuffer to) const noexcept override {
    ++calls_;
    if (id >= pages_.size()) return ScratchStatus::not_found;
    std::memcpy(to.data, pages_[id].data(), to.size);
    return ScratchStatus::ok;
  }
  ScratchStatus do_write_page(ScratchPageId id, ScratchBytes from) noexcept override {
    ++calls_;
    if (id >= pages_.size()) pages_.resize(id + 1);
    std::memcpy(pages_[id].data(), from.data, from.size);
    return ScratchStatus::ok;
  }
  ScratchStatus do_sync(ScratchDurability) noexcept override {
    ++calls_;
    return ScratchStatus::ok;
  }

 private:
  using Page = std::array<std::byte, 4096>;
  std::uint64_t& calls_;
  std::vector<Page> pages_;
};

// How often a map, an array and texts call the backing after the store is open.
std::uint64_t calls_of(const Shape& shape, int numbers, int texts) {
  std::uint64_t calls = 0;
  const auto holder = std::make_shared<MapStoreHolder>(std::make_unique<Counted>(calls), shape);
  const auto opened = calls;
  {
    const MapStoreScope scope(holder);
    auto map = Map::new_();
    for (int i = 0; i < numbers; ++i) map.put(i * 7, i * 0.5);
    REQUIRE(map.size() == numbers);
    for (int i = 0; i < numbers; ++i) REQUIRE(map.get(i * 7) == i * 0.5);

    ScriptArray<double> array(*holder->store);
    for (int i = 0; i < numbers; ++i) array.push(i * 0.25);
    for (int i = 0; i < numbers; ++i) REQUIRE(array.get_i(i) == i * 0.25);

    ScriptString all(*holder->store);
    std::string expected;
    for (int i = 0; i < texts; ++i) {
      ScriptString one(*holder->store, "bar ");
      one += std::to_string(i);
      all += one;
      expected += "bar " + std::to_string(i);
    }
    REQUIRE(all.compare(expected) == 0);
  }
  return calls - opened;
}

void check_fits() {
  REQUIRE(calls_of(Shape{}, 500, 10) != 0);
  REQUIRE(calls_of(MapStoreHolder::in_memory(), 50000, 1000) == 0);
}

std::uint64_t plain_bytes_of_a_run() {
  const auto holder = std::make_shared<MapStoreHolder>(CacheCapacity{64 * 1024});
  const ScriptRunScope script(holder);
  auto map = Map::new_();
  map.put(1, 2.0);
  REQUIRE(map.get(1) == 2.0);
  return holder->store->stats().bytes_plain;
}

void check_owners() {
  REQUIRE(plain_bytes_of_a_run() != 0);
  {
    const ScriptCacheScope watched(
        std::make_shared<ScriptCacheBudget>(ScriptCachePolicy{}, std::make_shared<StoreMemory>()),
        std::in_place);
    REQUIRE(plain_bytes_of_a_run() == 0);
  }
  auto map = Map::new_();
  map.put(1, 2.0);
  REQUIRE(pineforge::detail::map_current_store()->store->stats().bytes_plain != 0);
}

// Works in a run whose memory limit leaves so many bytes to the script.
template <class Work>
void with_share(std::size_t share, Work work) {
  StoreMemory::Limits limits{};
  limits[static_cast<unsigned>(pineforge::detail::Store::script)] = share;
  ScriptCachePolicy policy;
  policy.resident_bytes = share;
  const ScriptCacheScope limited(
      std::make_shared<ScriptCacheBudget>(policy, std::make_shared<StoreMemory>(limits),
                                          script_store_minimum),
      std::in_place);
  const auto holder = std::make_shared<MapStoreHolder>(CacheCapacity{share});
  const ScriptRunScope script(holder);
  work(*holder);
}

void check_limited() {
  constexpr std::size_t share = 1024 * 1024;
  std::uint64_t calls = 0;
  Counted backing(calls);
  const auto pages_alone =
      pineforge::detail::o1::Store::open(ElementStore::shape(CacheCapacity{share}), backing)
          ->stats()
          .bytes_resident;
  with_share(share, [&](const MapStoreHolder& run) {
    auto map = Map::new_();
    const auto resident = run.store->stats().bytes_resident;
    const auto charged = run.budget->used.load();
    REQUIRE(resident <= pages_alone && resident < charged && charged < share);
    const auto put_up_to = [&](int count) {
      for (int key = static_cast<int>(map.size()); key < count; ++key) map.put(key, key * 0.5);
      REQUIRE(map.size() == count);
      for (int key = 0; key < count; ++key) REQUIRE(map.get(key) == key * 0.5);
      const auto now = run.store->stats();
      std::printf("limited: %d pairs, %llu bytes in plain memory, %llu pages of the backing\n",
                  count, static_cast<unsigned long long>(now.bytes_plain),
                  static_cast<unsigned long long>(now.pages_spilled));
      REQUIRE(now.bytes_resident == resident && run.budget->used.load() == charged);
      return now;
    };
    const auto fits = put_up_to(2000);
    REQUIRE(fits.pages_spilled == 0 && fits.bytes_plain != 0);
    const auto more = put_up_to(10000);
    REQUIRE(more.pages_spilled != 0 && more.bytes_plain != 0);
  });
  // The smallest limit has room for the fewest pages only.
  with_share(script_store_minimum, [](const MapStoreHolder& run) {
    auto map = Map::new_();
    for (int key = 0; key < 100; ++key) map.put(key, key * 0.5);
    for (int key = 0; key < 100; ++key) REQUIRE(map.get(key) == key * 0.5);
    REQUIRE(run.store->stats().bytes_plain == 0);
  });
}

void check_snapshot() {
  constexpr int first = 300;
  std::uint64_t calls = 0;
  Shape shape;
  shape.plain_bytes = 256 * 1024;
  const auto holder = std::make_shared<MapStoreHolder>(std::make_unique<Counted>(calls), shape);
  const auto opened = calls;
  const MapStoreScope scope(holder);
  auto map = Map::new_();
  for (int key = 0; key < first; ++key) map.put(key, key * 0.5);
  const auto before = map.snapshot();
  REQUIRE(calls == opened);

  for (int key = 0; key < first; key += 3) map.remove(key);
  for (int key = 9999; key >= 0; --key) map.put(key, -1.0);
  REQUIRE(map.size() == 10000);
  REQUIRE(calls != opened);

  map.restore(before);
  const std::vector<int> keys = map.keys();
  REQUIRE(keys.size() == std::size_t{first});
  for (int key = 0; key < first; ++key) {
    REQUIRE(keys[static_cast<std::size_t>(key)] == key);
    REQUIRE(map.get(key) == key * 0.5);
  }
  REQUIRE(!map.contains(first));
}

void check_outlives() {
  Map map;
  {
    const ScratchRun::Scope run(std::make_shared<ScratchRun>(0));
    const ScriptRunScope script(CacheCapacity{64 * 1024});
    map = Map::new_();
    for (int key = 0; key < 1000; ++key) map.put(key, key * 0.5);
    REQUIRE(LiveMemory::current()->held() != 0);
  }
  REQUIRE(LiveMemory::current() == nullptr);
  for (int key = 1000; key < 2000; ++key) map.put(key, key * 0.5);
  {
    const ScratchRun::Scope run(std::make_shared<ScratchRun>(0));
    for (int key = 2000; key < 3000; ++key) map.put(key, key * 0.5);
    REQUIRE(map.size() == 3000);
    for (int key = 0; key < 3000; ++key) REQUIRE(map.get(key) == key * 0.5);
    REQUIRE(LiveMemory::current()->held() != 0);
    // The blocks of the first run don't come off this one.
    map = Map();
    REQUIRE(LiveMemory::current()->held() == 0);
  }
}

void one_run(int add) {
  constexpr int count = 20000;
  const ScratchRun::Scope run(std::make_shared<ScratchRun>(0));
  {
    const auto holder = std::make_shared<MapStoreHolder>(CacheCapacity{64 * 1024});
    const ScriptRunScope script(holder);
    auto map = Map::new_();
    ScriptArray<double> array(*holder->store);
    for (int i = 0; i < count; ++i) {
      map.put(i, i + add);
      array.push(i - add);
    }
    for (int i = 0; i < count; ++i) {
      REQUIRE(map.get(i) == i + add);
      REQUIRE(array.get_i(i) == i - add);
    }
    REQUIRE(holder->store->stats().bytes_plain != 0);
    REQUIRE(LiveMemory::current()->held() == holder->store->stats().bytes_plain);
  }
  REQUIRE(LiveMemory::current()->held() == 0);
}

void check_threads() {
  std::array<std::exception_ptr, 2> failures;
  const auto work = [&](std::size_t which) {
    try {
      one_run(static_cast<int>(which) * 1000);
    } catch (...) {
      failures[which] = std::current_exception();
    }
  };
  std::thread first(work, 0);
  std::thread second(work, 1);
  first.join();
  second.join();
  for (const auto& failure : failures)
    if (failure) std::rethrow_exception(failure);
}

} // namespace

int main(int argc, char** argv) {
  const std::string row = argc == 2 ? argv[1] : "";
  try {
    if (row == "fits") check_fits();
    else if (row == "owners") check_owners();
    else if (row == "limited") check_limited();
    else if (row == "snapshot") check_snapshot();
    else if (row == "outlives") check_outlives();
    else if (row == "threads") check_threads();
    else return 2;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "%s failed: %s\n", row.c_str(), error.what());
    return 1;
  }
  std::printf("%s: passed\n", row.c_str());
  return 0;
}
