// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <dlfcn.h>
#include <filesystem>
#include <stdexcept>
#include <string>

namespace pineforge::runner {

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
