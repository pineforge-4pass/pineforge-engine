#pragma once

#include <cstdint>
#include <string>

namespace pineforge::compat::pine {

// The day by which a script's limit of filled orders counts. The order machine
// counts the fills and brings the close.
class IntradayCap {
public:
    struct DayCursor {
        std::uint64_t generation = 0;
        std::int64_t from = 0, until = 0, key = 0;
        // Whether the kept day answers for this time. A listed date goes ahead of it.
        bool holds(std::int64_t timestamp) const noexcept;
    };
    // The session that an instant belongs to by the hours. session.isfirstbar asks here, and so do
    // the daily limits on a date that the hours leave out. `day` keeps the last answer.
    static std::int64_t session_day_key(std::int64_t timestamp, const std::string& session,
                                        const std::string& timezone, DayCursor* day = nullptr);
private:
    static std::int64_t exchange_day_key(std::int64_t timestamp_ms, const std::string& timezone);
};

} // namespace pineforge::compat::pine
