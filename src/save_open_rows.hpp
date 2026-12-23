#pragma once
// The rows that a report shows for the open lots. Included at the end of
// engine_report.cpp, where the marks of the lots are known. The rows themselves are
// built from the lots whenever somebody reads them.
#include "save_engine.hpp"

#include <memory>
#include <type_traits>
#include <utility>

namespace pineforge::save {

PF_SAVED(ClosedLotExcursion, favorable, adverse);
PF_SAVED_BY_HAND(OpenReportRowSource::OwnedExcursions, values);
PF_SAVED_BY_HAND(OpenReportRowSource::OwnedExcursions::Mark, incarnation, excursion, sampled_max_runup_pct,
                 sampled_max_drawdown_pct);
PF_SAVED_BY_HAND(detail::StreamActions::State, rows, text);
PF_SAVED_NONE(detail::StreamActions::State, "the memory of the run", bytes, directory, policy);

void write_open_rows(Writer& out, const OpenReportRowSource& rows) {
    each_member(rows, [&out](const auto& member) { save::write(out, member); });
    const auto& marks = std::get<0>(tie_by_hand(rows));
    const std::size_t count = marks ? marks->values.size() : 0;
    out.count(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto mark = marks->values[i];
        save::write(out, mark.incarnation);
        save::write(out, mark.excursion);
        save::write(out, mark.sampled_max_runup_pct);
        save::write(out, mark.sampled_max_drawdown_pct);
    }
}

void read_open_rows(Reader& in, OpenReportRowSource& rows, const std::string& directory) {
    rows.clear();
    each_member(rows, [&in](auto& member) { save::read(in, member); });
    auto& marks = std::get<0>(tie_by_hand(rows));
    using Marks = std::remove_const_t<typename std::remove_reference_t<decltype(marks)>::element_type>;
    auto own = std::make_shared<Marks>();
    own->values.set_directory(directory);
    for (std::size_t left = in.count(); left; --left) {
        std::decay_t<decltype(own->values[0])> mark{};
        save::read(in, mark.incarnation);
        save::read(in, mark.excursion);
        save::read(in, mark.sampled_max_runup_pct);
        save::read(in, mark.sampled_max_drawdown_pct);
        own->values.push_back(mark);
    }
    if (own->values.size()) marks = std::move(own);
}

} // namespace pineforge::save
