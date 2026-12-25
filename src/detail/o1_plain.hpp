// The objects of a store in plain memory, in front of its file.
//
// What lies here is the truth, and the file follows. One piece holds the bytes
// of one record of the file. A piece without a block is zero, or only the file
// has it. When there is no room for all, the oldest pieces go into the file, and
// come back when somebody asks for them and there is room.
//
// A transaction starts in memory. A small write puts the old bytes into a fixed
// buffer, for a larger one the old block stays beside the new one. When no block
// can be had any more, the state from before the transaction goes into the file,
// as a transaction of the file that is closed at once. The file's own transaction
// begins after it and stays open to the end. From there on the file can undo
// everything, so nothing has to stay here.
//
// Three things follow. What a transaction needs is bounded by the limit, however
// much it changes. One that stays here never calls the file. A rollback only
// links and copies back, so it needs no memory.
//
// The file forgets late: the records of a released object, and those behind a
// new end, are erased when something goes into the file anyway.
//
// A few bytes of the last used objects are read and changed without a call, by the
// store's own table (Near). It does what ready() does when no block is needed.

#pragma once

#include <pineforge/detail/live_memory.hpp>
#include <pineforge/detail/o1_near.hpp>
#include <pineforge/detail/o1_store.hpp>
#include <pineforge/detail/scratch_store.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace pineforge {
namespace detail {
namespace o1 {

// `File` is the store: the layer uses its calls for single records.
template <class File>
class PlainObjects {
 public:
  // `apart`: the bytes are set aside for this store alone, and this object is the
  // first thing that lies in them. Otherwise all that the run keeps alive shares them.
  PlainObjects(File& file, std::uint64_t bytes, bool apart) noexcept
      : file_(file),
        near_(file.near_),
        apart_(apart ? bytes : 0),
        limit_(static_cast<std::size_t>(std::min<std::uint64_t>(
            apart ? bytes - sizeof(PlainObjects) : bytes,
            std::numeric_limits<std::size_t>::max()))),
        piece_bytes_(file.chunk_bytes_) {
    static_assert(sizeof(PlainObjects) < kPlainMinimum / 2, "most of it is left for blocks");
    while ((std::uint64_t{1} << near_.shift) < piece_bytes_) ++near_.shift;
    near_.mask = (std::uint64_t{1} << near_.shift) - 1;
    even_ = near_.mask + 1 == piece_bytes_;
    enter(Open::none);
  }
  PlainObjects(const PlainObjects&) = delete;
  PlainObjects& operator=(const PlainObjects&) = delete;
  ~PlainObjects() {
    for (std::uint32_t at = 0; at < changes_used_; ++at) give_piece(changes_[at].old);
    each([this](Object& o) { drop(o); });
    give_changes();
    give_table();
  }

  // Bytes of all its blocks, with what each of them costs.
  std::uint64_t held() const noexcept { return held_; }
  // Bytes that are set aside for this store alone. 0: it shares with the run.
  std::uint64_t apart() const noexcept { return apart_; }

  void begin() noexcept { enter(Open::memory); }
  // The open transaction went on in the file, which has to end it too.
  bool in_file() const noexcept { return open_ == Open::file; }

  // The end of an outer transaction, after the file's end if it went there.
  void finish(bool committed) noexcept {
    const bool here = open_ == Open::memory;
    const bool restore = here && !committed;
    for (std::uint32_t at = 0; at < changes_used_; ++at) {
      Change& change = changes_[at];
      Piece& p = change.object->pieces[change.chunk];
      if (restore) std::swap(p, change.old);
      give_piece(change.old);
      p.mark = Mark::none;
    }
    changes_used_ = 0;
    give_changes();
    if (restore) {
      back_through_log([](const Small& small, const std::byte* old) {
        std::memcpy(small.object->pieces[small.chunk].bytes + small.within, old, small.count);
      });
    }
    for (Object* o = listed_; o;) {
      Object* next = o->next;
      o->state &= ~kListed;
      if (!committed && (!here || (o->state & kBorn))) {
        drop(*o); // the file has what was there before, if anything was
      } else if (!committed) {
        o->size = o->size_before;
        o->valid = o->valid_before;
        o->state &= kHead;
      } else if (o->state & kDead) {
        bury(*o);
      } else {
        o->state &= kHead;
      }
      o = next;
    }
    listed_ = nullptr;
    enter(Open::none);
  }

  // The calls of the store. Each answers false when the file has to do it. Then
  // the object lies there whole, and the file's transaction is open if one is.

  bool create(Id id, std::uint64_t bytes, std::uint64_t align) {
    for (int round = 0; round < kRounds; ++round) {
      if (Object* o = row()) {
        o->id = id;
        o->size = bytes;
        o->align = power(align);
        insert(*o);
        if (open_ != Open::none) {
          o->state |= kBorn;
          list(*o);
        }
        return true;
      }
      if (!make_room()) break;
    }
    hand_over();
    return false;
  }

  bool release(Id id, std::uint64_t& bytes) {
    for (int round = 0; round < kRounds; ++round) {
      if (Object* o = hold(id)) {
        bytes = o->size;
        hide(*o);
        if (open_ != Open::none) list(*o);
        if (open_ == Open::memory && !(o->state & kBorn)) {
          o->state |= kDead; // a rollback needs the rest
        } else {
          bury(*o);
        }
        return true;
      }
      if (!make_room()) break;
    }
    leave(id);
    return false;
  }

  bool alive(Id id, bool& yes) {
    const Object* o = look_up(id);
    if (!o) {
      mend();
      return false;
    }
    yes = !(o->state & kDead);
    return true;
  }

