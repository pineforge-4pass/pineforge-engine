# Install {#install}

@tableofcontents

## From source

The canonical install path. Supported platforms: Linux x86_64 and arm64.
On Windows or a Mac, run [the ready image](https://github.com/pineforge-4pass/pineforge-release#on-windows-and-on-a-mac)
with Docker instead; a Mac with Apple silicon can also run a strategy without
Docker (@ref mac_without_docker).

To run your own Pine script on Linux you needn't build PineForge at all: a release
brings it ready built (@ref linux_without_docker).

It takes git, CMake, a C++ compiler and Python 3
([versions](@ref getting_started)). On Debian and Ubuntu these two lines bring them:

```bash
sudo apt-get update
sudo apt-get install -y git cmake g++ python3
```

Then:

```bash
git clone --branch v2.0.2 --depth 1 https://github.com/pineforge-4pass/pineforge-engine.git
cd pineforge-engine
cmake -B build -DCMAKE_BUILD_TYPE=Release -DPINEFORGE_BUILD_TESTS=OFF
cmake --build build -j 4
sudo cmake --install build --prefix /usr/local
```

This installs PineForge 2.0.2, the newest release. Leave `--branch v2.0.2` in: without it you get
`main`, which holds what the next version will be, and not what we have released.

### Useful CMake options

| Option | Default | Effect |
| --- | --- | --- |
| `CMAKE_BUILD_TYPE` | `Release` | Set to `Debug` for assertions and unstripped symbols. |
| `PINEFORGE_BUILD_TESTS` | `ON` | Build the `ctest` suite (more than two thousand programs). Disable in package builds. |
| `PINEFORGE_BUILD_TUTORIAL` | `ON` | Build `tutorial/macd/strategy.so`. |
| `PINEFORGE_BUILD_CORPUS_STRATEGIES` | `OFF` | Build one `strategy.so` for each of the 312 probes of the parity corpus. The corpus is a private repository, so leave this off unless you have it. |
| `PINEFORGE_ENABLE_COVERAGE` | `OFF` | Instrument runtime + tests for source coverage (Clang/GCC). |
| `PINEFORGE_BUILD_EXAMPLES` | `OFF` | Build the Pine-free hosts of `examples/native/` and their `example_*` CTest rows. |
| `PINEFORGE_BUILD_SOURCE_LAYER` | `ON` | `OFF` builds the kernel alone; the Pine adapter headers are not installed. |
| `PINEFORGE_BUILD_LIVE_RUNNER` | `OFF` | Build the native `pineforge-live` runner (SQLite3, libcurl, OpenSSL); see `runner/README.md`. |
| `PINEFORGE_PROFILE` | empty | `count`, then `use`: compile the libraries from counts of a training run (GCC 10 or newer); see below. |
| `CMAKE_INSTALL_PREFIX` | `/usr/local` | Install root. |

### Libraries compiled from counts

GCC can compile the libraries from counts. Training programs first run strategies with
libraries that count which way each of their branches goes; the compiler then puts the
usual way through each function in one piece. A bar takes less time, and every report is
the same:

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DPINEFORGE_PROFILE=count
cmake --build build -j 4 --target pineforge_profile
cmake -B build -DPINEFORGE_PROFILE=use
cmake --build build -j 4
cmake --build build --target pineforge_profile
```

The last line trains once more and stops if a report changed. The five lines take about two
and a half times as long as a plain build. The training programs are all in this repository
and make their own bars:

- `tools/usual_orders.cpp`, for both libraries: ten native strategies. One buys and holds,
  one leaves a limit waiting far below the price, one turns where two averages cross, one
  turns there with a profit and a stop waiting behind each entry, one turns on every bar,
  one trades a bracket with a profit, a stop and a trail, one keeps a ladder of eight limits,
  one moves a limit on every bar, one sends its profit and its stop anew on every bar, and
  one sells short until the margin call.
- `tutorial/macd/generated.cpp`, for `libpineforge.a` alone: the compiled script of the
  tutorial.

### Install layout

```
${prefix}/
├── bin/
│   ├── pineforge-run           # runs a compiled strategy over a price file
│   └── ...                     # helpers of pineforge-run and of docker/run_json.py
├── lib/
│   ├── libpineforge.a          # kernel + Pine adapter (PineForge::pineforge)
│   ├── libpineforge_kernel.a   # the kernel alone (PineForge::kernel)
│   ├── libpineforge_window_plan.so   # for docker/run_json.py with --report-policy
│   ├── libpineforge_compile_heap.so  # Linux: the image compiles with it in a small container
│   └── cmake/PineForge/
│       ├── PineForgeConfig.cmake
│       ├── PineForgeConfigVersion.cmake
│       └── PineForgeTargets*.cmake
├── share/pineforge/market-profiles/  # what --market-profile chooses from
└── include/pineforge/
    ├── pineforge.h        # public C ABI
    ├── native_c_api.h     # C native-host API (included by pineforge.h)
    ├── version.h          # generated version macros
    ├── native_*.hpp       # kernel / native C++ API (see Public contract)
    ├── *.hpp              # the other C++ headers (no stability guarantee)
    ├── source/            # Pine adapter headers (internal; not in a kernel-only build)
    └── compat/pine/       # Pine adapter headers (internal; not in a kernel-only build)
```

If CMake had to fetch Eigen, its headers and its CMake package are installed, too
(`include/eigen3`, `share/eigen3`).

## Prebuilt tarballs

A release attaches the library prebuilt to its GitHub release: for release
`X.Y.Z`, `pineforge-vX.Y.Z-linux-x86_64.tar.gz` and
`pineforge-vX.Y.Z-linux-aarch64.tar.gz`, each with a `.sha256`.
The Linux archives need glibc 2.35 or newer (for example Ubuntu 22.04 or Debian 12 and later).
From 2.0.0 a release also attaches `pineforge-vX.Y.Z-macos-arm64.tar.gz` for Macs
with Apple silicon on macOS 26 or newer (@ref mac_without_docker). If its build
failed, the release says so and has no file for Macs. Releases 1.8.0 to 1.16.0
have none; releases up to 1.7.0 carry a macOS archive.

A tarball unpacks to one directory, `pineforge-vX.Y.Z-<platform>/`, laid out as
the install above (every archive, `include/pineforge/`, `lib/cmake/PineForge/`),
with `LICENSE`, `NOTICE` and `VERSION` beside them:

```bash
V=2.0.2   # the release you want
curl -LO https://github.com/pineforge-4pass/pineforge-engine/releases/download/v$V/pineforge-v$V-linux-x86_64.tar.gz
curl -LO https://github.com/pineforge-4pass/pineforge-engine/releases/download/v$V/pineforge-v$V-linux-x86_64.tar.gz.sha256
sha256sum -c pineforge-v$V-linux-x86_64.tar.gz.sha256
tar -xzf pineforge-v$V-linux-x86_64.tar.gz
```

A CMake consumer finds it with
`-DCMAKE_PREFIX_PATH=$PWD/pineforge-v$V-linux-x86_64` (@ref integration_cmake).
The package config asks for Eigen 3.3 or later (`find_dependency(Eigen3 3.3)`):
install it on Linux (`libeigen3-dev` on Debian and Ubuntu). The macOS archives,
from 2.0.0 and up to 1.7.0, carry Eigen 3.4.0's headers and CMake package, which
the same prefix finds.

## Docker

This repository publishes no container image: from 1.8.0, a release attaches
prebuilt static-lib tarballs, `pineforge-vX.Y.Z-linux-x86_64.tar.gz` and
`pineforge-vX.Y.Z-linux-aarch64.tar.gz`
(each with a `.sha256`; `lib/`, `include/`, the CMake package, `LICENSE`,
`NOTICE`, `VERSION`), to its GitHub release and notifies the release hub,
pineforge-release. The hub publishes the image,
`ghcr.io/pineforge-4pass/pineforge-release`: this runtime, a pinned
`pineforge-codegen` transpiler and the one-shot transpile + run harness of
`docker/`, built from the release's static-lib tarball. The image is tagged
with the hub's own version (`X.Y.Z`, `X.Y`, and `latest` for the newest stable
one), with `engine<E>-codegen<C>` naming the pair it carries, and with
`sha-<short>`; a release candidate gets no `latest`. Pin the
`engine<E>-codegen<C>` tag of the engine release you build against: for
release `X.Y.Z`, `engineX.Y.Z-codegenX.Y.Z`.

```bash
docker pull ghcr.io/pineforge-4pass/pineforge-release:latest
```

When setting Docker's `--memory`, compare the [measured compiler peaks](@ref memory_compile)
with the memory needed for the run and allow the larger amount.

Run the tutorial MACD strategy entirely inside the container; the image
transpiles the `.pine` with its own codegen:

```bash
docker run --rm \
  -v "$(pwd)/tutorial/macd/strategy.pine:/in/strategy.pine:ro" \
  -v "$(pwd)/tutorial/data/made_up_15m_7d.csv:/in/ohlcv.csv:ro" \
  ghcr.io/pineforge-4pass/pineforge-release:latest > report.json
```

The price file may also be TradingView's "Download chart data" file as it is.
It has a volume only when the volume is shown on the chart; without one, `volume` is na.

See [`docker/README.md`](https://github.com/pineforge-4pass/pineforge-engine/blob/main/docker/README.md)
for the full mount + JSON schema reference. This tree keeps that harness
(`docker/entrypoint.sh`, `docker/run_json.py`) but no Dockerfile; the image's
Dockerfile is pineforge-release's.

## Ready programs for live prices {#install_live}

From 2.0.0 a release also carries `pineforge-live-vX.Y.Z-linux-x86_64.tar.gz` and
`pineforge-live-vX.Y.Z-linux-aarch64.tar.gz`, each with a `.sha256`: the live runner and
the program that fetches an exchange's public prices, both ready built.
[The runner's guide](../../runner/README.md#ready-programs) shows how to take and start them.

## Verifying the install

A self-contained smoke test ships under `cmake/smoke_consumer/`:

```bash
cmake -S cmake/smoke_consumer -B build-smoke
cmake --build build-smoke
./build-smoke/smoke_version     # prints the runtime version string
```

If this prints the version you installed you're done: `pf_version_string()`,
which is the `VERSION` file exactly (a release candidate's `-rc.N` included)
for a tarball build or one configured with `-DPINEFORGE_VERSION_SOURCE=FILE`,
and `git describe`'s descriptor for a build from a git checkout. The program
exits 1 instead if the CMake package's `PineForge_VERSION_FULL`, the installed
`pineforge/version.h` and the linked library name different versions, or if
its own multiply-add was fused; the configure step also checks that the
package hands its consumers `-ffp-contract=off`.
