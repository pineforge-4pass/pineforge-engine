#pragma once
// What a run keeps beside its driver, in windows of bounded memory. Included at the
// end of native_execution_consumer.cpp, where the inside of them is known. Between
// two inputs nearly all of them are empty. What is left are the warnings and the
// mark of whoever reads the orders.
#include "save_engine.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace pineforge::save {

PF_SAVED(detail::LateEnds, timeframe, first, last, days, told);
PF_SAVED(order_machine::Unpaid, needed, free);
PF_SAVED(detail::UnpaidEntries, asked, count, told_asked, told, first_bar_ms, first);
PF_SAVED(detail::SmallEntries, count, told, first_bar_ms, quantity, smallest);

using Windows = detail::NativeExecutionWindows;
PF_SAVED_BY_HAND(Windows, order_reader, warnings, late_ends, unpaid, small, digest, turn, first_notification);
PF_NEVER_SAVED(detail::ReportDigest, "kept from one report to the next, and the first one behind a load begins it");
PF_NEVER_SAVED(detail::NativeTurn, "where a program stands at a fill, and each input begins without one");
PF_SAVED_NOT(Windows, past_days, "worked out from the settings for the day of the next bar");
PF_SAVED_NOT(Windows, notifications, "empty between two inputs; a run with one is refused");
PF_SAVED_NOT(Windows, provenance, "empty between two inputs; a run with one is refused");
PF_SAVED_NOT(Windows, drivers, "a run that keeps its whole journal is refused");
PF_SAVED_NOT(Windows, accounts, "a run that keeps its whole journal is refused");
PF_SAVED_NOT(Windows, due, "of orders that a program sends; a run with these is refused");
PF_SAVED_NOT(Windows, group_due, "of orders that a program sends; a run with these is refused");
PF_SAVED_NOT(Windows, seeds, "of orders that a program sends; a run with these is refused");
PF_SAVED_NOT(Windows, projection, "a program with series of other timeframes is refused");
PF_SAVED_NOT(Windows, projection_tail, "a program with series of other timeframes is refused");
PF_SAVED_NOT(Windows, delivered_file, "a program with series of other timeframes is refused");
PF_SAVED_NOT(Windows, delivered_tail, "a program with series of other timeframes is refused");
PF_SAVED_NOT(Windows, ranges, "a program with series of other timeframes is refused");
PF_SAVED_NOT(Windows, feeds, "a program with series of other timeframes is refused");
PF_SAVED_NOT(Windows, series, "a program with series of other timeframes is refused");
PF_SAVED_NOT(Windows, resident_series, "a program with series of other timeframes is refused");
PF_SAVED_NOT(Windows, series_calendar, "a program with series of other timeframes is refused");
PF_SAVED_NOT(Windows, auxiliary, "a program with series of other timeframes is refused");
PF_SAVED_NOT(Windows, auxiliary_base, "a program with series of other timeframes is refused");
PF_SAVED_NOT(Windows, last_auxiliary_ms, "a program with series of other timeframes is refused");
PF_SAVED_NOT(Windows, reads_auxiliary, "a program with series of other timeframes is refused");
PF_SAVED_NOT(Windows, fill_work, "counts of work that tests read");
PF_SAVED_NOT(Windows, opening_calls, "a count of work that tests read");
PF_SAVED_NOT(Windows, scratch, "the memory of the run");
PF_SAVED_NOT(Windows, script, "the memory of the run");
PF_SAVED_BY_HAND(detail::OrderReadback, acknowledged, retired);
PF_SAVED_NOT(detail::OrderReadback, pending, "empty between two inputs; a run with one is refused");
PF_SAVED_NOT(detail::OrderReadback, published, "empty between two inputs; a run with one is refused");
PF_SAVED_NOT(detail::OrderReadback, earlier, "about events that a loaded run has let go");
PF_SAVED_NOT(detail::OrderReadback, receipts, "about events that a loaded run has let go");
PF_SAVED_NOT(detail::OrderReadback, retired_receipts, "about events that a loaded run has let go");
PF_SAVED_BY_HAND(detail::NativeWarnings::Record, site, key, object, end);
PF_SAVED_BY_HAND(detail::NativeWarnings, records_, data_);
PF_SAVED_NOT(detail::NativeWarnings, tail_, "made again as the warnings come in");
PF_SAVED_NOT(detail::NativeWarnings, prefix_, "made again as the warnings come in");
PF_SAVED_NOT(detail::NativeWarnings, end_, "made again as the warnings come in");
PF_SAVED_NOT(detail::NativeWarnings, size_, "made again as the warnings come in");
PF_SAVED_NOT(detail::NativeWarnings, pending_, "made again as the warnings come in");
PF_SAVED_NOT(detail::NativeWarnings, published_, "made again as the warnings come in");
PF_SAVED_NOT(detail::NativeWarnings, latest_, "made again as the warnings come in");
PF_SAVED_NOT(detail::NativeWarnings, files_, "made again as the warnings come in");
PF_SAVED_NOT(detail::NativeWarnings, opened_, "made again as the warnings come in");
PF_SAVED_NOT(detail::NativeWarnings, next_, "made again as the warnings come in");
PF_SAVED_NOT(detail::NativeWarnings, directory_, "the memory of the run");