  bool size(Id id, std::uint64_t& bytes) {
    const Object* o = find(id);
    if (!o) {
      mend();
      return false;
    }
    bytes = o->size;
    return true;
  }

  bool change_size(Id id, std::uint64_t bytes, std::uint64_t& before) {
    for (int round = 0; round < kRounds; ++round) {
      if (Object* o = hold(id)) {
        before = o->size;
        if (bytes == before) return true;
        if (bytes > before) {
          set_size(*o, bytes); // what is new is zero and needs no block
          return true;
        }
        if (shrink(*o, bytes)) return true;
      }
      if (!make_room()) break;
    }
    leave(id);
    return false;
  }

  bool read(Id id, std::uint64_t off, void* dst, std::size_t n, std::size_t& moved) {
    Object* o = find(id);
    if (!o) {
      o = fetch(id);
      if (!o && make_room_for_read(nullptr)) o = fetch(id);
      if (!o) return false;
    }
    moved = 0;
    if (n == 0 || off >= o->size) return true;
    const std::size_t count =
        static_cast<std::size_t>(std::min<std::uint64_t>(n, o->size - off));
    if (dst == nullptr)
      file_.throw_status("chunk read", ScratchStatus::programming_error);
    auto* out = static_cast<std::byte*>(dst);
    std::size_t done = 0;
    while (done < count) {
      const Span at = span(off + done, count - done);
      copy_out(*o, at, out + done);
      done += at.count;
    }
    moved = done;
    return true;
  }

  bool write(Id id, std::uint64_t off, const void* src, std::size_t n, std::size_t& moved) {
    const auto* in = static_cast<const std::byte*>(src);
    std::size_t done = 0;
    for (int round = 0; round < kRounds; ++round) {
      if (Object* o = hold(id)) {
        moved = 0;
        if (n == 0 || off >= o->size) return true;
        const std::size_t count =
            static_cast<std::size_t>(std::min<std::uint64_t>(n, o->size - off));
        // Outside a transaction all its blocks have to be here at once.
        if (open_ == Open::none && count > limit_ / 4) break;
        if (copy_in(*o, off, in, count, done)) {
          moved = count;
          return true;
        }
      }
      if (!make_room()) break;
    }
    leave(id);
    return false;
  }

 private:
  static constexpr unsigned kAges = 64;         // so finely the order of use is known
  static constexpr std::uint32_t kLogBytes = 4096;
  static constexpr std::uint32_t kFirstChanges = 32;
  static constexpr unsigned kFirstTableBits = 6;
  static constexpr int kRounds = 8;             // a call needs a few blocks at most

  enum class Open : std::uint8_t { none, memory, file };
  using Piece = NearPiece; // a place in its object's list
  using Mark = NearPiece::Mark;
  using Small = Near::Old;

  static constexpr std::uint8_t kListed = 1; // it is in the open transaction's list
  static constexpr std::uint8_t kBorn = 2;   // the open transaction made it
  static constexpr std::uint8_t kDead = 4;   // released
  static constexpr std::uint8_t kHead = 8;   // the file has another size of it
  static constexpr std::uint8_t kGoes = 16;  // while pieces leave: all of it leaves
  static constexpr std::uint8_t kPut = 32;   // while pieces leave: the file got a part of it

  struct Object : NearObject {
    Piece first; // the list of pieces, until it needs a block of its own
    // The file may have records of so many of its first pieces. With 0 it doesn't
    // know the object. Only the first `valid` of them count: a piece behind those
    // is zero without a block, and its record waits to be erased.
    std::uint32_t records = 0;
    std::uint32_t valid = 0;
    std::uint32_t valid_before = 0; // as it was before the open transaction
    std::uint64_t size_before = 0;  // the same
    Object* chain = nullptr;        // the next one in the same place of the table
    Object* next = nullptr;         // what the open transaction made, changed or released
    Object* prev = nullptr;
  };

  // What a piece was before the open transaction.
  struct Change {
    Object* object;
    std::uint64_t chunk;
    Piece old;
  };
  // A part of one piece.
  struct Span {
    std::uint64_t chunk;
    std::uint64_t within;
    std::size_t count;
  };

  static_assert(sizeof(Piece) <= 16, "a place in the list stays small");
  static_assert(sizeof(Object) <= 96, "an object's row stays small");
  static_assert(std::is_trivially_copyable<Piece>::value &&
                    std::is_trivially_copyable<Small>::value &&
                    std::is_trivially_destructible<Object>::value &&
                    std::is_trivially_destructible<Change>::value,
                "the rows are plain bytes");
  static_assert(Near::kSmall <= std::numeric_limits<std::uint16_t>::max() &&
                    kMaxChunkBytes <= std::numeric_limits<std::uint16_t>::max() + 1u,
                "a small write fits into its entry");
  static_assert((static_cast<unsigned>(Mark::changed) & (kListed | kBorn | kDead | kHead | kGoes |
                                                         kPut | Near::kAny)) == 0,
                "a mark and a state are told apart");

  // How many bytes were used last in which age, and which of them go: the oldest
  // first, up to a number of bytes.
  class Share {
   public:
    explicit Share(std::uint16_t now) noexcept : now_(now) {}
    void add(std::uint16_t age, std::size_t bytes) noexcept {
      sums_[back(age)] += bytes;
      total_ += bytes;
    }
    std::size_t total() const noexcept { return total_; }
    void choose(std::size_t bytes) noexcept {
      last_ = kAges - 1;
      while (last_ != 0 && sums_[last_] < bytes) {
        bytes -= sums_[last_];
        --last_;
      }
      rest_ = bytes;
    }
    bool goes(std::uint16_t age, std::size_t bytes) noexcept {
      const unsigned at = back(age);
      if (at != last_) return at > last_;
      if (rest_ == 0) return false;
      rest_ -= std::min(rest_, bytes);
      return true;
    }

