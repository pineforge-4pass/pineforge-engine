// SPDX-License-Identifier: Apache-2.0
// Gives back the pages of a mapped work file. On Linux for ARM they stay in
// the process, on every other machine they leave it. On both, a later write
// through the same address is in the file.
#include "kept_pages.hpp"
#include <pineforge/detail/mapped_pages.hpp>
#include <pineforge/detail/scratch_file.hpp>

#include <cstddef>
#include <cstring>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

namespace {
void require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}
} // namespace

int main() try {
    constexpr std::size_t bytes = 4 * 1024 * 1024;
    pineforge::detail::ScratchFile file;
    file.open("give-back");
    file.ensure_size(bytes);
    void* rows = file.map_report_rows(bytes);
    std::memset(rows, 1, bytes);
    const auto written = kept_pages::held(rows);
    const bool accepted = pineforge::detail::give_back_pages(rows, bytes);
    const auto after = kept_pages::held(rows);

    const bool stay = kept_pages::stay();
    const std::size_t expected = stay ? bytes : 0;
    std::cout << (stay ? "Linux for ARM, the pages stay: " : "the pages leave the process: ")
              << written << " bytes held once written, " << after << " after the give-back, expected "
              << expected << std::endl;
    require(written == bytes, "NOT COMPARED: not every written page is in the process");
    require(accepted, "the system refused");
    require(after == expected, "another part of the mapping is in the process");

    std::memset(rows, 2, bytes);
    std::vector<unsigned char> stored(bytes);
    require(::pread(file.descriptor(), stored.data(), bytes, 0) == static_cast<ssize_t>(bytes),
            "the file is short");
    require(stored == std::vector<unsigned char>(bytes, 2), "the second write is not in the file");
    require(::munmap(rows, bytes) == 0, "unmap failed");
    return 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
