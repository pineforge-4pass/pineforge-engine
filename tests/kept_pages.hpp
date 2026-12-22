// SPDX-License-Identifier: Apache-2.0
// One question for every test that compares memory which a process held. On
// Linux for ARM the engine leaves the pages of a mapped work file in the
// process until the mapping ends (include/pineforge/detail/mapped_pages.hpp).
// A process's own figure then has those pages in it, so a test prints its
// figures there and does not compare them. kept_pages.py is the same for
// Python.
#pragma once

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/utsname.h>

namespace kept_pages {

// The system is asked, not the code under test.
inline bool stay() {
    utsname host{};
    return ::uname(&host) == 0 && std::string_view(host.sysname) == "Linux"
        && std::string_view(host.machine) == "aarch64";
}

// False where kept pages are in the figures. They are printed there, with the reason.
inline bool compares_memory(const std::string& figures) {
    if (!stay()) return true;
    std::cout << "memory not compared: " << figures
              << ". On Linux for ARM the pages of a mapped work file stay in the process until the "
                 "mapping ends, so they are in these figures." << std::endl;
    return false;
}

// Bytes of the mapping at this address which this process holds now.
inline std::size_t held(const void* data) {
    std::size_t kilobytes = 0;
#if defined(__linux__)
    std::ifstream maps("/proc/self/smaps");
    const auto at = reinterpret_cast<std::uintptr_t>(data);
    bool here = false, found = false;
    for (std::string line; !found && std::getline(maps, line);) {
        std::uintptr_t first = 0, past = 0;
        char dash = 0;
        std::istringstream range(line);
        if (range >> std::hex >> first >> dash >> past && dash == '-') here = first <= at && at < past;
        else if (here && line.rfind("Rss:", 0) == 0) {
            std::istringstream(line.substr(4)) >> kilobytes;
            found = true;
        }
    }
    if (!found) throw std::runtime_error("NOT COMPARED mapping absent/present");
#else
    (void)data;
#endif
    return kilobytes * 1024;
}

} // namespace kept_pages