   private:
    unsigned back(std::uint16_t age) const noexcept {
      const unsigned ages = static_cast<std::uint16_t>(now_ - age);
      return ages < kAges ? ages : kAges - 1;
    }
    std::uint16_t now_;
    unsigned last_ = 0;
    std::size_t rest_ = 0;
    std::size_t total_ = 0;
    std::size_t sums_[kAges] = {};
  };

  // The transaction of the file that pieces leave with: the open one when there
  // is one there, otherwise one of its own, from the first change on.
  class Leaving {
   public:
    explicit Leaving(PlainObjects& plain) noexcept
        : plain_(plain), own_(plain.open_ != Open::file) {}
    Leaving(const Leaving&) = delete;
    Leaving& operator=(const Leaving&) = delete;
    ~Leaving() {
      if (begun_) plain_.undo_file();
    }
    void change() {
      if (!own_ || begun_) return;
      plain_.begin_file();
      begun_ = true;
    }
    void commit() {
      if (!begun_) return;
      plain_.commit_file();
      begun_ = false;
    }

   private:
    PlainObjects& plain_;
    const bool own_;
    bool begun_ = false;
  };

  // ---- blocks ---------------------------------------------------------------
  //
  // So many bytes may lie here now: the limit without what else the run keeps
  // alive. Outside a run there is nothing else. 0: what is left isn't worth it.
  std::size_t allowed() const noexcept {
    if (apart_ != 0) return limit_;
    const LiveMemory* run = LiveMemory::current();
    const std::size_t all = run ? run->held() : 0;
    const std::size_t others = all > held_ ? all - held_ : 0;
    return others <= limit_ - kPlainMinimum ? limit_ - others : 0;
  }

  // What a block takes of the limit. The run counts it with its head. Bytes that are
  // set aside have to pay for what the allocator adds, too.
  std::size_t cost(std::size_t bytes) const noexcept {
    return apart_ != 0 ? LiveMemory::block_bytes(bytes) : bytes + LiveMemory::head_bytes;
  }
  // Null: there is no room. A new that fails says the same.
  void* take(std::size_t bytes) noexcept {
    const std::size_t whole = cost(bytes);
    const std::size_t most = allowed();
    if (whole <= most && held_ <= most - whole) {
      try {
        void* block = apart_ != 0 ? ::operator new(bytes) : LiveMemory::take(bytes);
        held_ += whole;
        return block;
      } catch (const std::bad_alloc&) {
      }
    }
    needed_ = whole;
    return nullptr;
  }
  void give(void* block, std::size_t bytes) noexcept {
    if (apart_ != 0) ::operator delete(block);
    else LiveMemory::give(block);
    held_ -= cost(bytes);
  }
  void give_piece(const Piece& p) noexcept {
    if (p.bytes) give(p.bytes, p.room);
  }

  // A block of zeros for a piece. Null: there is no room.
  std::byte* block(std::uint32_t room) noexcept {
    auto* bytes = static_cast<std::byte*>(take(room));
    if (!bytes) return nullptr;
    std::memset(bytes, 0, room);
    incoming_ += room;
    if (incoming_ >= limit_ / kAges) {
      incoming_ = 0;
      ++near_.age;
    }
    return bytes;
  }

  // A block grows in steps, so one more element doesn't copy each time. Only the
  // first piece of a small object starts small: any other one is full soon. It is
  // never longer than a piece, so what lies in one block lies in one piece.
  std::uint32_t room_for(const Object& o, std::uint64_t chunk, std::uint64_t end,
                         std::uint32_t had) const noexcept {
    std::uint64_t room = piece_bytes_;
    if (chunk == 0 && o.size <= piece_bytes_) {
      const std::uint64_t twice = std::uint64_t{had} * 2;
      room = std::max(std::max(end, o.size), std::max(twice, std::uint64_t{32}));
      room = std::min(piece_bytes_, (room + 15) / 16 * 16);
    }
    return static_cast<std::uint32_t>(room);
  }

  Span span(std::uint64_t off, std::size_t n) const noexcept {
    const std::uint64_t chunk = even_ ? off >> near_.shift : off / piece_bytes_;
    const std::uint64_t within = off - chunk * piece_bytes_;
    return Span{chunk, within,
                static_cast<std::size_t>(std::min<std::uint64_t>(n, piece_bytes_ - within))};
  }

  static std::uint8_t power(std::uint64_t align) noexcept {
    std::uint8_t bits = 0;
    while ((align >> bits) > 1) ++bits;
    return bits;
  }

  // ---- objects --------------------------------------------------------------

  std::size_t heads() const noexcept { return std::size_t{1} << table_bits_; }
  std::size_t place(Id id) const noexcept {
    return static_cast<std::size_t>((id * UINT64_C(0x9E3779B97F4A7C15)) >> (64 - table_bits_));
  }

  // Every object. The work may drop the one it gets.
  template <class Work>
  void each(Work work) {
    for (std::size_t at = 0; at < heads(); ++at) {
      for (Object* o = table_[at]; o;) {
        Object* next = o->chain;
        work(*o);
        o = next;
      }
    }
  }

  // A released one too. Null: it isn't here.
  Object* look_up(Id id) const noexcept {
    Object* o = table_[place(id)];
    while (o && o->id != id) o = o->chain;
    return o;
  }