// A warning lies there as it is shown: {"args":…,"code":"…"}. Its arguments are what
// stands between the two.
void Kind<detail::NativeExecutionWindows>::write(Writer& out, const detail::NativeExecutionWindows& windows) {
    const auto& reader = windows.order_reader;
    if (windows.notifications.count || windows.provenance.count || !reader.pending.empty()
        || !reader.published.empty())
        throw Refused("a run is saved between two inputs, and here one is under way");
    if (windows.drivers.count || windows.accounts.count)
        throw Refused("a run that keeps its whole journal is not saved yet");
    if (windows.series_count() || windows.auxiliary_base || windows.auxiliary.count)
        throw Refused("a program with series of other timeframes is not saved yet");
    save::write(out, reader.acknowledged);

    const auto [records, texts] = tie_by_hand(windows.warnings);
    out.count(records.size());
    for (std::size_t i = 0; i < records.size(); ++i) {
        const auto row = records[i];
        std::string text(static_cast<std::size_t>(row.end - row.key), '\0');
        texts.read(row.key, text.data(), text.size());
        const auto code = std::string_view(text).substr(0, static_cast<std::size_t>(row.object - row.key));
        const std::string begin = "{\"args\":", end = ",\"code\":\"" + std::string(code) + "\"}";
        const auto shown = std::string_view(text).substr(code.size());
        if (shown.size() < begin.size() + end.size() || shown.substr(0, begin.size()) != begin
            || shown.substr(shown.size() - end.size()) != end)
            throw Refused("a warning of the run has a name that can't be saved");
        out.number(static_cast<std::int64_t>(row.site));
        out.text(code);
        out.text(shown.substr(begin.size(), shown.size() - begin.size() - end.size()));
    }
    save::write(out, windows.late_ends);
    save::write(out, windows.unpaid);
    save::write(out, windows.small);
}

void Kind<detail::NativeExecutionWindows>::read(Reader& in, detail::NativeExecutionWindows& windows) {
    auto& reader = windows.order_reader;
    reader.clear();
    save::read(in, reader.acknowledged);
    reader.retired = reader.acknowledged.value_or(0);
    for (std::size_t left = in.count(); left; --left) {
        const auto site = static_cast<int>(in.number<std::int64_t>());
        const std::string code(in.text());
        const std::string arguments(in.text());
        windows.warnings.add(site, code, [&arguments](const auto& write) { write(arguments); });
    }
    windows.warnings.finish();
    save::read(in, windows.late_ends);
    save::read(in, windows.unpaid);
    save::read(in, windows.small);
    // What was kept of the last point belongs to the bar that began this run.
    windows.digest.reset();
    windows.turn.reset();
    windows.first_notification = 0;
}

} // namespace pineforge::save
