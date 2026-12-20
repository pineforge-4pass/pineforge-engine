#include <pineforge/compat/pine/market_admission.hpp>

namespace pineforge::compat::pine {

int last_rejected_command_bar(const admission::Journal& journal) {
    return journal.last_rejected_command_bar();
}

} // namespace pineforge::compat::pine
