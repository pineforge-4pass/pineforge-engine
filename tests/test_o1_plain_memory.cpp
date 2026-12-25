// SPDX-License-Identifier: Apache-2.0
// Plain memory in front of a store's backing (Shape::plain_bytes). The store has to
// answer as it does without it. Beyond that each row checks one thing:
//   model_*  200,000 random steps beside plain vectors, one row for each limit. What
//            fits never calls the backing. Every second read and write first tries to
//            go without a call.
//   near     where a few bytes are read and changed without a call, and where they
//            aren't: at the ends of a piece and of its object, and in each state of a
//            transaction.
//   limit    the store never holds more than its limit, also in a transaction that
//            changes ten times as much, and while that one is rolled back. It is a
//            limit for all that the run keeps alive, or one set aside for the store.
//   heap     a `new` that fails means that there is no room. It is never an error,
//            whichever of them it is.
//   backing  when a read or a write fails, whichever it is, the store gives the
//            right bytes or its error, and the open transaction rolls back.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include <pineforge/detail/live_memory.hpp>
#include <pineforge/detail/o1_store.hpp>
#include <pineforge/detail/scratch_backing.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace heap = global_allocation;
using pineforge::detail::FixedMemoryScratchBacking;
using pineforge::detail::LiveMemory;
using pineforge::detail::ScratchBacking;
using pineforge::detail::ScratchBackingKind;
using pineforge::detail::ScratchBuffer;
using pineforge::detail::ScratchBytes;
using pineforge::detail::ScratchDurability;
using pineforge::detail::ScratchPageId;
using pineforge::detail::ScratchStatus;
using pineforge::detail::o1::Id;
using pineforge::detail::o1::kPlainMinimum;
using pineforge::detail::o1::RollbackOnly;
using pineforge::detail::o1::Shape;
using pineforge::detail::o1::Stats;
using pineforge::detail::o1::Store;
using pineforge::detail::o1::Tx;

using Bytes = std::vector<unsigned char>;

constexpr std::size_t kPage = 4096;
constexpr std::uint64_t KiB = 1024;
constexpr std::uint64_t MiB = 1024 * KiB;
constexpr std::size_t kNever = std::numeric_limits<std::size_t>::max();

// A failed check. It is no std::exception, so nothing here takes it for an error of
// the store.
struct Failed {
  std::string what;
};

