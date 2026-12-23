// Where the last used objects of a store lie in plain memory.
//
// A store that keeps objects there (src/detail/o1_plain.hpp) fills this table and
// keeps it right. So a few bytes of them are read or changed without a call. Every
// other store leaves it empty, and then nothing is near.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace pineforge {
namespace detail {
namespace o1 {

// One piece of an object. All pieces of a store have the same length.
struct NearPiece {
  // changed: the open transaction knows what was here before
  enum class Mark : std::uint8_t { none = 0, changed = 64, leaving = 128 };

  std::byte* bytes = nullptr; // null: it is zero, or only the backing has it
  std::uint32_t room = 0;     // bytes of the block; behind them the piece is zero
  std::uint16_t age = 0;      // when it was used last
  bool filed = false;         // the backing has the same bytes
  Mark mark = Mark::none;
};

struct NearObject {
  std::uint64_t id = 0;
  std::uint64_t size = 0;
  NearPiece* pieces = nullptr;
  std::uint32_t places = 0; // length of that list
  std::uint16_t age = 0;
  std::uint8_t align = 0;   // as a power of two
  std::uint8_t state = 0;
};

struct Near {
  static constexpr std::size_t kObjects = 32;
  static constexpr std::size_t kSmall = 256; // a write up to here keeps its old bytes in the log
  static constexpr std::uint8_t kAny = 128;

  // Stands in the log behind the old bytes of a small write.
  struct Old {
    NearObject* object;
    std::uint32_t chunk;
    std::uint16_t within;
    std::uint16_t count;
  };

  NearObject* recent[kObjects] = {}; // each at its number modulo the length, none released
  std::uint64_t mask = 0;            // these bits of an offset lie inside a piece
  std::uint32_t shift = 0;           // the bits above are the number of the piece
  std::uint32_t log_left = 0;        // bytes that the open transaction's log still takes
  std::byte* log = nullptr;          // where the next ones go
  std::uint16_t age = 0;             // what is used now gets it
  // A change has nothing to keep for a rollback when the object's state or the
  // piece's mark has one of these bits. kAny: no change has.
  std::uint8_t free = 0;

  NearObject* find(std::uint64_t id) const noexcept {
    NearObject* o = recent[id % kObjects];
    return o && o->id == id ? o : nullptr;
  }

  // False: not all of these bytes are near, and nothing was done.
  bool read(std::uint64_t id, std::uint64_t off, void* dst, std::size_t n) const noexcept {
    const NearObject* o = find(id);
    NearPiece* p = o ? piece(*o, off, n) : nullptr;
    if (!p) return false;
    p->age = age;
    std::memcpy(dst, p->bytes + (off & mask), n);
    return true;
  }

  // The same, or the old bytes can't be kept here.
  bool write(std::uint64_t id, std::uint64_t off, const void* src, std::size_t n) noexcept {
    NearObject* o = find(id);
    NearPiece* p = o ? piece(*o, off, n) : nullptr;
    if (!p) return false;
    if (((o->state | static_cast<std::uint8_t>(p->mark) | kAny) & free) == 0) {
      if (!log_takes(n)) return false;
      keep(*o, off >> shift, off & mask, n);
    }
    p->filed = false;
    p->age = age;
    std::memcpy(p->bytes + (off & mask), src, n);
    return true;
  }

  static std::size_t rounded(std::size_t n) noexcept { return (n + 7) / 8 * 8; }
  bool log_takes(std::size_t n) const noexcept {
    return n <= kSmall && rounded(n) + sizeof(Old) <= log_left;
  }
  // Puts what a small write is about to change into the log.
  void keep(NearObject& o, std::uint64_t chunk, std::uint64_t within, std::size_t n) noexcept {
    std::memcpy(log, o.pieces[chunk].bytes + within, n);
    const Old old{&o, static_cast<std::uint32_t>(chunk), static_cast<std::uint16_t>(within),
                  static_cast<std::uint16_t>(n)};
    std::memcpy(log + rounded(n), &old, sizeof old);
    log += rounded(n) + sizeof old;
    log_left -= static_cast<std::uint32_t>(rounded(n) + sizeof old);
  }

  // The store refuses changes from now on, so none may go past it.
  void refuse_changes() noexcept {
    free = 0;
    log_left = 0;
  }

 private:
  // The piece whose block has all of these bytes, or null.
  NearPiece* piece(const NearObject& o, std::uint64_t off, std::size_t n) const noexcept {
    const std::uint64_t chunk = off >> shift;
    if (n == 0 || chunk >= o.places || off + n > o.size) return nullptr;
    NearPiece& p = o.pieces[chunk];
    return (off & mask) + n <= p.room ? &p : nullptr;
  }
};

} // namespace o1
} // namespace detail
} // namespace pineforge
