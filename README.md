> [!IMPORTANT]
> **The public test corpus is closed. Reason: TradingView's Terms of Use.**
>
> **Check PineForge with your own strategy instead:** run it in your TradingView account, export the list of trades (a paid plan can), run the same strategy in PineForge, and compare the two, trade by trade.

# PineForge

PineForge is an open source C++17 engine for deterministic backtests and forward
execution. Two runs with the same inputs produce bit-identical trade lists. The
native kernel handles order matching, fills, positions and reports. Its rules for
orders are on the page [The order machine](docs/order-machine.md). Use
[`NativeStrategyHost`](include/pineforge/native_host.hpp) from C++ or the
[native C API](include/pineforge/native_c_api.h) to drive the kernel directly.

For Pine Script, [PineForge codegen][codegen] translates the script into C++.
The generated strategy calls the Pine adapter, which maps Pine and TradingView
behavior onto the native kernel. The adapter lives in
[`src/source/`](src/source/).
Use matching engine and codegen versions, including any prerelease suffix.
Regenerate the C++ and relink the strategy when changing versions.
A compiled strategy can run again on the same handle with new inputs, without recompiling.

## See a backtest

The quickest way needs only Docker, on Linux, a Mac or Windows. The page of our
[ready image][image] starts with a block to copy that runs an example, and goes on
with your own Pine script.

Without Docker, follow
[Run a strategy on Linux without Docker](docs/pages/linux-without-docker.md) or
[Run a strategy on a Mac without Docker](docs/pages/mac-without-docker.md).

From source, on Linux with git, CMake, a C++ compiler and Python 3
([versions](#build-and-test-from-source)). On Debian and Ubuntu these two lines bring them:

```sh
sudo apt-get update
sudo apt-get install -y git cmake g++ python3
```

Then:

```sh
git clone --branch v2.0.2 --depth 1 https://github.com/pineforge-4pass/pineforge-engine.git
cd pineforge-engine
bash tutorial/run.sh
```

This builds PineForge 2.0.2, the newest release, and our example strategy, and runs
it on a week of 15-minute Bitcoin prices. It prints the number of trades, the wins
and losses, the net profit and the largest drawdown. The
[tutorial](https://github.com/pineforge-4pass/pineforge-engine/blob/v2.0.2/tutorial/README.md)
goes on from there. Leave `--branch v2.0.2` in: without it you get `main`, which holds
what the next version will be, and not what we have released.

**Which market is your file from?** [Say which market it is](https://github.com/pineforge-4pass/pineforge-release#say-which-market-it-is)
before you run a file of your own. The prices here are those of a coin that
trades round the clock, and a run takes every file for one until you say
otherwise. A future's or a share's days, weeks and months can then be wrong, and
beside a second price file too early.

## Validation scoreboard

**We ran more than 1,000 strategies on <!-- pf:scoreboard.markets|int -->11<!-- /pf --> markets and compared them with TradingView <!-- pf:scoreboard.graded|int -->11,080<!-- /pf --> times:
every trade is the same.**

One comparison is one strategy on one market and timeframe: the list of trades that
TradingView exports, against the trades of the same script here on the same prices. The
same means: every trade that TradingView prints stands in ours with the same side, the same
bars, the same entry price, the same exit price and the same size; none is missing and none
is extra. We call that grade excellent. A profit agrees to half a cent, because TradingView
prints whole cents; above about 130,000 its lists no longer hold every cent, and there it is
the same number as TradingView's list shows
([the exact rule](docs/coverage.md#grading-profiles-and-sweep-limits)). The whole test stands in
the [white paper](https://pineforge.dev/en/white-paper/).

We also know of cases outside of these comparisons that still differ. We list them in public,
with what helps: [our open lists][known].

Measured <!-- pf:scoreboard.date -->2026-12-25<!-- /pf --> on engine <!-- pf:scoreboard.engineCommit|short-code -->`99e74e6d`<!-- /pf --> with codegen <!-- pf:scoreboard.codegenCommit|short-code -->`09e93490`<!-- /pf -->, the release 2.0.2: <!-- pf:scoreboard.excellent|int -->11,080<!-- /pf --> graded excellent.
<!-- pf:scoreboard.anomaliesExcluded|int -->18<!-- /pf --> more had been set aside before 2.0.0 and are not counted; run again, every trade of theirs is the
same as well, for 7 of them with the lists that TradingView gave on 26 December 2026.
This part is renewed when a release's baseline is recorded.

## Release and C ABI

The current release is the version named in [`VERSION`](VERSION). See the [changelog](CHANGELOG.md)
for release notes and [Releases][releases] for downloads.

Moving from 1.16.0 to 2.0.0? The [upgrade guide](docs/pages/upgrading-2.0.md)
explains which results can change and how to update scripts and C or C++ programs.

This source tree defines **`PF_ABI_VERSION` 10** in
[`include/pineforge/pineforge.h`](include/pineforge/pineforge.h). Rebuild
strategy libraries that were built for 1.16.0 (ABI 7) against these headers: the
order machine is new, and the view of pending orders has another form.
Before running a compiled strategy, check that its `pf_abi_version()`
matches the header used to build the calling program. This module version is
separate from the native C host API version, `PF_NATIVE_API_VERSION` in
[`include/pineforge/native_c_api.h`](include/pineforge/native_c_api.h).
See [ABI stability](docs/pages/abi-stability.md) and the
[public contract](docs/pages/public-contract.md) for compatibility rules.

## Build and test from source

Supported platforms are Linux x86_64 and arm64. The library and the strategies also
build on a Mac with Apple silicon and macOS 26 or newer
([guide](docs/pages/mac-without-docker.md)). Use CMake 3.20 or newer for the
commands below, a C++17 compiler whose standard library has floating-point
`std::to_chars` and `std::from_chars` (libstdc++ from GCC 11 or later, or libc++
20 or later), and Python 3 for tests. CMake looks for Eigen 3.3 or newer and
downloads Eigen if needed. On Debian and Ubuntu, the tests also need `ninja-build`,
`python3-pytest`, `jq`, `strace` and `tzdata-legacy`.

From the repository root:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DPINEFORGE_BUILD_TESTS=ON \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build -j 4
ctest --test-dir build -j 4 --output-on-failure --no-tests=error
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

- [Lessons](docs/pages/lessons.md) from a first run on your own bars to a strategy of your own.
- [Install guide](docs/pages/install.md) for prebuilt packages and source builds.
- [Getting started](docs/pages/getting-started.md) and the
  [native engine guide](docs/pages/native-engine.md) for host integration.
- [The order machine](docs/order-machine.md) for the rules by which the engine
  takes, matches and books orders.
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
[known]: https://github.com/pineforge-4pass/pineforge-engine/issues
