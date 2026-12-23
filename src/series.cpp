#include <pineforge/series.hpp>

// What a window of plain values does seldom (series.hpp declares these): built
// here once, and no longer in every file that uses a series or an average.
namespace pineforge::detail {

template class WindowValues<double>;
template class WindowValues<bool>;
template class WindowValues<int>;
template class WindowValues<std::int64_t>;

} // namespace pineforge::detail