  // Null: it isn't here, the file may have it.
  Object* find(Id id) {
    if (NearObject* o = near_.find(id)) return static_cast<Object*>(o);
    Object* o = look_up(id);
    if (!o) return nullptr;
    if (o->state & kDead) throw std::invalid_argument("o1 store: dead id");
    show(*o);
    return o;
  }

  // The object can be found without a call. The table shifts an offset to find its
  // piece, so nothing is shown when a piece has another length.
  void show(Object& o) noexcept {
    if (even_) near_.recent[o.id % Near::kObjects] = &o;
  }
  void hide(const Object& o) noexcept {
    NearObject*& shown = near_.recent[o.id % Near::kObjects];
    if (shown == &o) shown = nullptr;
  }

  // Brings the row of an object that only the file has. Throws as the store does
  // when nobody has it. Null: there is no room.
  Object* fetch(Id id) {
    mend();
    const auto header = file_.header_for(id);
    const std::uint64_t pieces = file_.chunk_count(header.size);
    if (pieces > std::numeric_limits<std::uint32_t>::max()) {
      needed_ = std::numeric_limits<std::size_t>::max();
      return nullptr;
    }
    Object* o = row();
    if (!o) return nullptr;
    o->id = id;
    o->size = header.size;
    o->align = power(header.align);
    o->records = o->valid = static_cast<std::uint32_t>(pieces);
    insert(*o);
    // What the file shows now may be of this transaction: a rollback drops it.
    if (open_ == Open::file) list(*o);
    return o;
  }

  Object* hold(Id id) {
    Object* o = find(id);
    return o ? o : fetch(id);
  }

  Object* row() noexcept {
    void* memory = take(sizeof(Object));
    if (!memory) return nullptr;
    auto* o = ::new (memory) Object;
    o->pieces = &o->first;
    o->places = 1;
    o->age = near_.age;
    return o;
  }

  void insert(Object& o) noexcept {
    if (objects_ >= heads()) widen_table();
    Object*& head = table_[place(o.id)];
    o.chain = head;
    head = &o;
    ++objects_;
    show(o);
  }

  // Without room for it the chains get longer, which is right too.
  void widen_table() noexcept {
    const std::size_t old_heads = heads();
    void* memory = take(4 * old_heads * sizeof(Object*));
    if (!memory) return;
    auto** wider = static_cast<Object**>(memory);
    std::uninitialized_fill_n(wider, 4 * old_heads, static_cast<Object*>(nullptr));
    Object** old = table_;
    table_ = wider;
    table_bits_ += 2;
    for (std::size_t at = 0; at < old_heads; ++at) {
      for (Object* o = old[at]; o;) {
        Object* next = o->chain;
        Object*& head = table_[place(o->id)];
        o->chain = head;
        head = o;
        o = next;
      }
    }
    if (old != first_table_) give(old, old_heads * sizeof(Object*));
  }
  // When no object is left.
  void give_table() noexcept {
    if (table_ == first_table_) return;
    give(table_, heads() * sizeof(Object*));
    std::fill_n(first_table_, std::size_t{1} << kFirstTableBits, static_cast<Object*>(nullptr));
    table_ = first_table_;
    table_bits_ = kFirstTableBits;
  }

  // Its blocks and its list go, the row stays.
  void strip(Object& o) noexcept {
    for (std::uint32_t chunk = 0; chunk < o.places; ++chunk) give_piece(o.pieces[chunk]);
    if (o.pieces != &o.first) give(o.pieces, o.places * sizeof(Piece));
    o.pieces = &o.first;
    o.places = 1;
    o.first = Piece{};
  }

  void drop(Object& o) noexcept {
    strip(o);
    hide(o);
    Object** link = &table_[place(o.id)];
    while (*link != &o) link = &(*link)->chain;
    *link = o.chain;
    --objects_;
    if (o.state & kListed) unlist(o);
    give(&o, sizeof(Object));
  }

  // A released object. When the file has records of it, the row stays until they
  // are erased: it says that the number is dead.
  void bury(Object& o) noexcept {
    if (o.records == 0) {
      drop(o);
      return;
    }
    strip(o);
    o.state = static_cast<std::uint8_t>((o.state & kListed) | kDead);
  }

  void list(Object& o) noexcept {
    if (o.state & kListed) return;
    o.state |= kListed;
    o.size_before = o.size;
    o.valid_before = o.valid;
    o.prev = nullptr;
    o.next = listed_;
    if (listed_) listed_->prev = &o;
    listed_ = &o;
  }
  void unlist(Object& o) noexcept {
    if (o.prev) o.prev->next = o.next;
    else listed_ = o.next;
    if (o.next) o.next->prev = o.prev;
    o.state &= ~kListed;
  }

  void set_size(Object& o, std::uint64_t bytes) noexcept {
    if (open_ != Open::none) list(o);
    o.size = bytes;
    o.age = near_.age;
    if (o.records != 0) o.state |= kHead;
  }

  // ---- pieces ---------------------------------------------------------------
  //
  // Makes the list long enough for a piece. False: there is no room.
  bool widen(Object& o, std::uint64_t chunk) noexcept {
    const std::uint64_t count = std::max<std::uint64_t>(chunk + 1, std::uint64_t{o.places} * 2);
    if (count > std::numeric_limits<std::uint32_t>::max()) {
      needed_ = std::numeric_limits<std::size_t>::max();
      return false;
    }
    void* memory = take(static_cast<std::size_t>(count) * sizeof(Piece));
    if (!memory) return false;
    auto* more = static_cast<Piece*>(memory);
    std::uninitialized_copy_n(o.pieces, o.places, more);
    std::uninitialized_value_construct_n(more + o.places,
                                         static_cast<std::size_t>(count) - o.places);
    if (o.pieces != &o.first) give(o.pieces, o.places * sizeof(Piece));
    o.pieces = more;
    o.places = static_cast<std::uint32_t>(count);
    return true;
  }

