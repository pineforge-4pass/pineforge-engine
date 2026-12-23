// SPDX-License-Identifier: Apache-2.0
// How often one call of an array, a map or a text reads and writes its store. The first
// turn has a store whose objects are all in its file, so every read and every write is a
// call. In the second one they lie in plain memory. There a small read or write makes no
// call at all, once its object was used.
#include "array_store_fixture.hpp"

#include <pineforge/array.hpp>
#include <pineforge/detail/o1_store.hpp>
#include <pineforge/detail/script_store.hpp>
#include <pineforge/map.hpp>
#include <pineforge/script_string.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <utility>

namespace {

namespace o1 = pineforge::detail::o1;
using array_test::require;
using pineforge::PineMap;
using pineforge::ScriptArray;
using pineforge::ScriptString;
using pineforge::detail::MapStoreHolder;
using pineforge::detail::MapStoreScope;

// Counts the reads and writes that come to the store behind it. It lends that store's
// table to its callers, so that they go past it as they go past the store alone.
class Counting final : public o1::Store {
  o1::Store& behind_;

  o1::Near& table() const { return behind_.*(&Counting::near_); }

  // The callers change the table too. So the store gets it before each call, and it comes
  // back after it.
  template <class Call>
  auto pass(Call call) const {
    struct Back {
      const Counting& mine;
      ~Back() { mine.near_ = mine.table(); }
    };
    table() = near_;
    const Back back{*this};
    return call();
  }

  class Open final : public o1::Tx {
   public:
    Open(const Counting& store, std::unique_ptr<o1::Tx> behind)
        : store_(store), behind_(std::move(behind)) {}
    ~Open() override {
      store_.pass([&] { behind_.reset(); });
    }
    void commit() override {
      store_.pass([&] { behind_->commit(); });
    }
    void rollback() override {
      store_.pass([&] { behind_->rollback(); });
    }

   private:
    const Counting& store_;
    std::unique_ptr<o1::Tx> behind_;
  };

 public:
  explicit Counting(o1::Store& behind) : behind_(behind) { near_ = table(); }

  mutable std::uint64_t reads = 0;
  std::uint64_t writes = 0;

  o1::Id create(std::uint64_t bytes, std::uint64_t align) override {
    return pass([&] { return behind_.create(bytes, align); });
  }
  void release(o1::Id id) override {
    pass([&] { behind_.release(id); });
  }
  bool alive(o1::Id id) const override {
    return pass([&] { return behind_.alive(id); });
  }
  std::uint64_t size(o1::Id id) const override {
    return pass([&] { return behind_.size(id); });
  }
  bool resize(o1::Id id, std::uint64_t bytes) override {
    return pass([&] { return behind_.resize(id, bytes); });
  }
  std::size_t read(o1::Id id, std::uint64_t off, void* dst, std::size_t n) const override {
    ++reads;
    return pass([&] { return behind_.read(id, off, dst, n); });
  }
  std::size_t write(o1::Id id, std::uint64_t off, const void* src, std::size_t n) override {
    ++writes;
    return pass([&] { return behind_.write(id, off, src, n); });
  }
  std::unique_ptr<o1::Tx> begin() override {
    return std::make_unique<Open>(*this, pass([&] { return behind_.begin(); }));
  }
  bool join_active_tx() override {
    return pass([&] { return behind_.join_active_tx(); });
  }
  void abandon_joined_tx() noexcept override {
    pass([&] { behind_.abandon_joined_tx(); });
  }
  std::unique_ptr<o1::Tx> begin_cleanup() override {
    return std::make_unique<Open>(*this, pass([&] { return behind_.begin_cleanup(); }));
  }
  void note_cleanup_skipped(o1::CleanupSkip reason) noexcept override {
    behind_.note_cleanup_skipped(reason);
  }
  o1::Stats stats() const override { return behind_.stats(); }
  std::uint64_t rollback_epoch() const noexcept override { return behind_.rollback_epoch(); }
};

struct Turn {
  Counting& store;
  bool plain;

  // A few bytes of objects that were used before.
  template <class Work>
  void few(const char* what, std::uint64_t reads, std::uint64_t writes, Work work) {
    const auto seen = count(what, work);
    require(seen.first == (plain ? 0 : reads) && seen.second == (plain ? 0 : writes), what);
  }
  // Stretches of about 1 KiB. In plain memory one that lies in two pieces takes a call.
  template <class Work>
  void stretches(const char* what, std::uint64_t reads, std::uint64_t writes, Work work) {
    const auto seen = count(what, work);
    require(plain ? seen.first <= reads && seen.second <= writes
                  : seen.first == reads && seen.second == writes,
            what);
  }

