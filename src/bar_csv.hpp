#pragma once

#include <pineforge/bar_csv.h>

namespace pineforge {

// The one reader of bars from CSV text: pf_bar_csv_read_v1, for callers inside this repository.
int read_bar_csv(pf_bar_csv_v1& piece) noexcept;

} // namespace pineforge
