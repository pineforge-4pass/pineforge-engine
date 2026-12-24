#pragma once

#include <pineforge/run_failure.hpp>

#include <cstdint>
#include <stdexcept>
#include <string>
#include <system_error>

namespace pineforge::detail {

// Closed vocabulary: layout and cohort capacity labels are not byte regions.
enum class ScratchResource : std::uint32_t {
    layout = 0,
    sequence_data,
    sequence_index,
    erased_data,
    erased_index,
    consumed_data,
    consumed_index,
    exit_rank,
    successor_roots,
    cohort,
    cohort_ids_total,
    cohort_orders_live,
};

inline const char* scratch_resource_name(ScratchResource resource) noexcept {
    switch (resource) {
    case ScratchResource::layout: return "layout";
    case ScratchResource::sequence_data: return "sequence_data";
    case ScratchResource::sequence_index: return "sequence_index";
    case ScratchResource::erased_data: return "erased_data";
    case ScratchResource::erased_index: return "erased_index";
    case ScratchResource::consumed_data: return "consumed_data";
    case ScratchResource::consumed_index: return "consumed_index";
    case ScratchResource::cohort: return "cohort";
    case ScratchResource::exit_rank: return "exit_rank";
    case ScratchResource::successor_roots: return "successor_roots";
    case ScratchResource::cohort_ids_total: return "cohort_ids_total";
    case ScratchResource::cohort_orders_live: return "cohort_orders_live";
    }
    return "layout";
}

// Locale-independent decimal grouping, shared by all count refusals.
inline std::string scratch_limit_number(std::uint64_t limit) {
    char digits[26]; // 20 decimal digits and six separators fit.
    auto* end = digits + sizeof digits;
    auto* at = end;
    unsigned group = 0;
    do {
        if (group == 3) {
            *--at = ',';
            group = 0;
        }
        *--at = static_cast<char>('0' + limit % 10);
        limit /= 10;
        ++group;
    } while (limit != 0);
    return {at, end};
}

inline std::string scratch_limit_message(const char* prefix, std::uint64_t limit,
                                        const char* suffix) {
    std::string message(prefix);
    message += scratch_limit_number(limit);
    message += suffix;
    return message;
}

inline std::string scratch_resident_cohort_limit_message(std::uint64_t limit) {
    return scratch_limit_message("more than ", limit,
        " order ids active at once (placed and not yet closed or cancelled); "
        "close or cancel orders sooner, or reuse ids");
}

inline std::string scratch_object_limit_message(std::uint64_t limit,
                                               std::uint64_t live) {
    std::string message = scratch_limit_message("more than ", limit,
        " store objects live at once; ");
    message += scratch_limit_number(limit);
    message += " is the most allowed in this store; attempted live count ";
    message += scratch_limit_number(live);
    return message;
}

class ScratchCapacityError final : public std::runtime_error, public RunFailureInfo {
public:
    explicit ScratchCapacityError(ScratchResource resource,
                                  const char* operation = "scratch capacity exceeded")
        : std::runtime_error(operation),
          RunFailureInfo(RunFailureCode::scratch_capacity_exceeded,
                         {{"resource", scratch_resource_name(resource)}}) {}
    ScratchCapacityError(ScratchResource resource, const std::string& message)
        : std::runtime_error(message),
          RunFailureInfo(RunFailureCode::scratch_capacity_exceeded,
                         {{"resource", scratch_resource_name(resource)}}) {}
};

// Preserve errno and the existing system_error English; only table scratch
// failures use this code. The report sink retains report_sink_failed.
class AuxiliaryScratchIoError final : public std::system_error, public RunFailureInfo {
public:
    AuxiliaryScratchIoError(int error, const char* operation)
        : std::system_error(error, std::generic_category(), operation),
          RunFailureInfo(RunFailureCode::scratch_io_failed, {}) {}
    explicit AuxiliaryScratchIoError(const std::system_error& error)
        : std::system_error(error),
          RunFailureInfo(RunFailureCode::scratch_io_failed, {}) {}
};

[[noreturn]] inline void raise_scratch_io_error(int error, const char* operation) {
    throw AuxiliaryScratchIoError(error, operation);
}

} // namespace pineforge::detail