  // Notes what a piece is before its first change. False: there is no room.
  bool note(Object& o, std::uint64_t chunk) noexcept {
    if (changes_used_ == changes_room_) {
      void* memory = take(std::size_t{changes_room_} * 2 * sizeof(Change));
      if (!memory) return false;
      auto* more = static_cast<Change*>(memory);
      std::uninitialized_copy_n(changes_, changes_used_, more);
      const std::uint32_t room = changes_room_ * 2;
      give_changes();
      changes_ = more;
      changes_room_ = room;
    }
    Piece& p = o.pieces[chunk];
    p.mark = Mark::none;
    ::new (static_cast<void*>(changes_ + changes_used_)) Change{&o, chunk, p};
    ++changes_used_;
    p.mark = Mark::changed;
    return true;
  }
  void give_changes() noexcept {
    if (changes_ == first_changes_) return;
    give(changes_, std::size_t{changes_room_} * sizeof(Change));
    changes_ = first_changes_;
    changes_room_ = kFirstChanges;
  }

  // A step of a transaction. In memory a change keeps what was there, unless the
  // piece is new or a change before it has done so. In the file only the object has
  // to be in the list.
  void enter(Open open) noexcept {
    open_ = open;
    near_.free = open == Open::none     ? Near::kAny
                 : open == Open::memory ? static_cast<std::uint8_t>(
                                              kBorn | static_cast<std::uint8_t>(Mark::changed))
                                        : kListed;
    near_.log = log_;
    near_.log_left = open == Open::memory ? kLogBytes : 0;
  }
  // The small writes of the open transaction, the last one first.
  template <class Work>
  void back_through_log(Work work) const {
    for (std::byte* at = near_.log; at != log_;) {
      Small small;
      at -= sizeof small;
      std::memcpy(&small, at, sizeof small);
      at -= Near::rounded(small.count);
      work(small, at);
    }
  }

  // Three ways to a block for a piece. False: there is no room.
  bool fresh(Object& o, std::uint64_t chunk, std::uint64_t end) noexcept {
    const std::uint32_t room = room_for(o, chunk, end, 0);
    std::byte* bytes = block(room);
    if (!bytes) return false;
    Piece& p = o.pieces[chunk];
    p.bytes = bytes;
    p.room = room;
    return true;
  }
  bool bring(Object& o, std::uint64_t chunk, std::uint64_t end) {
    const std::uint64_t length = file_.chunk_length(chunk, o.size);
    const std::uint32_t room = room_for(o, chunk, std::max(end, length), 0);
    std::byte* bytes = block(room);
    if (!bytes) return false;
    try {
      std::memcpy(bytes, load(o, chunk), static_cast<std::size_t>(length));
    } catch (...) {
      give(bytes, room);
      throw;
    }
    Piece& p = o.pieces[chunk];
    p.bytes = bytes;
    p.room = room;
    p.age = near_.age;
    p.filed = true;
    return true;
  }
  bool longer(Object& o, std::uint64_t chunk, std::uint64_t end) noexcept {
    Piece& p = o.pieces[chunk];
    const std::uint32_t room = room_for(o, chunk, end, p.room);
    std::byte* bytes = block(room);
    if (!bytes) return false;
    std::memcpy(bytes, p.bytes, p.room);
    give(p.bytes, p.room);
    p.bytes = bytes;
    p.room = room;
    return true;
  }
  // The old block stays with the change.
  bool second(Object& o, std::uint64_t chunk, std::uint64_t end) noexcept {
    Piece& p = o.pieces[chunk];
    const std::uint32_t room = end > p.room ? room_for(o, chunk, end, p.room) : p.room;
    std::byte* bytes = block(room);
    if (!bytes) return false;
    if (!note(o, chunk)) {
      give(bytes, room);
      return false;
    }
    std::memcpy(bytes, p.bytes, p.room);
    p.bytes = bytes;
    p.room = room;
    return true;
  }

  // Makes a piece ready for a write, and keeps what a rollback needs. Null: there
  // is no room.
  Piece* ready(Object& o, const Span& at) {
    if (at.chunk >= o.places && !widen(o, at.chunk)) return nullptr;
    Piece& p = o.pieces[at.chunk];
    const std::uint64_t end = at.within + at.count;
    const bool keep =
        open_ == Open::memory && !(o.state & kBorn) && p.mark != Mark::changed;
    if (!p.bytes) {
      // A rollback only drops the block: then the piece is what it is now.
      if (keep && !note(o, at.chunk)) return nullptr;
      if (!(at.chunk < o.valid ? bring(o, at.chunk, end) : fresh(o, at.chunk, end)))
        return nullptr;
    } else if (keep && !near_.log_takes(at.count)) {
      if (!second(o, at.chunk, end)) return nullptr;
    } else {
      if (end > p.room && !longer(o, at.chunk, end)) return nullptr;
      if (keep) near_.keep(o, at.chunk, at.within, at.count);
    }
    if (open_ == Open::file) list(o);
    p.filed = false;
    p.age = near_.age;
    return &p;
  }

  // False: there is no room. What `done` counts is written and stays so.
  bool copy_in(Object& o, std::uint64_t off, const std::byte* in, std::size_t count,
               std::size_t& done) {
    // Outside a transaction nobody could undo a half. So the blocks come first.
    if (open_ == Open::none && span(off, count).count < count) {
      for (std::size_t ahead = 0; ahead < count;) {
        const Span at = span(off + ahead, count - ahead);
        if (!ready(o, at)) return false;
        ahead += at.count;
      }
    }
    while (done < count) {
      const Span at = span(off + done, count - done);
      const Piece* p = ready(o, at);
      if (!p) return false;
      std::memcpy(p->bytes + at.within, in + done, at.count);
      done += at.count;
    }
    return true;
  }

