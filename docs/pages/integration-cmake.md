# CMake integration {#integration_cmake}

@tableofcontents

PineForge installs a standard CMake **package config**. Downstream
projects pull it in with one `find_package` call.

## Minimal CMakeLists.txt

```cmake
cmake_minimum_required(VERSION 3.16)
project(my_strategy_runner LANGUAGES C CXX)   # the archive is C++: link with CXX

find_package(PineForge REQUIRED)

add_executable(runner runner.c)
target_link_libraries(runner PRIVATE PineForge::pineforge)
```

That's it. `PineForge::pineforge` is an imported static-library target that
carries:

- the include directory containing `<pineforge/pineforge.h>`
- the static library `libpineforge.a`
- the standard C++ runtime (since the static lib is C++)
- the compile option `-ffp-contract=off`, so a translation unit that links
  it (a strategy's `generated.cpp` above all) rounds every `*` and `+` on its
  own, as `libpineforge.a` and TradingView's runtime do, instead of fusing
  them into one FMA on ARM64 or FMA-enabled x86 (`PineForge::kernel`
  carries it too)
- with Clang, the compile option `-fbracket-depth=1024`, so the deeply nested
  C++ that codegen emits for deep Pine compiles
- `Eigen3::Eigen`: the package config calls `find_dependency(Eigen3 3.3)`, so
  Eigen must be findable by the consumer too

## Locating a non-default install

If you installed to a non-standard prefix:

```bash
cmake -B build -DPineForge_DIR=/opt/pineforge/lib/cmake/PineForge
```

Or set `CMAKE_PREFIX_PATH=/opt/pineforge`.

## Version selection

The minimal example accepts any installed version. To select a version,
pass `-DPINEFORGE_REQUIRED_VERSION=X.Y.Z` to CMake, replacing `X.Y.Z` with
the numeric release you need. Use **one** of these calls in place of the
unversioned call above:

```cmake
find_package(PineForge ${PINEFORGE_REQUIRED_VERSION} REQUIRED)
# Or, to require the exact numeric version:
find_package(PineForge ${PINEFORGE_REQUIRED_VERSION} EXACT REQUIRED)
```

The first call uses `SameMajorVersion`: choose the minimum you support
within the major version you intend to use. CMake accepts that release
or a newer one in the same major. To move to a new major, update the
requested version and check [ABI stability](@ref abi_stability).

Release tarballs and builds configured with `-DPINEFORGE_VERSION_SOURCE=FILE`
take their version from `VERSION`. In a tagged Git checkout, the default
`AUTO` mode uses `git describe`, so the full version can include a commit
count and hash after the tag.

`find_package` compares MAJOR.MINOR.PATCH only. A release candidate `X.Y.Z-rc.N`
installs as `PineForge_VERSION` `X.Y.Z` with `PineForge_VERSION_FULL`
`X.Y.Z-rc.N`, so `find_package(PineForge X.Y.Z EXACT)` accepts the candidate as
well; a project
that must tell a candidate from its release compares `PineForge_VERSION_FULL`,
the value `pf_version_string()` returns. Generated strategy code pairs with
exactly that full version of the engine (see
[Public contract](@ref public_contract)).

## Linking from a hand-written Makefile

```make
CFLAGS  += -I$(PREFIX)/include -ffp-contract=off
LDFLAGS += -L$(PREFIX)/lib
LDLIBS  += -lpineforge -lstdc++ -lm

runner: runner.o
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)
```

`-lstdc++` (`-lc++` on macOS, whose SDK has no libstdc++) is required even
from C TUs because the runtime is C++ inside.
`-lm` covers the `math.h` calls inside the runtime's TA classes.
`-ffp-contract=off` is the option the CMake package hands every consumer;
compile a strategy's `generated.cpp` with it too (`CXXFLAGS`), and with Clang
add `-fbracket-depth=1024`, the package's other consumer option.

## Linking from pkg-config

PineForge does **not** ship a `pkg-config` `.pc` file. To generate one
for your installation, save this template as `pineforge.pc.in` and set
`prefix` to your install prefix:

```ini
# pineforge.pc.in
prefix=/usr/local
includedir=${prefix}/include
libdir=${prefix}/lib

Name: pineforge
Description: Deterministic PineScript v6 backtest runtime
Version: @PineForge_VERSION@
Cflags: -I${includedir} -ffp-contract=off
Libs: -L${libdir} -lpineforge -lstdc++ -lm
```

After `find_package`, use the installed package's numeric version.
`@ONLY` preserves the `${prefix}`, `${includedir}` and `${libdir}`
references for `pkg-config`:

```cmake
configure_file(pineforge.pc.in pineforge.pc @ONLY)
```

## Loading a compiled strategy .so

A compiled PineForge strategy is a separate shared object that **also**
exports the public C ABI symbols (`strategy_create`, `run_backtest`,
…). Each strategy `.so` statically links `libpineforge.a` internally;
the runtime is not a separate runtime DSO.

You don't need PineForge installed on the *target* machine to run a
prebuilt strategy `.so` — you only need it to **build** new strategies.

```c
#include <pineforge/pineforge.h>
#include <dlfcn.h>

typedef pf_strategy_t (*strategy_create_fn)(const char*);
typedef void (*run_backtest_fn)(pf_strategy_t, pf_bar_t*, int, pf_report_t*);

void *h = dlopen("./my_strategy.so", RTLD_NOW);
strategy_create_fn create = dlsym(h, "strategy_create");
run_backtest_fn    run    = dlsym(h, "run_backtest");
/* ... */
```

See [Lifecycle](@ref lifecycle) for what to do with the handle once you
have it.

## Verifying the install picked up the right version

```cmake
find_package(PineForge REQUIRED)
message(STATUS "PineForge ${PineForge_VERSION_FULL} from ${PineForge_DIR}")
```

If `PineForge_VERSION_FULL` doesn't match what you installed, your
`CMAKE_PREFIX_PATH` or `PineForge_DIR` is pointing at a different copy.
