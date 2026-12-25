#pragma once
// With the checkers for addresses and undefined behaviour the tests of the saved state take ten
// times as long and more. The checkers look at the code and not at the numbers, so every fourth
// place is enough for them. Whether a test has met all that it is played for is asked without them.
#include <cstddef>

namespace saved_test {

#if defined(__SANITIZE_ADDRESS__)
inline constexpr std::size_t kThin = 4;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
inline constexpr std::size_t kThin = 4;
#else
inline constexpr std::size_t kThin = 1;
#endif
#else
inline constexpr std::size_t kThin = 1;
#endif

} // namespace saved_test
