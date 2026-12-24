#pragma once
// The journal of a run: how far it has counted, and the sums over all its events.
// Included at the end of native_order.cpp, where the inside of the journal is known.
//
// The events themselves are not saved. They are there for whoever reads them, and a
// run goes on with none of them. So a journal that is loaded has let all of them go,
// and goes on with the next number.
//
// A run with orders in this book is refused: the orders of a script stand in a book
// of their own.
#include "save_engine.hpp"

#include <cstdint>
#include <limits>

namespace pineforge::save {

using RequestCore = native_order::WorkingRequestCore;
PF_SAVED(RequestCore::EventDigest, events, roots, chained, fills, count, newest);
PF_NEVER_SAVED(RequestCore::JournalStore::Chunk, "events, and a loaded run has let all of them go");
PF_SAVED_BY_HAND(RequestCore::JournalStore, end, digest, first, chunk0_base, chunks, fits, codec);
PF_SAVED_NONE(RequestCore::JournalStore, "of the events, and a loaded run has let all of them go", limit,
              commit_frames, reload_frames, extra_frames, chunk_charge, commit_payload, reload_excess, spare, filled,
              noted, unread, was_read, bound, lent, named, shown, opening, bound_at, notes, pages, data, cache,
              cache_next, fills, fills_noted, fills_unread, fill_read, has_fill, spill, codec_page,
              codec_values, codec_positions, codec_next, payload_bytes, tail_windows, tail_cache_capacities);
PF_SAVED_NONE(RequestCore::JournalStore, "of orders that a program sends; a run with these is refused", cohort_bytes,
              cohort_charge, cohort_index, cohort_directory, cohort_run, cohort_prefix, cohort_retired, issued);
PF_SAVED_NONE(RequestCore::JournalStore, "from the start", session, where, definitions, released);
PF_SAVED_NOT(RequestCore::JournalStore, work, "counts of work that tests read");
PF_SAVED_NOT(RequestCore::JournalStore, owed, "a place set aside for a fill; between two inputs none is under way");
PF_SAVED_BY_HAND(RequestCore, last_ordinal_, last_incarnation_, journal_, history_base_, retired_through_);
PF_SAVED_NOT(RequestCore, identity_, "from the start");
PF_SAVED_NOT(RequestCore, instance_, "from the start: the memory and the rules of the run");
PF_SAVED_NOT(RequestCore, live_, "a run with orders in this book is not saved yet");
PF_SAVED_NOT(RequestCore, book_spill_, "a run with orders in this book is not saved yet");
PF_SAVED_NOT(RequestCore, epoch_, "counts changes, so that an answer can be kept");
PF_SAVED_NOT(RequestCore, chain_floor_, "a run with orders in this book is not saved yet");
PF_SAVED_NOT(RequestCore, chain_floor_exact_, "a run with orders in this book is not saved yet");
PF_SAVED_NOT(RequestCore, chain_segments_, "a run with orders in this book is not saved yet");
PF_SAVED_NOT(RequestCore, issued_open_, "a run with orders in this book is not saved yet");
PF_SAVED_NOT(RequestCore, issued_count_, "a run with orders in this book is not saved yet");
PF_SAVED_NOT(RequestCore, successor_roots_, "a run with orders in this book is not saved yet");
PF_SAVED_NOT(RequestCore, receipt_store_, "a run with orders in this book is not saved yet");
PF_SAVED_NOT(RequestCore, next_cohort_handle_, "a run with orders in this book is not saved yet");
PF_SAVED_NOT(RequestCore, cohorts_, "a run with orders in this book is not saved yet");
PF_SAVED_NOT(RequestCore, cohort_receipts_, "a run with orders in this book is not saved yet");
PF_SAVED_NOT(RequestCore, cohort_receipts_base_, "a run with orders in this book is not saved yet");

void Kind<RequestCore>::write(Writer& out, const RequestCore& core) {
    const auto [last_ordinal, last_incarnation, journal, base, retired] = tie_by_hand(core);
    if (core.live_size() || !core.issued_incarnations().empty() || core.cohort_receipt_count()
        || core.group_effect_receipt_count())
        throw Refused("a program with orders of its own is not saved yet");
    if (!journal || journal->codec) throw Refused("a run with its journal in tables of its own is not saved yet");
    save::write(out, last_ordinal);
    save::write(out, last_incarnation);
    save::write(out, journal->end);
    save::write(out, journal->digest);
}

void Kind<RequestCore>::read(Reader& in, RequestCore& core) {
    core.retire_history(std::numeric_limits<std::uint64_t>::max());
    const auto [last_ordinal, last_incarnation, journal, base, retired] = tie_by_hand(core);
    if (!journal || journal->codec || base != core.history_end())
        throw Refused("the journal of the run that a state is loaded into does not let its rows go");
    save::read(in, last_ordinal);
    save::read(in, last_incarnation);
    save::read(in, journal->end);
    save::read(in, journal->digest);
    journal->first = journal->chunk0_base = journal->end;
    journal->chunks.clear();
    journal->fits = 0;
    base = core.history_end();
    retired = journal->digest.newest;
}

} // namespace pineforge::save
