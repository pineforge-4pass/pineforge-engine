#pragma once

#include <cstdint>
#include <string>

namespace pineforge::compat::pine {

// The session by which a script's limits of a day count. The order machine
// counts the fills and brings the close.
class IntradayCap {
public:
    // The opening of the session that an instant belongs to: the last one that has begun by then.
    // A comma in the hours begins another session, and what trades on a day off has one of its own.
    // The least number where no day is known.
    static std::int64_t session_day_key(std::int64_t timestamp, const std::string& session,
                                        const std::string& timezone);
};

} // namespace pineforge::compat::pine