#define REQUIRE(condition)                                                          \
  do {                                                                              \
    if (!(condition))                                                               \
      throw Failed{std::string(#condition) + ", line " + std::to_string(__LINE__)}; \
  } while (false)

// Where a row is, for the message of a failed check.
struct Place {
  std::uint64_t limit = 0;
  std::uint32_t chunk = 0;
  std::uint64_t seed = 0;
  std::uint64_t nth = 0;
  int step = 0;
};
Place place;

template <class Error, class Work>
bool throws(Work work) {
  try {
    work();
  } catch (const Error&) {
    return true;
  }
  return false;
}

struct Random {
  std::uint64_t state;

  std::uint64_t next() {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
  }
  std::uint64_t below(std::uint64_t end) { return next() % end; }
};

// Pages that are all there from the start, so the backing takes nothing from the
// heap. It counts its calls, and one of them can be told to fail.
class Pages final : public ScratchBacking {
 public:
  explicit Pages(std::vector<std::byte>& storage)
      : ScratchBacking(ScratchBackingKind::test_memory, kPage),
        inner_(ScratchBuffer{storage.data(), storage.size()}, kPage) {}

  std::uint64_t page_count() const noexcept override { return inner_.page_count(); }
  std::uint64_t calls() const noexcept { return reads + writes + syncs; }

  mutable std::uint64_t reads = 0;
  std::uint64_t writes = 0;
  std::uint64_t syncs = 0;
  // Which one fails, counted from 1.
  std::uint64_t bad_read = 0;
  std::uint64_t bad_write = 0;
  bool twice = false; // the call after it fails too, whichever it is
  mutable std::uint64_t failures = 0;

 protected:
  ScratchStatus do_read_page(ScratchPageId id, ScratchBuffer to) const noexcept override {
    return fails(++reads == bad_read) ? ScratchStatus::io_error : inner_.read_page(id, to);
  }
  ScratchStatus do_write_page(ScratchPageId id, ScratchBytes from) noexcept override {
    return fails(++writes == bad_write) ? ScratchStatus::io_error : inner_.write_page(id, from);
  }
  ScratchStatus do_sync(ScratchDurability durability) noexcept override {
    ++syncs;
    return inner_.sync(durability);
  }

 private:
  bool fails(bool this_one) const noexcept {
    const bool after_one = std::exchange(again_, this_one && twice);
    if (!this_one && !after_one) return false;
    ++failures;
    return true;
  }

  FixedMemoryScratchBacking inner_;
  mutable bool again_ = false;
};

// While it lives this thread works on a run, and the run's number is what the store
// holds.
struct Run {
  LiveMemory memory{LiveMemory::Limits{}};
  LiveMemory* const outside = std::exchange(LiveMemory::current(), &memory);

  Run() = default;
  Run(const Run&) = delete;
  Run& operator=(const Run&) = delete;
  ~Run() { LiveMemory::current() = outside; }
};

// Refuses blocks of the heap, but only inside calls of the store.
struct Heap {
  std::size_t gives = kNever; // so many, then one is refused
  bool refuses = false;       // all of them
  bool went_off = false;

  template <class Work>
  void inside(Work& work) {
    struct Window {
      explicit Window(Heap& heap_now) : mine(heap_now) {
        heap::fail_after = mine.gives;
        heap::refusing = mine.refuses;
      }
      ~Window() {
        if (heap::refused != before) mine.went_off = true;
        mine.gives = heap::fail_after;
        heap::fail_after = kNever;
        heap::refusing = false;
      }
      Heap& mine;
      const std::size_t before = heap::refused;
    } window(*this);
    work();
  }
};

// What the store has to hold, in plain vectors.
class Model {
 public:
  std::map<Id, Bytes> objects;
  std::uint64_t bytes = 0;

  void begin() {
    open_ = true;
    bytes_before_ = bytes;
  }
  void commit() {
    open_ = false;
    before_.clear();
  }
  void rollback() {
    for (auto& row : before_) {
      if (row.second) objects[row.first] = std::move(*row.second);
      else objects.erase(row.first);
    }
    bytes = bytes_before_;
    commit();
  }

  void create(Id id, std::uint64_t size) {
    keep(id);
    objects[id].assign(static_cast<std::size_t>(size), 0);
    bytes += size;
  }
  void release(Id id) {
    keep(id);
    bytes -= objects.at(id).size();
    objects.erase(id);
  }
  void resize(Id id, std::uint64_t size) {
    keep(id);
    Bytes& object = objects.at(id);
    bytes = bytes - object.size() + size;
    object.resize(static_cast<std::size_t>(size));
  }
  void write(Id id, std::uint64_t off, const Bytes& from, std::size_t count) {
    if (count == 0) return;
    keep(id);
    std::memcpy(objects.at(id).data() + off, from.data(), count);
  }

 private:
  // The first change in an open transaction keeps what was there, if anything was.
  void keep(Id id) {
    if (!open_ || before_.count(id) != 0) return;
    const auto at = objects.find(id);
    before_.emplace(id, at == objects.end() ? std::optional<Bytes>()
                                            : std::optional<Bytes>(at->second));
  }

  std::map<Id, std::optional<Bytes>> before_;
  std::uint64_t bytes_before_ = 0;
  bool open_ = false;
};

struct Plan {
  std::uint64_t seed = 0;
  int steps = 0;
  std::size_t objects = 0;   // about so many live at a time
  std::uint64_t largest = 0; // bytes of the largest one
  unsigned large = 0;        // so many of 100 may be that large
  unsigned begins = 2;       // in so many of 100 steps a transaction begins
  std::uint64_t limit = 0;   // Shape::plain_bytes
  bool apart = false;        // Shape::plain_apart
  std::uint32_t chunk = 1024;
  std::uint32_t pages = 8;   // of the store's page cache
  bool refusals = true;      // also calls that have to throw
  bool abandons = true;      // also transactions that nobody ends
};

// Random calls of a store, each one beside the model. While nothing fails, they are the
// same with every limit, except for those that memory makes needless.
class Program {
 public:
  Program(const Plan& plan, Pages& pages, Heap& heap_now)
      : plan_(plan), pages_(pages), heap_(heap_now), random_{plan.seed} {
    Shape shape;
    shape.resident_pages = plan.pages;
    shape.chunk_bytes = plan.chunk;
    shape.plain_bytes = plan.limit;
    shape.plain_apart = plan.apart;
    store_ = Store::open(shape, pages);
    resident_ = store_->stats().bytes_resident;
  }

  Stats run() {
    for (std::size_t n = 0; n < plan_.objects * 3 / 4; ++n) make();
    for (int step = 0; step < plan_.steps; ++step) {
      place.step = step;
      one();
      check_stats();
      if (step % 4096 == 4095) compare();
    }
    while (outer_) end();
    compare();
    const Stats stats = check_stats();
    store_.reset();
    REQUIRE(run_.memory.held() == 0); // no block is left
    return stats;
  }

  std::uint64_t without_a_call = 0; // so many reads and writes

 private:
  // The numbers of the store, which don't depend on where the bytes lie.
  Stats check_stats() const {
    const Stats stats = store_->stats();
    REQUIRE(stats.bytes_live == model_.bytes);
    REQUIRE(stats.objects_live == model_.objects.size());
    REQUIRE(stats.bytes_resident == resident_);
    REQUIRE(stats.max_live_handles == handles_);
    REQUIRE(stats.max_live_objects == 0);
    REQUIRE(stats.cleanup_skipped_rollback_only == 0);
    REQUIRE(stats.cleanup_failed == 0);
    REQUIRE(stats.bytes_plain <= plan_.limit);
    // What is set aside for the store isn't counted in the run.
    REQUIRE(run_.memory.held() == (plan_.apart ? 0 : stats.bytes_plain));
    return stats;
  }

  void one() {
    if (!outer_ && random_.below(100) < plan_.begins) return begin();
    if (outer_ && random_.below(1000) < ends_) return end();
    const auto kind = random_.below(100);
    if (kind < 10) make();
    else if (kind < 18) release();
    else if (kind < 26) resize();
    else if (kind < 60) write();
    else if (kind < 92) read();
    else if (kind < 96) look();
    else joined();
  }

  // One call of the store. False: the backing failed in it. Then the open transaction
  // is rolled back, and the model with it.
  template <class Work>
  bool attempt(Work work) {
    const auto failures = pages_.failures;
    try {
      heap_.inside(work);
    } catch (const std::runtime_error& error) {
      REQUIRE(pages_.failures != failures);
      REQUIRE(std::strncmp(error.what(), "o1 store: ", 10) == 0);
      REQUIRE(std::strstr(error.what(), ": io_error") != nullptr);
      if (outer_) undo();
      return false;
    }
    REQUIRE(pages_.failures == failures); // none stays hidden
    return true;
  }
  // The open transaction can only be rolled back. Then no change may go past the store
  // either.
  void expect_no_change() {
    for (const auto& row : model_.objects) {
      unsigned char byte = 0;
      if (store_->read_near(row.first, 0, &byte, 1))
        REQUIRE(!store_->write_near(row.first, 0, &byte, 1));
    }
  }
  void undo() {
    REQUIRE(throws<RollbackOnly>([&] { (void)store_->create(1, 1); }));
    expect_no_change();
    // A rollback that fails can be tried again.
    if (throws<std::runtime_error>([&] { outer_->rollback(); })) {
      REQUIRE(pages_.twice);
      outer_->rollback();
    }
    outer_.reset();
    model_.rollback();
  }

  void begin() {
    if (!attempt([&] { outer_ = store_->begin(); })) return;
    handles_ = std::max<std::uint64_t>(handles_, 1);
    model_.begin();
    ends_ = random_.below(8) == 0 ? 1 : 50; // some are long
  }
  void end() {
    const auto kind = random_.below(10);
    const auto blocks = heap::allocations;
    if (kind < 5) {
      if (!attempt([&] { outer_->commit(); })) return;
      model_.commit();
    } else if (kind < 8 || !plan_.abandons) {
      if (!attempt([&] { outer_->rollback(); })) return;
      REQUIRE(heap::allocations == blocks); // so it can't fail for want of one
      model_.rollback();
    } else {
      outer_.reset();
      model_.rollback();
    }
    outer_.reset();
    if (random_.below(8) == 0) compare();
  }
  // A scope inside the open transaction. Rolled back, it takes all of it with it.
  void joined() {
    if (!outer_) return write();
    auto scope = store_->begin();
    handles_ = 2;
    if (plan_.refusals && random_.below(5) == 0) {
      scope->rollback();
      REQUIRE(throws<RollbackOnly>([&] { (void)store_->begin(); }));
      expect_no_change();
      bool refused = false;
      const auto commit = [&] { refused = throws<RollbackOnly>([&] { outer_->commit(); }); };
      if (!attempt(commit)) return;
      REQUIRE(refused);
      outer_.reset();
      model_.rollback();
      return;
    }
    write();
    scope->commit();
  }

  // A living object. False: there is none.
  bool pick(Id& id) {
    if (model_.objects.empty()) return false;
    auto at = model_.objects.lower_bound(1 + random_.below(newest_));
    if (at == model_.objects.end()) at = model_.objects.begin();
    id = at->first;
    return true;
  }
  std::uint64_t some_size() {
    const auto kind = random_.below(100);
    return random_.below((kind < plan_.large ? plan_.largest : kind < 40 ? 3000 : 200) + 1);
  }
  Bytes some_bytes(std::size_t count) {
    Bytes bytes(count);
    for (std::size_t at = 0; at < count; at += 8) {
      const auto word = random_.next();
      std::memcpy(bytes.data() + at, &word, std::min<std::size_t>(8, count - at));
    }
    return bytes;
  }

  void make() {
    if (model_.objects.size() >= plan_.objects) return release();
    const auto size = some_size();
    const auto align = std::uint64_t{1} << random_.below(5);
    Id id = 0;
    if (!attempt([&] { id = store_->create(size, align); })) return;
    REQUIRE(id > newest_); // a number is never used twice
    newest_ = id;
    model_.create(id, size);
    if (random_.below(10) < 7) write_at(id, 0, static_cast<std::size_t>(size));
  }
  void release() {
    if (model_.objects.size() < plan_.objects / 2) return make();
    Id id = 0;
    if (!pick(id)) return;
    if (!attempt([&] { store_->release(id); })) return;
    model_.release(id);
  }
  void resize() {
    Id id = 0;
    if (!pick(id)) return;
    const auto size = random_.below(2) == 0
                          ? some_size()
                          : model_.objects.at(id).size() + random_.below(40);
    bool done = false;
    if (!attempt([&] { done = store_->resize(id, size); })) return;
    REQUIRE(done);
    model_.resize(id, size);
  }
  void write() {
    Id id = 0;
    if (!pick(id)) return;
    const auto size = model_.objects.at(id).size();
    const auto kind = random_.below(100);
    if (kind < 5) return write_at(id, 0, size);
    const auto count = random_.below(kind < 55 ? 17 : kind < 85 ? 300 : 3000);
    write_at(id, random_.below(size + 2), static_cast<std::size_t>(count));
  }
  void write_at(Id id, std::uint64_t off, std::size_t count) {
    const Bytes from = some_bytes(count);
    const std::size_t fits = fitting(id, off, count);
    std::size_t moved = 0;
    if (random_.below(2) == 0 && store_->write_near(id, off, from.data(), count)) {
      REQUIRE(count != 0); // for nothing there is always the call
      moved = count;       // all of it or nothing
      ++without_a_call;
    } else if (!attempt([&] { moved = store_->write(id, off, from.data(), count); })) {
      return;
    }
    REQUIRE(moved == fits);
    model_.write(id, off, from, moved);
  }
  void read() {
    Id id = 0;
    if (!pick(id)) return;
    const auto off = random_.below(model_.objects.at(id).size() + 2);
    const auto count = random_.below(random_.below(2) == 0 ? 17 : 2500);
    read_at(id, off, static_cast<std::size_t>(count));
  }
  void read_at(Id id, std::uint64_t off, std::size_t count) {
    const std::size_t fits = fitting(id, off, count);
    Bytes to(count, 0xa5);
    std::size_t moved = 0;
    if (random_.below(2) == 0 && store_->read_near(id, off, to.data(), count)) {
      REQUIRE(count != 0);
      moved = count;
      ++without_a_call;
    } else if (!attempt([&] { moved = store_->read(id, off, to.data(), count); })) {
      return;
    }
    REQUIRE(moved == fits);
    REQUIRE(moved == 0 ||
            std::memcmp(to.data(), model_.objects.at(id).data() + off, moved) == 0);
    const auto untouched = to.begin() + static_cast<std::ptrdiff_t>(moved);
    REQUIRE(std::all_of(untouched, to.end(), [](unsigned char byte) { return byte == 0xa5; }));
  }
  std::size_t fitting(Id id, std::uint64_t off, std::size_t count) const {
    const std::uint64_t size = model_.objects.at(id).size();
    return off < size ? static_cast<std::size_t>(std::min<std::uint64_t>(count, size - off)) : 0;
  }
  // Any number, also one that was given back or that nobody has yet.
  void look() {
    const Id id = 1 + random_.below(newest_ + 2);
    const auto at = model_.objects.find(id);
    const bool lives = at != model_.objects.end();
    const std::uint64_t size = lives ? at->second.size() : 0;
    if (!lives && !plan_.refusals) return;
    bool yes = false;
    if (!attempt([&] { yes = store_->alive(id); })) return;
    REQUIRE(yes == lives);
    std::uint64_t seen = 0;
    bool refused = false;
    const auto ask = [&] {
      refused = throws<std::invalid_argument>([&] { seen = store_->size(id); });
    };
    if (!attempt(ask)) return;
    REQUIRE(refused == !lives);
    REQUIRE(seen == size);
  }

  // Every object from its first byte to its last.
  void compare() {
    for (const auto& row : model_.objects) {
      Bytes now(row.second.size());
      std::size_t moved = 0;
      const auto whole = [&] { moved = store_->read(row.first, 0, now.data(), now.size()); };
      if (!attempt(whole)) return;
      REQUIRE(moved == row.second.size());
      REQUIRE(now == row.second);
    }
  }

  const Plan plan_;
  Pages& pages_;
  Heap& heap_;
  Random random_;
  Run run_;
  std::unique_ptr<Store> store_;
  std::unique_ptr<Tx> outer_;
  Model model_;
  Id newest_ = 0;
  unsigned ends_ = 0; // in so many of 1000 steps the open transaction ends
  std::uint64_t handles_ = 0; // most of them at a time
  std::uint64_t resident_ = 0;
};

// ---- model -------------------------------------------------------------------------

constexpr std::uint64_t kAll = 256 * MiB; // more than ever lives here

void check_model(std::uint64_t limit) {
  std::vector<std::byte> storage(16384 * kPage);
  // A piece doesn't have to be a power of two. Those of the second run lie in memory
  // that is set aside.
  for (const std::uint32_t chunk : {std::uint32_t{1024}, std::uint32_t{100}}) {
    Plan plan;
    plan.seed = UINT64_C(0x2f6a9c14d3b7e851);
    plan.steps = chunk == 1024 ? 200000 : 20000;
    plan.objects = 1500;
    plan.largest = 40000;
    plan.large = 5;
    plan.limit = limit;
    plan.apart = chunk != 1024;
    plan.chunk = chunk;
    place = Place{limit, chunk, plan.seed, 0, 0};
    Pages pages(storage);
    Heap heap_now;
    Program program(plan, pages, heap_now);
    const auto opened = pages.calls();
    const Stats stats = program.run();
    REQUIRE((stats.bytes_plain != 0) == (limit != 0));
    REQUIRE((pages.calls() == opened) == (limit == kAll));
    REQUIRE((program.without_a_call != 0) == (limit != 0 && chunk == 1024));
    std::printf("model: limit %llu, chunks of %u, %d steps, %llu calls of the backing, "
                "%llu reads and writes without a call\n",
                static_cast<unsigned long long>(limit), static_cast<unsigned>(chunk), plan.steps,
                static_cast<unsigned long long>(pages.calls() - opened),
                static_cast<unsigned long long>(program.without_a_call));
  }
}

// ---- near --------------------------------------------------------------------------

// A store, and numbers of eight bytes in it that are read and written without a call,
// where that goes.
struct NearStore {
  NearStore(std::vector<std::byte>& storage, std::uint64_t limit, std::uint32_t chunk = 1024)
      : pages(storage) {
    place = Place{limit, chunk, 0, 0, 0};
    Shape shape;
    shape.resident_pages = 8;
    shape.chunk_bytes = chunk;
    shape.plain_bytes = limit;
    store = Store::open(shape, pages);
  }

  bool put(Id id, std::uint64_t off, std::uint64_t value) {
    return store->write_near(id, off, &value, sizeof value);
  }
  bool shows(Id id, std::uint64_t off, std::uint64_t value) const {
    std::uint64_t seen = ~value;
    return store->read_near(id, off, &seen, sizeof seen) && seen == value;
  }
  bool shows_nothing(Id id, std::uint64_t off) const {
    std::uint64_t seen = 0;
    return !store->read_near(id, off, &seen, sizeof seen);
  }
  // The same with a call.
  void write(Id id, std::uint64_t off, std::uint64_t value) {
    REQUIRE(store->write(id, off, &value, sizeof value) == sizeof value);
  }
  std::uint64_t read(Id id, std::uint64_t off) const {
    std::uint64_t value = 0;
    REQUIRE(store->read(id, off, &value, sizeof value) == sizeof value);
    return value;
  }

  Pages pages;
  std::unique_ptr<Store> store;
};

void check_near_ends(std::vector<std::byte>& storage) {
  NearStore s(storage, MiB);
  const Id id = s.store->create(3000, 8);
  REQUIRE(s.shows_nothing(id, 0) && !s.put(id, 0, 1)); // nobody wrote it yet
  s.write(id, 0, 1);
  REQUIRE(s.shows(id, 0, 1));
  REQUIRE(s.put(id, 0, 2) && s.shows(id, 0, 2) && s.read(id, 0) == 2);
  // A piece has 1024 bytes.
  REQUIRE(s.shows(id, 1016, 0) && s.put(id, 1016, 3) && s.read(id, 1016) == 3);
  s.write(id, 1024, 4);
  REQUIRE(s.shows(id, 1024, 4));
  REQUIRE(s.shows_nothing(id, 1020) && !s.put(id, 1020, 5));
  // The end of the object.
  s.write(id, 2992, 6);
  REQUIRE(s.shows(id, 2992, 6));
  REQUIRE(s.shows_nothing(id, 2996) && !s.put(id, 2996, 7));
  REQUIRE(s.shows_nothing(id, 3000) && !s.put(id, 3000, 7));
  REQUIRE(s.shows_nothing(id, std::uint64_t{0} - 8));
  std::uint64_t none = 0;
  REQUIRE(!s.store->read_near(id, 0, &none, 0) && !s.store->write_near(id, 0, &none, 0));
  // The same object with other ends.
  REQUIRE(s.store->resize(id, 2050));
  REQUIRE(s.shows_nothing(id, 2992) && s.shows_nothing(id, 2048));
  REQUIRE(s.store->resize(id, 3000));
  REQUIRE(s.read(id, 2992) == 0);
  // A number that nobody has, and one that was given back.
  REQUIRE(s.shows_nothing(id + 1, 0) && !s.put(id + 1, 0, 8));
  s.store->release(id);
  REQUIRE(s.shows_nothing(id, 0) && !s.put(id, 0, 8));
}

// A store without plain memory, and one whose pieces have another length than a power
// of two.
void check_near_nowhere(std::vector<std::byte>& storage) {
  for (const std::uint64_t limit : {std::uint64_t{0}, MiB}) {
    NearStore s(storage, limit, limit == 0 ? 1024 : 100);
    const Id id = s.store->create(100, 8);
    s.write(id, 0, 9);
    REQUIRE(s.shows_nothing(id, 0) && !s.put(id, 0, 1) && s.read(id, 0) == 9);
  }
}

void check_near_transactions(std::vector<std::byte>& storage) {
  constexpr std::uint64_t size = 1024; // one piece
  constexpr std::uint64_t many = 10000;
  NearStore s(storage, MiB);
  const auto opened = s.pages.calls();
  const Id old = s.store->create(size, 8);
  for (std::uint64_t off = 0; off < size; off += 8) s.write(old, off, off);
  {
    const auto outer = s.store->begin();
    // The old bytes are kept until there is no room for more of them. Then a call has
    // to keep the whole piece, and after it nothing more has to be kept.
    std::uint64_t kept = 0;
    while (kept < many && s.put(old, kept * 8 % size, ~kept)) ++kept;
    REQUIRE(kept > 100 && kept < many);
    s.write(old, 0, 1);
    for (std::uint64_t n = 0; n < many; ++n) REQUIRE(s.put(old, n * 8 % size, n));
    // Nor for an object that wasn't there before.
    const Id made = s.store->create(size, 8);
    s.write(made, 0, 1);
    for (std::uint64_t n = 0; n < many; ++n) REQUIRE(s.put(made, n * 8 % size, n));
    outer->rollback();
    REQUIRE(s.shows_nothing(made, 0));
  }
  for (std::uint64_t off = 0; off < size; off += 8) REQUIRE(s.shows(old, off, off));
  {
    const auto outer = s.store->begin();
    REQUIRE(s.put(old, 0, 77));
    outer->commit();
  }
  REQUIRE(s.shows(old, 0, 77));
  {
    const auto outer = s.store->begin();
    s.store->release(old);
    REQUIRE(s.shows_nothing(old, 0) && !s.put(old, 0, 78));
    outer->rollback();
  }
  REQUIRE(s.read(old, 0) == 77);
  {
    const auto outer = s.store->begin();
    s.store->begin()->rollback(); // from now on it can only be rolled back
    REQUIRE(s.shows(old, 0, 77) && !s.put(old, 0, 78));
    outer->rollback();
  }
  REQUIRE(s.put(old, 0, 78));
  REQUIRE(s.pages.calls() == opened);
}

// A transaction that went on in the backing. That one can undo everything, but it has to
// hear once of each object that is changed.
void check_near_in_the_backing(std::vector<std::byte>& storage) {
  NearStore s(storage, kPlainMinimum);
  const Id old = s.store->create(1024, 8);
  s.write(old, 0, 5);
  const auto calls = s.pages.calls();
  const auto outer = s.store->begin();
  const Id large = s.store->create(4 * kPlainMinimum, 8);
  const Bytes bytes(1024, 1);
  for (std::uint64_t off = 0; off < 4 * kPlainMinimum; off += bytes.size()) {
    REQUIRE(s.store->write(large, off, bytes.data(), bytes.size()) == bytes.size());
    REQUIRE(s.read(old, 0) == 5); // so it stays
  }
  REQUIRE(s.pages.calls() != calls);
  REQUIRE(s.shows(old, 0, 5) && !s.put(old, 0, 6));
  s.write(old, 0, 6);
  REQUIRE(s.put(old, 0, 7));
  outer->rollback();
  REQUIRE(s.read(old, 0) == 5);
}

void check_near() {
  std::vector<std::byte> storage(1024 * kPage);
  check_near_ends(storage);
  check_near_nowhere(storage);
  check_near_transactions(storage);
  check_near_in_the_backing(storage);
}

// ---- limit -------------------------------------------------------------------------

// What is taken from the heap in here is recorded.
template <class Work>
void recorded(Work work) {
  struct Window {
    Window() { heap::recording = true; }
    ~Window() { heap::recording = false; }
  } window;
  work();
}

void check_ten_times_the_limit(std::vector<std::byte>& storage, bool apart) {
  constexpr std::uint64_t limit = MiB;
  constexpr std::size_t count = 40;
  constexpr std::size_t size = 256 * 1024; // all of them: ten times the limit
  using Part = std::array<unsigned char, 1000>;
  place = Place{limit, 1024, 0, 0, 0};
  Pages pages(storage);
  Run run;
  LiveMemory::give(LiveMemory::take(1)); // so only blocks of the store are recorded
  // What is set aside is the store's, however much else the run keeps alive.
  void* const other = apart ? LiveMemory::take(2 * limit) : nullptr;
  const std::uint64_t others = run.memory.held();
  Shape shape;
  shape.resident_pages = 8;
  shape.plain_bytes = limit;
  shape.plain_apart = apart;
  auto store = Store::open(shape, pages);

  const auto watch = [&] {
    const std::uint64_t held = store->stats().bytes_plain;
    REQUIRE(run.memory.held() == others + (apart ? 0 : held));
    if (apart && held != 0) {
      REQUIRE(heap::live_bytes < held); // it also counts what the allocator adds to a block
      REQUIRE(held <= limit);
    } else {
      REQUIRE(heap::live_bytes == held);
    }
    REQUIRE(heap::peak_bytes <= limit); // at no moment there was more
  };
  // Each object has bytes of its own, and another turn has others at each place.
  const auto part = [](std::size_t object, std::size_t at, unsigned turn) {
    Part bytes{};
    for (std::size_t i = 0; i < bytes.size(); ++i)
      bytes[i] = static_cast<unsigned char>((at + i) * 31 + object * 7 + turn * 101);
    return bytes;
  };
  std::vector<Id> ids;
  for (std::size_t i = 0; i < count; ++i) {
    Id id = 0;
    recorded([&] { id = store->create(size, 8); });
    ids.push_back(id);
  }
  const auto write_all = [&](unsigned turn) {
    for (std::size_t i = 0; i < count; ++i) {
      const std::size_t step = i % 2 == 0 ? 1000 : 100; // whole pieces and small changes
      for (std::size_t at = 0; at < size; at += step) {
        const std::size_t length = std::min(step, size - at);
        const Part bytes = part(i, at, turn);
        std::size_t moved = 0;
        recorded([&] { moved = store->write(ids[i], at, bytes.data(), length); });
        REQUIRE(moved == length);
        watch();
      }
    }
  };
  const auto expect_all = [&](unsigned turn) {
    for (std::size_t i = 0; i < count; ++i) {
      for (std::size_t at = 0; at < size; at += 1000) {
        const std::size_t length = std::min<std::size_t>(1000, size - at);
        const Part bytes = part(i, at, turn);
        Part seen{};
        std::size_t moved = 0;
        recorded([&] { moved = store->read(ids[i], at, seen.data(), length); });
        REQUIRE(moved == length);
        REQUIRE(std::memcmp(seen.data(), bytes.data(), length) == 0);
        watch();
      }
    }
  };

  write_all(1);
  REQUIRE(store->stats().bytes_plain > limit / 2); // and it uses what it has
  expect_all(1);
  {
    auto outer = store->begin();
    write_all(2);
    expect_all(2);
    const auto blocks = heap::allocations;
    recorded([&] { outer->rollback(); });
    REQUIRE(heap::allocations == blocks);
    watch();
  }
  expect_all(1);
  {
    auto outer = store->begin();
    write_all(3);
    recorded([&] { outer->commit(); });
    watch();
  }
  expect_all(3);
  recorded([&] { store.reset(); });
  REQUIRE(heap::live_bytes == 0);
  if (other) LiveMemory::give(other);
}

// The limit is for all that the run keeps alive, so other blocks leave less room.
void check_other_blocks(std::vector<std::byte>& storage) {
  constexpr std::uint64_t limit = MiB;
  place = Place{limit, 1024, 0, 0, 0};
  Pages pages(storage);
  Run run;
  Shape shape;
  shape.resident_pages = 8;
  shape.plain_bytes = limit;
  auto store = Store::open(shape, pages);
  void* first = LiveMemory::take(900 * 1024);
  std::vector<Id> ids;
  for (int i = 0; i < 500; ++i) {
    const Id id = store->create(1024, 8);
    const Bytes bytes(1024, static_cast<unsigned char>(i));
    REQUIRE(store->write(id, 0, bytes.data(), bytes.size()) == bytes.size());
    REQUIRE(run.memory.held() <= limit);
    ids.push_back(id);
  }
  REQUIRE(store->stats().bytes_plain > 0);
  const auto expect_all = [&] {
    for (std::size_t i = 0; i < ids.size(); ++i) {
      Bytes seen(1024);
      REQUIRE(store->read(ids[i], 0, seen.data(), seen.size()) == seen.size());
      REQUIRE(seen == Bytes(1024, static_cast<unsigned char>(i)));
    }
  };

  // What is left now is less than a store starts with. The next block that it needs
  // sends all of it into the backing.
  void* second = LiveMemory::take(100 * 1024);
  (void)store->create(1024, 8);
  REQUIRE(store->stats().bytes_plain == 0);
  expect_all();
  REQUIRE(store->stats().bytes_plain == 0);

  // With room again it comes back as it is asked for, and stays.
  LiveMemory::give(second);
  LiveMemory::give(first);
  expect_all();
  const auto calls = pages.calls();
  expect_all();
  REQUIRE(pages.calls() == calls);
}

void check_least_limit(std::vector<std::byte>& storage) {
  std::uint64_t pages_alone = 0; // bytes that a store has for itself without plain memory
  for (const std::uint64_t limit : {std::uint64_t{0}, kPlainMinimum - 1, kPlainMinimum}) {
    for (const bool apart : {false, true}) {
      place = Place{limit, 1024, 0, 0, 0};
      Pages pages(storage);
      Shape shape;
      shape.resident_pages = 8;
      shape.plain_bytes = limit;
      shape.plain_apart = apart;
      auto store = Store::open(shape, pages);
      const auto opened = pages.calls();
      const auto resident = store->stats().bytes_resident;
      if (limit == 0) pages_alone = resident;
      const Id id = store->create(64, 8);
      const std::uint64_t value = 7;
      REQUIRE(store->write(id, 0, &value, sizeof value) == sizeof value);
      REQUIRE((store->stats().bytes_plain != 0) == (limit == kPlainMinimum));
      REQUIRE((pages.calls() == opened) == (limit == kPlainMinimum));
      // Bytes that are set aside are the store's from the start.
      REQUIRE(resident == pages_alone + (apart && limit == kPlainMinimum ? limit : 0));
      REQUIRE(store->stats().bytes_resident == resident);
    }
  }
}

void check_limit() {
  std::vector<std::byte> storage(16384 * kPage);
  check_ten_times_the_limit(storage, false);
  check_ten_times_the_limit(storage, true);
  check_other_blocks(storage);
  check_least_limit(storage);
}

// ---- heap and backing --------------------------------------------------------------

constexpr std::array<std::uint64_t, 2> kSeeds{
    {UINT64_C(0x91e2d7a4c05b3f68), UINT64_C(0x4d1c6b98f3a7e025)}};

// A short program over about 140 KiB, so 64 KiB are too few. The second one has them
// set aside.
Plan short_plan(std::uint64_t seed, std::uint64_t limit) {
  Plan plan;
  plan.seed = seed;
  plan.steps = 150;
  plan.objects = 40;
  plan.largest = 12000;
  plan.large = 60;
  plan.begins = 6;
  plan.limit = limit;
  plan.apart = seed == kSeeds[1];
  plan.pages = 4;
  return plan;
}

void check_heap() {
  std::vector<std::byte> storage(4096 * kPage);
  for (const std::uint64_t limit : {64 * KiB, MiB}) {
    for (const std::uint64_t seed : kSeeds) {
      Plan plan = short_plan(seed, limit);
      plan.refusals = false; // the text of an error takes a block too
      std::size_t nth = 0;
      for (bool went_off = true; went_off; ++nth) {
        place = Place{limit, plan.chunk, seed, nth, 0};
        Pages pages(storage);
        Heap heap_now;
        heap_now.gives = nth;
        (void)Program(plan, pages, heap_now).run();
        went_off = heap_now.went_off;
      }
      REQUIRE(nth > 100);
      std::printf("heap: limit %llu, %zu blocks, each refused once\n",
                  static_cast<unsigned long long>(limit), nth - 1);
      // Without a single block the backing does all of it.
      Pages pages(storage);
      Heap heap_now;
      heap_now.refuses = true;
      const Stats stats = Program(plan, pages, heap_now).run();
      REQUIRE(stats.bytes_plain == 0);
    }
  }
}

void check_backing() {
  enum Kind { a_read, a_write, a_write_and_the_next };
  std::vector<std::byte> storage(4096 * kPage);
  // The store without plain memory is the measure for what an error looks like. It
  // calls the backing for everything, so a sample is enough there.
  for (const std::uint64_t limit : {64 * KiB, std::uint64_t{0}}) {
    for (const std::uint64_t seed : kSeeds) {
      for (const Kind kind : {a_read, a_write, a_write_and_the_next}) {
        if (limit == 0 && kind == a_write_and_the_next) continue;
        Plan plan = short_plan(seed, limit);
        plan.abandons = false; // nobody hears of a rollback that fails there
        std::uint64_t nth = 1;
        for (bool failed = true; failed; nth += limit == 0 ? 37 : 1) {
          place = Place{limit, plan.chunk, seed, nth, 0};
          Pages pages(storage);
          Heap heap_now;
          Program program(plan, pages, heap_now);
          (kind == a_read ? pages.bad_read : pages.bad_write) =
              (kind == a_read ? pages.reads : pages.writes) + nth;
          pages.twice = kind == a_write_and_the_next;
          (void)program.run();
          failed = pages.failures != 0;
        }
        REQUIRE(nth > 50);
        std::printf("backing: limit %llu, %s, up to number %llu\n",
                    static_cast<unsigned long long>(limit),
                    kind == a_read ? "a read fails" : kind == a_write ? "a write fails"
                                                    : "a write and the next call fail",
                    static_cast<unsigned long long>(nth));
      }
    }
  }
}

} // namespace

int main(int argc, char** argv) {
  const std::string row = argc == 2 ? argv[1] : "";
  try {
    if (row == "model_off") check_model(0);
    else if (row == "model_64k") check_model(64 * KiB);
    else if (row == "model_1m") check_model(MiB);
    else if (row == "model_fits") check_model(kAll);
    else if (row == "near") check_near();
    else if (row == "limit") check_limit();
    else if (row == "heap") check_heap();
    else if (row == "backing") check_backing();
    else return 2;
    std::printf("%s: passed\n", row.c_str());
    return 0;
  } catch (const Failed& failed) {
    std::fprintf(stderr, "%s failed: %s\n", row.c_str(), failed.what.c_str());
  } catch (const std::exception& error) {
    std::fprintf(stderr, "%s failed: %s\n", row.c_str(), error.what());
  }
  std::fprintf(stderr, "limit %llu, chunks of %u, seed %llx, number %llu, step %d\n",
               static_cast<unsigned long long>(place.limit), static_cast<unsigned>(place.chunk),
               static_cast<unsigned long long>(place.seed),
               static_cast<unsigned long long>(place.nth), place.step);
  return 1;
}
