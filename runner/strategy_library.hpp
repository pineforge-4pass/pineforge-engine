// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <dlfcn.h>
#include <filesystem>
#include <stdexcept>
#include <string>

namespace pineforge::runner {

// What to do about a library that another version of PineForge built. docker/run_json.py has the same words.
inline constexpr char compile_again[] = ": the strategy's library was built with another version of PineForge than this "
                                        "program. Compile the script again with this version";
// The same behind both numbers, for a live run. Its ledger belongs to one library.
inline std::string other_version(long long module, long long runtime) {
    return ": module=" + std::to_string(module) + " runtime=" + std::to_string(runtime) + compile_again
        + " and give the run a new --ledger";
}

template<class Function>
Function lookup(void* module, const char* name) {
    return reinterpret_cast<Function>(dlsym(module, name));
}

class Library {
    void* handle_;
public:
    // A name without a folder is a file in the current one. The loader alone would look for it in the system's folders.
    explicit Library(const std::string& path)
        : handle_(dlopen(std::filesystem::absolute(path).c_str(), RTLD_NOW | RTLD_LOCAL)) {
        if (!handle_) throw std::runtime_error(dlerror());
    }
    Library(const Library&) = delete;
    Library& operator=(const Library&) = delete;
    ~Library() { dlclose(handle_); }

    template<class F> F optional(const char* name) const { return lookup<F>(handle_, name); }
    template<class F> F require(const char* name) const {
        auto fn = optional<F>(name);
        if (!fn) throw std::runtime_error(std::string("the strategy library has no ") + name);
        return fn;
    }
};
} // namespace pineforge::runner
