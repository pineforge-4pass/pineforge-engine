# Getting Started {#getting_started}

@tableofcontents

A minimal end-to-end build, install, and link.

## Prerequisites

| Requirement | Minimum | Notes |
| --- | --- | --- |
| CMake | 3.16 | `ctest --test-dir` below needs 3.20. |
| C++ compiler | libstdc++ from GCC 11, or libc++ 20 | C++17 with floating-point `std::to_chars` and `std::from_chars`. |
| Eigen | 3.3+ | If no suitable system install is found, CMake fetches Eigen 3.4.0 and rejects the archive if its SHA-256 does not match the pinned value. |
| Python | 3 | For [the tests](#getting_started_tests) and the tutorial. |

On Debian and Ubuntu these commands bring what is missing:

```bash
sudo apt-get update
sudo apt-get install -y git cmake g++ python3
```

## Build

```bash
git clone --branch v2.0.2 --depth 1 https://github.com/pineforge-4pass/pineforge-engine.git
cd pineforge-engine
cmake -B build -DCMAKE_BUILD_TYPE=Release -DPINEFORGE_BUILD_TESTS=OFF
cmake --build build -j 4
```

This is PineForge 2.0.2, the newest release. Leave `--branch v2.0.2` in: without it you get
`main`, which holds what the next version will be, and not what we have released.

`-j 4` starts four compilers at once. Take a larger number on a machine with more
processors. GCC prints warnings on the way; the build is good when it ends without an
error.

## Install

```bash
sudo cmake --install build --prefix /usr/local
```

This installs:

- `lib/libpineforge.a` — the static runtime (kernel + Pine adapter)
- `lib/libpineforge_kernel.a` — the kernel alone (`PineForge::kernel`)
- `include/pineforge/*.hpp` — the C++ headers: the kernel / native API
  (`native_host.hpp`, `native_run_spec.hpp`, `native_order.hpp`,
  `native_toolkit.hpp`) and internal ones; `source/` and `compat/pine/` hold
  the Pine adapter's
- `include/pineforge/pineforge.h` — **the public C ABI**, with
  `native_c_api.h` (the C native-host API it includes)
- `include/pineforge/version.h` — generated version macros
- `lib/cmake/PineForge/PineForge{Config,Targets,ConfigVersion}.cmake`
- `bin/pineforge-run` — runs a compiled strategy over a price file; its helpers
  lie beside it
- Eigen's headers and its CMake package, if CMake had to fetch them

After install, downstream CMake projects can pick the runtime up with a
single `find_package(PineForge)` call — see
[CMake integration](@ref integration_cmake).

## A first program

Save this as `hello.c`:

```c
#include <pineforge/pineforge.h>
#include <stdio.h>

int main(void) {
    pf_version_t v = pf_version_get();
    printf("PineForge %d.%d.%d (%s)\n",
           v.major, v.minor, v.patch,
           v.commit_sha[0] ? v.commit_sha : "unknown");
    return 0;
}
```

Compile and run:

```bash
cc hello.c -lpineforge -lstdc++ -lm -o hello   # macOS: -lc++ for -lstdc++
./hello
# PineForge <version> (<sha>)
```

That's it — you have a working install. Next steps:

- **[Lessons](@ref lessons)** — with the ready image: your own bars, your own strategy, and live
- **[Lifecycle](@ref lifecycle)** — handle ownership and report freeing
- **[Historical to realtime streaming](@ref streaming)** — preserve state while switching feeds
- **[Tutorial: MACD](@ref tutorial_macd)** — full backtest walkthrough
- **[FFI from Python](@ref ffi_python)** — calling the runtime via ctypes

**Which market is your file from?** [Say which market it is](https://github.com/pineforge-4pass/pineforge-release#say-which-market-it-is)
before you run a price file of your own. Until you do, a run takes every file for a coin
that trades round the clock. A future's or a share's days, weeks and months can then be
wrong, and beside a second price file too early.

## Run the tests {#getting_started_tests}

The test suite is more than two thousand programs of its own. Building them takes more
than an hour on four processors. Some tests need more packages: `ninja-build`,
`python3-pytest`, `jq` and `strace`, and on Debian 13, on Ubuntu 24.04 and on newer ones
`tzdata-legacy`; older ones have its files in `tzdata`. One test also needs CMake's list
of the compile commands. In the folder of the engine:

```bash
sudo apt-get install -y ninja-build python3-pytest jq strace
sudo apt-get install -y tzdata-legacy      # Debian 13, Ubuntu 24.04 and newer
cmake -B build -DPINEFORGE_BUILD_TESTS=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build -j 4
ctest --test-dir build -j 4 --output-on-failure
```

All configured tests should pass. The suite includes integration, ABI,
timeframe, broker, and continuous-stream lifecycle coverage.
