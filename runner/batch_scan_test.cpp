// SPDX-License-Identifier: Apache-2.0
// Framing test entry point. The Python test supplies independent reference bytes.
#include "batch.hpp"

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    using namespace pineforge::batch;
    try {
        scan(argv[2], argv[1], "", [](char, Value&&) {});
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"%s\n",error.what());
        return 1;
    }
}