 private:
  template <class Work>
  std::pair<std::uint64_t, std::uint64_t> count(const char* what, Work& work) {
    const auto reads = store.reads;
    const auto writes = store.writes;
    work();
    const std::pair<std::uint64_t, std::uint64_t> seen{store.reads - reads, store.writes - writes};
    std::printf("%s, %s: %llu reads, %llu writes\n", plain ? "plain memory" : "file", what,
                static_cast<unsigned long long>(seen.first),
                static_cast<unsigned long long>(seen.second));
    return seen;
  }
};

void arrays(Turn& turn) {
  auto numbers = ScriptArray<double>::preallocated(turn.store, 3000);
  auto others = ScriptArray<double>::preallocated(turn.store, 1000);
  for (int i = 0; i < 1000; ++i) {
    numbers.push(i);
    others.push(i * 0.5);
  }
  turn.few("array.push", 1, 2, [&] { numbers.push(7.5); });
  turn.few("array.get", 2, 0, [&] { require(numbers.get(1000) == 7.5, "pushed number"); });
  turn.few("array.set", 1, 1, [&] { numbers.set(3, 4.5); });
  require(numbers.get(3) == 4.5, "number that was set");

  // 1,000 numbers are eight stretches.
  turn.stretches("array.append of 1,000", 11, 9, [&] { numbers.append(others); });
  require(numbers.size() == 2001 && numbers.get(2000) == 499.5, "appended numbers");
  turn.stretches("array.insert before 1,000", 10, 10, [&] { others.insert(0, -1.0); });
  require(others.size() == 1001 && others.get(0) == -1.0 && others.get(1000) == 499.5,
          "numbers behind an inserted one");
  turn.stretches("array.remove before 1,000", 11, 10, [&] { others.remove_i(0); });
  require(others.size() == 1000 && others.get(999) == 499.5, "numbers behind a removed one");
  turn.stretches("array.reverse of 1,000", 9, 8, [&] { others.reverse(); });
  require(others.get(0) == 499.5 && others.get(999) == 0.0, "reversed numbers");
  turn.stretches("array.slice of 1,000 and its end", 12, 12, [&] {
    (void)others.slice(0, 1000);
  });
  turn.stretches("array.fill of 1,000", 2, 8, [&] { others.fill(2.5); });
  require(others.get(0) == 2.5 && others.get(999) == 2.5, "filled numbers");
}

void texts(Turn& turn) {
  ScriptString text(turn.store, "ab", 512);
  const ScriptString more(turn.store, "ef");
  ScriptString both;
  text += "c";
  turn.few("text += bytes", 1, 2, [&] { text += "d"; });
  turn.few("text += text", 3, 2, [&] { text += more; });
  turn.few("text + text", 4, 3, [&] { both = text + more; });
  require(text == "abcdef" && both == "abcdefef", "joined texts");
}

void maps(Turn& turn) {
  const auto holder = std::make_shared<MapStoreHolder>(turn.store);
  const MapStoreScope scope(holder);
  auto map = PineMap<int, double>::new_();
  // The keys from 0 on lie in different buckets, so none waits behind another.
  for (int key = 0; key < 1000; ++key) map.put(key, key * 0.5);
  turn.few("map.put of a new key", 2, 4, [&] { map.put(1000, 500.0); });
  turn.few("map.put of a key that is there", 6, 1, [&] { map.put(2, -1.0); });
  turn.few("map.get", 5, 0, [&] { require(map.get(1000) == 500.0, "value of a new key"); });
  turn.few("map.contains", 4, 0, [&] { require(map.contains(3), "key that is there"); });
  require(map.get(2) == -1.0 && map.size() == 1001, "value that was put again");
}

} // namespace

int main() {
  try {
    for (const bool plain : {false, true}) {
      plain_row::on = plain;
      array_test::StoreFixture fixture;
      Counting store(*fixture.store);
      Turn turn{store, plain};
      arrays(turn);
      texts(turn);
      maps(turn);
    }
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "store calls: %s\n", error.what());
    return 1;
  }
}
