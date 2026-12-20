#pragma once

#include "../src/native_execution_consumer.hpp"
#include <pineforge/detail/scratch_file.hpp>

#include <memory>
#include <sys/stat.h>
#include <vector>

namespace book_spill_fixture {

// Only the submit that crosses the resident bound opens the book's stores.
// Give those extents their own ordinary run backing: truncating the host's
// shared descriptor would also damage its journal and report. A zero cache
// budget makes the first write physical and the subsequent read miss.
template<class Submit>
std::vector<int> capture(const pineforge::BacktestEngine& host, Submit submit) {
    const auto& book = pineforge::NativeExecutionConsumer::bound(host).request_core();
    const bool before = book.book_spilled();
    auto run = std::make_shared<pineforge::detail::ScratchRun>(0);
    const pineforge::detail::ScratchRun::Scope scope(run);
    submit();
    const int fd = run->descriptor(false);
    struct stat status{};
    if (before || !book.book_spilled() || fd < 0 || ::fstat(fd, &status) != 0
        || !S_ISREG(status.st_mode) || status.st_nlink != 0 || status.st_size <= 0)
        return {};
    // The live book retains the backing, including for post-run C queries.
    return {fd};
}

} // namespace book_spill_fixture