  void copy_out(Object& o, const Span& at, std::byte* out) {
    Piece* p = at.chunk < o.places ? o.pieces + at.chunk : nullptr;
    if (!p || !p->bytes) {
      if (at.chunk >= o.valid) { // nobody wrote it yet
        std::memset(out, 0, at.count);
        o.age = near_.age;
        return;
      }
      p = back(o, at.chunk);
      if (!p) { // no room: through the file's page cache
        std::memcpy(out, load(o, at.chunk) + at.within, at.count);
        return;
      }
    }
    p->age = near_.age;
    const std::size_t there =
        at.within < p->room
            ? static_cast<std::size_t>(std::min<std::uint64_t>(at.count, p->room - at.within))
            : 0;
    if (there != 0) std::memcpy(out, p->bytes + at.within, there);
    if (there != at.count) std::memset(out + there, 0, at.count - there);
  }

  // Brings a piece back for a read. Null: there is no room.
  Piece* back(Object& o, std::uint64_t chunk) {
    const auto brought = [&] {
      return (chunk < o.places || widen(o, chunk)) && bring(o, chunk, 0);
    };
    return brought() || (make_room_for_read(&o) && brought()) ? o.pieces + chunk : nullptr;
  }

  // Cuts an object off. False: there is no room for a block that it needs.
  bool shrink(Object& o, std::uint64_t bytes) {
    const std::uint64_t kept = file_.chunk_count(bytes);
    const std::uint64_t last = kept - 1;
    // The last piece that stays has to be zero behind the new end.
    const std::uint64_t from = file_.chunk_length(last, bytes);
    std::uint64_t to = file_.chunk_length(last, o.size);
    if (last < o.places && o.pieces[last].bytes)
      to = std::min<std::uint64_t>(to, o.pieces[last].room);
    else if (last >= o.valid)
      to = from;
    Piece* end = nullptr;
    if (from < to) {
      end = ready(o, Span{last, from, static_cast<std::size_t>(to - from)});
      if (!end) return false;
    }
    const bool keep = open_ == Open::memory && !(o.state & kBorn);
    for (std::uint64_t chunk = kept; chunk < o.places; ++chunk) {
      Piece& p = o.pieces[chunk];
      if (!p.bytes) continue;
      if (!keep || p.mark == Mark::changed) give_piece(p);
      else if (!note(o, chunk)) return false;
      const Mark mark = keep ? Mark::changed : Mark::none;
      p = Piece{};
      p.mark = mark;
    }
    if (end) std::memset(end->bytes + from, 0, static_cast<std::size_t>(to - from));
    set_size(o, bytes);
    o.valid = static_cast<std::uint32_t>(std::min<std::uint64_t>(o.valid, kept));
    return true;
  }

  // ---- the file -------------------------------------------------------------
  //
  // A rollback of the file that failed is tried again before its next use.
  void mend() {
    if (!torn_) return;
    const ScratchStatus status = file_.store_->rollback();
    if (status != ScratchStatus::ok) file_.throw_status("rollback", status);
    torn_ = false;
  }
  void begin_file() {
    mend();
    file_.take(file_.store_->begin(), "begin");
  }
  void commit_file() {
    file_.take(file_.store_->commit(ScratchDurability::buffered), "commit");
  }
  void undo_file() noexcept {
    file_.invalidate_read_cache();
    torn_ = file_.store_->rollback() != ScratchStatus::ok;
  }

  // The bytes of a piece as the file has them, in the store's own buffer.
  const std::byte* load(const Object& o, std::uint64_t chunk) {
    mend();
    const std::size_t prefix = file_.value_prefix(chunk);
    file_.load_chunk(o.id, chunk,
                     prefix + static_cast<std::size_t>(file_.chunk_length(chunk, o.size)));
    return file_.chunk_buffer_.get() + prefix;
  }

  // Puts a piece together in that buffer as it was before the small writes of the
  // open transaction. Returns how many bytes its record needs.
  std::size_t gather(const Object& o, std::uint64_t chunk, const Piece& p, std::uint64_t size) {
    std::byte* bytes = file_.chunk_buffer_.get() + file_.value_prefix(chunk);
    const std::size_t length = static_cast<std::size_t>(
        std::min<std::uint64_t>(file_.chunk_length(chunk, size), p.room));
    std::memcpy(bytes, p.bytes, length);
    if (o.state & kListed) { // no other object has bytes in the log
      back_through_log([&](const Small& small, const std::byte* old) {
        if (small.object == &o && small.chunk == chunk)
          std::memcpy(bytes + small.within, old, small.count);
      });
    }
    return length;
  }
  void put(const Object& o, std::uint64_t chunk, const Piece& p, std::uint64_t size) {
    const std::size_t length = gather(o, chunk, p, size);
    file_.put_chunk(o.id, chunk, file_.chunk_buffer_.get(), length);
  }
  // The first record has the object's header in front, so both go together.
  void put_first(const Object& o, const Piece& p, std::uint64_t size) {
    std::size_t length = 0;
    if (p.bytes) {
      length = gather(o, 0, p, size);
    } else if (o.records != 0) {
      length = static_cast<std::size_t>(file_.chunk_length(0, size));
      file_.load_chunk(o.id, 0, file_.value_prefix(0) + length);
    }
    File::encode_header(file_.chunk_buffer_.get(), size, std::uint64_t{1} << o.align);
    file_.put_chunk(o.id, 0, file_.chunk_buffer_.get(), file_.value_prefix(0) + length);
  }
  static bool first_is_new(const Object& o, const Piece& p) noexcept {
    return o.records == 0 || (o.state & kHead) || (p.bytes && !p.filed);
  }
  // Erases the records from a piece on.
  void forget(const Object& o, std::uint32_t from) {
    for (std::uint32_t chunk = from; chunk < o.records; ++chunk) file_.erase_chunk(o.id, chunk);
  }

