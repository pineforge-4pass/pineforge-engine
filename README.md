# PineForge

PineForge is an open source C++17 engine for deterministic backtests and forward
execution. Two runs with the same inputs produce bit-identical trade lists. The
native kernel handles order matching, fills, positions and reports. Use
[`NativeStrategyHost`](include/pineforge/native_host.hpp) from C++ or the
[native C API](include/pineforge/native_c_api.h) to drive the kernel directly.

For Pine Script, [PineForge codegen][codegen] translates the script into C++.
The generated strategy calls the Pine adapter, which maps Pine and TradingView
behavior onto the native kernel. The adapter lives in
[`src/source/`](src/source/) and [`src/compat/pine/`](src/compat/pine/).
Use matching engine and codegen versions, including any prerelease suffix.
Regenerate the C++ and relink the strategy when changing versions.
A compiled strategy can run again on the same handle with new inputs, without recompiling.

## See a backtest

The quickest way needs only Docker, on Linux, a Mac or Windows. The page of our
[ready image][image] starts with a block to copy that runs an example, and goes on
with your own Pine script.

From source, on Linux with git, CMake, a C++ compiler and Python 3
([versions](#build-and-test-from-source)):

```sh
git clone https://github.com/pineforge-4pass/pineforge-engine.git
cd pineforge-engine
bash tutorial/run.sh
```

This builds the engine and our example strategy, and runs it on a week of
15-minute Bitcoin prices. It prints the number of trades, the wins and losses, the
net profit and the largest drawdown. The [tutorial](tutorial/README.md) goes on
from there.

## Release and C ABI

The current release is the version named in [`VERSION`](VERSION). See the [changelog](CHANGELOG.md)
for release notes and [Releases][releases] for downloads.

This source tree defines **`PF_ABI_VERSION` 10** in
[`include/pineforge/pineforge.h`](include/pineforge/pineforge.h). Rebuild
strategy libraries against these headers: the old host-sized intent is rejected.
Before running a compiled strategy, check that its `pf_abi_version()`
matches the header used to build the calling program. This module version is
separate from the native C host API version, `PF_NATIVE_API_VERSION` in
[`include/pineforge/native_c_api.h`](include/pineforge/native_c_api.h).
See [ABI stability](docs/pages/abi-stability.md) and the
[public contract](docs/pages/public-contract.md) for compatibility rules.

## Build and test from source

Supported platforms are Linux x86_64 and arm64. Use CMake 3.20 or newer for the
commands below, a C++17 compiler whose standard library has floating-point
`std::to_chars` and `std::from_chars` (libstdc++ from GCC 11 or later, or libc++
20 or later), and Python 3 for tests. CMake looks for Eigen 3.3 or newer and
downloads Eigen if needed. On Debian and Ubuntu, the tests also need `tzdata-legacy`.

From the repository root:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DPINEFORGE_BUILD_TESTS=ON
cmake --build build -j 4
ctest --test-dir build --output-on-failure --no-tests=error
```

The configure and build options come from
[`CMakeLists.txt`](CMakeLists.txt) and the [CI workflows][ci].
[`scripts/ci_verify.py`](scripts/ci_verify.py) also drives CTest, prepares ABI
test inputs and checks the installed CMake package. See the [CI guide](docs/ci.md)
for its profiles and for tests that require additional inputs.

The installed CMake package exports `PineForge::kernel` for the native kernel
and `PineForge::pineforge` for the full library, including the Pine adapter in
the default build. See [CMake integration](docs/pages/integration-cmake.md) for
example consumers.

## Documentation

- [Install guide](docs/pages/install.md) for prebuilt packages and source builds.
- [Getting started](docs/pages/getting-started.md) and the
  [native engine guide](docs/pages/native-engine.md) for host integration.
- [Pine Script to native C++](docs/pages/pine-to-native.md) for the Pine bridge.
- [API reference](https://cdocs.pineforge.dev) and its
  [source pages](docs/pages/index.md) for the C and C++ interfaces and examples.
- [Contributing](CONTRIBUTING.md) for development and reporting bugs.
- A question, a wrong result or a wish: [write to us][questions].

PineForge Engine is licensed under [Apache 2.0](LICENSE).
See [NOTICE](NOTICE) for third party notices.

[codegen]: https://github.com/pineforge-4pass/pineforge-codegen-oss
[releases]: https://github.com/pineforge-4pass/pineforge-engine/releases
[ci]: .github/workflows/ci-post.yml
[image]: https://github.com/pineforge-4pass/pineforge-release#see-a-backtest
[questions]: https://github.com/pineforge-4pass/pineforge-engine/issues/new/choose
