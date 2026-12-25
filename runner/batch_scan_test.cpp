// SPDX-License-Identifier: Apache-2.0
// Framing test entry point. The Python test supplies independent reference bytes.
#include "batch.hpp"

int main(int argc, char** argv) {
    if (argc != 2 && argc != 3) return 2;
    using namespace pineforge::batch;
    try {
        if (argc == 2) {
            // Read as a symbol's record is, and then as an index is, which names nothing twice.
            const auto text = read_file(argv[1]);
            for (const bool unique : {false, true}) std::puts(parse(text, unique).dump().c_str());
            return 0;
        }
        scan(argv[2], argv[1], "", [](char, Value&&) {});
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"%s\n",error.what());
        return 1;
    }
}