  // Writes what the file doesn't know of the state before the open transaction, as
  // a transaction of its own. All that it changed is in the list.
  void flush() {
    const auto buried = [](const Object& o) {
      return (o.state & (kDead | kListed)) == kDead;
    };
    Leaving file(*this);
    file.change();
    each([&](Object& o) {
      if (buried(o)) file_.erase_records(o.id);
      else forget(o, o.state & kListed ? o.valid_before : o.valid);
    });
    for (std::uint32_t at = 0; at < changes_used_; ++at) {
      const Change& change = changes_[at];
      const Object& o = *change.object;
      if (change.chunk == 0) {
        if (first_is_new(o, change.old)) put_first(o, change.old, o.size_before);
      } else if (change.old.bytes && !change.old.filed) {
        put(o, change.chunk, change.old, o.size_before);
      }
    }
    each([&](Object& o) {
      if (buried(o) || (o.state & kBorn)) return;
      const std::uint64_t size = o.state & kListed ? o.size_before : o.size;
      if (o.pieces[0].mark != Mark::changed && first_is_new(o, o.pieces[0]))
        put_first(o, o.pieces[0], size);
      for (std::uint32_t chunk = 1; chunk < o.places; ++chunk) {
        const Piece& p = o.pieces[chunk];
        if (p.bytes && !p.filed && p.mark != Mark::changed) put(o, chunk, p, size);
      }
    });
    file.commit();

    // The file has it. From here on nothing can fail.
    for (std::uint32_t at = 0; at < changes_used_; ++at) {
      Change& change = changes_[at];
      if (!change.old.bytes) continue;
      change.old.filed = true;
      change.object->valid_before = std::max(change.object->valid_before,
                                             static_cast<std::uint32_t>(change.chunk) + 1);
    }
    each([&](Object& o) {
      if (o.state & kBorn) return;
      if (buried(o)) {
        drop(o);
        return;
      }
      std::uint32_t top = 1; // the header is there
      for (std::uint32_t chunk = 0; chunk < o.places; ++chunk) {
        Piece& p = o.pieces[chunk];
        if (!p.bytes || p.mark == Mark::changed) continue;
        p.filed = true;
        top = chunk + 1;
      }
      o.valid = std::max(o.valid, top);
      o.records = o.valid;
      o.state &= ~kHead;
      if (o.state & kListed) {
        o.valid_before = std::max(o.valid_before, top);
        o.records = o.valid_before;
        if (o.size != o.size_before) o.state |= kHead;
      }
    });
    back_through_log([](const Small& small, const std::byte*) {
      Piece& p = small.object->pieces[small.chunk];
      if (p.mark != Mark::changed) p.filed = false; // it is newer than the file
    });
  }

  // The open transaction goes on in the file. Then a rollback needs nothing here:
  // it drops what is in the list, and the file has what was there before.
  void go_to_file() {
    for (std::uint32_t at = 0; at < changes_used_; ++at) list(*changes_[at].object);
    back_through_log([this](const Small& small, const std::byte*) {
      list(static_cast<Object&>(*small.object));
    });
    flush();
    begin_file();
    enter(Open::file);
    for (std::uint32_t at = 0; at < changes_used_; ++at) {
      const Change& change = changes_[at];
      give_piece(change.old);
      change.object->pieces[change.chunk].mark = Mark::none;
    }
    changes_used_ = 0;
    give_changes();
    for (Object* o = listed_; o; o = o->next)
      if (o->state & kDead) strip(*o);
  }

  // ---- room -----------------------------------------------------------------
  //
  // Can the block that was refused last find room at all?
  bool hopeless() const noexcept { return needed_ > limit_ / 4 || objects_ == 0; }

  // Makes room for it. Any object may have gone after that. False: there is none
  // to be had.
  bool make_room() {
    if (hopeless()) return false;
    if (open_ == Open::memory) {
      // So the transaction can stay here.
      if (allowed() != 0 && let_filed_go(nullptr)) return true;
      go_to_file();
    }
    push_out();
    return true;
  }

  // The same for a read, which writes nothing to the file. To look at every piece
  // is dear. So when it was in vain, the next reads don't look for a while.
  bool make_room_for_read(const Object* keep) noexcept {
    if (hopeless() || allowed() == 0) return false;
    if (wait_ != 0) {
      --wait_;
      return false;
    }
    if (let_filed_go(keep)) return true;
    wait_ = (objects_ + held_ / piece_bytes_) / 256;
    return false;
  }

