#pragma once

#include <pineforge/source/pine_adapter.hpp>

namespace cohort_fixture {
// Use the existing record codec without installing a table in the adapter.
struct FactsTag { friend auto facts_type(FactsTag); };
template<class Tag, class T> struct Access {
    friend auto facts_type(Tag) { return T{}; }
};
template struct Access<FactsTag, pineforge::source::PineExecutionAdapter::CohortFacts>;
using Facts = decltype(facts_type(FactsTag{}));
using Table = pineforge::detail::DiskResidentIdTable<Facts>;
} // namespace cohort_fixture