  // Lets go of the oldest pieces that the file has already, up to a quarter of all
  // that lies here. False: they are less than a sixteenth, and all of them stay.
  bool let_filed_go(const Object* keep) noexcept {
    const auto loose = [](const Piece& p) {
      return p.bytes && p.filed && p.mark != Mark::changed;
    };
    Share share(near_.age);
    each([&](Object& o) {
      if (&o == keep) return;
      for (std::uint32_t chunk = 0; chunk < o.places; ++chunk)
        if (loose(o.pieces[chunk])) share.add(o.pieces[chunk].age, o.pieces[chunk].room);
    });
    if (share.total() <= held_ / 16) return false;
    share.choose(held_ / 4 + 1);
    each([&](Object& o) {
      if (&o == keep) return;
      bool stays = false;
      for (std::uint32_t chunk = 0; chunk < o.places; ++chunk) {
        Piece& p = o.pieces[chunk];
        if (loose(p) && share.goes(p.age, p.room)) {
          give_piece(p);
          p = Piece{};
        } else if (p.bytes || p.mark == Mark::changed) {
          stays = true;
        }
      }
      if (!stays && o.records != 0 && o.records == o.valid &&
          !(o.state & (kListed | kHead | kDead)))
        drop(o);
    });
    return true;
  }

  // Lets a quarter of all that lies here go into the file, the oldest first. The
  // open transaction is there by now, or there is none.
  void push_out() {
    Share share(near_.age);
    each([&](Object& o) {
      bool any = false;
      for (std::uint32_t chunk = 0; chunk < o.places; ++chunk) {
        const Piece& p = o.pieces[chunk];
        if (!p.bytes) continue;
        share.add(p.age, p.room);
        any = true;
      }
      if (!any) share.add(o.age, sizeof(Object));
    });
    // When the others leave too little for the layer, all of it goes.
    share.choose(allowed() == 0 ? share.total() : share.total() / 4 + 1);
    Leaving file(*this);
    each([&](Object& o) {
      mark_leaving(o, share);
      put_leaving(o, file);
    });
    file.commit();
    each([&](Object& o) { let_go(o); });
    if (objects_ == 0) give_table();
  }

  void mark_leaving(Object& o, Share& share) noexcept {
    bool any = false;
    bool stays = false;
    for (std::uint32_t chunk = 0; chunk < o.places; ++chunk) {
      Piece& p = o.pieces[chunk];
      if (!p.bytes) continue;
      any = true;
      p.mark = share.goes(p.age, p.room) ? Mark::leaving : Mark::none;
      if (p.mark == Mark::none) stays = true;
    }
    const bool goes =
        (o.state & kDead) || (any ? !stays : share.goes(o.age, sizeof(Object)));
    o.state &= ~kGoes;
    if (goes) o.state |= kGoes;
  }

  // Writes what the file doesn't have of the pieces that leave.
  void put_leaving(Object& o, Leaving& file) {
    o.state &= ~kPut;
    if (o.state & kDead) {
      file.change();
      file_.erase_records(o.id);
      return;
    }
    bool news = (o.state & kGoes) &&
                (o.records == 0 || o.records != o.valid || (o.state & kHead));
    for (std::uint32_t chunk = 0; chunk < o.places && !news; ++chunk)
      news = o.pieces[chunk].mark == Mark::leaving && !o.pieces[chunk].filed;
    if (!news) return;
    file.change();
    forget(o, o.valid);
    if (first_is_new(o, o.pieces[0])) put_first(o, o.pieces[0], o.size);
    for (std::uint32_t chunk = 1; chunk < o.places; ++chunk) {
      const Piece& p = o.pieces[chunk];
      if (p.mark == Mark::leaving && !p.filed) put(o, chunk, p, o.size);
    }
    o.state |= kPut;
  }

  void let_go(Object& o) noexcept {
    if (o.state & kGoes) {
      drop(o); // no piece of it is left here
      return;
    }
    for (std::uint32_t chunk = 0; chunk < o.places; ++chunk) {
      Piece& p = o.pieces[chunk];
      if (p.mark != Mark::leaving) continue;
      give_piece(p);
      p = Piece{};
      o.valid = std::max(o.valid, chunk + 1);
    }
    if (!(o.state & kPut)) return;
    o.valid = std::max(o.valid, std::uint32_t{1});
    o.records = o.valid;
    if (o.pieces[0].bytes) o.pieces[0].filed = true;
    o.state &= ~(kPut | kHead);
  }

  // The file does the call. If a transaction is open, it has to be open there.
  void hand_over() {
    if (open_ == Open::memory) go_to_file();
    mend();
  }
  // There is no memory for this object: it goes into the file whole.
  void leave(Id id) {
    hand_over();
    Object* o = look_up(id);
    if (!o) return;
    for (std::uint32_t chunk = 0; chunk < o->places; ++chunk)
      if (o->pieces[chunk].bytes) o->pieces[chunk].mark = Mark::leaving;
    o->state |= kGoes;
    Leaving file(*this);
    put_leaving(*o, file);
    file.commit();
    drop(*o);
  }

  File& file_;
  Near& near_; // the store's table; the present age and the log's end are there too
  const std::uint64_t apart_; // see apart()
  const std::size_t limit_;
  const std::uint64_t piece_bytes_;
  bool even_ = false; // a piece has a power of two of bytes
  bool torn_ = false;
  Open open_ = Open::none;
  unsigned table_bits_ = kFirstTableBits;
  std::size_t incoming_ = 0; // bytes that came since the age began
  std::size_t held_ = 0;
  std::size_t needed_ = 0;   // the cost of the block that was refused last
  std::uint64_t wait_ = 0;
  std::size_t objects_ = 0;
  Object* listed_ = nullptr;
  Object* first_table_[std::size_t{1} << kFirstTableBits] = {};
  Object** table_ = first_table_;
  Change first_changes_[kFirstChanges] = {};
  Change* changes_ = first_changes_;
  std::uint32_t changes_used_ = 0;
  std::uint32_t changes_room_ = kFirstChanges;
  alignas(8) std::byte log_[kLogBytes];
};

} // namespace o1
} // namespace detail
} // namespace pineforge
