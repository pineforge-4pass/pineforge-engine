# Legal information

This file summarizes how licensing, third-party components, and trademarks apply to this repository. It is **not** legal advice; consult counsel for your use case.

## SPDX

The PineForge **runtime** (C/C++ sources under `src/`, `include/`, `tests/`, `cmake/`, and related build scripts shipped here) is distributed under:

**SPDX-License-Identifier: Apache-2.0**

See [LICENSE](LICENSE) for the full Apache License 2.0 text.

The `corpus/` and `benchmarks/assets/` git submodules are private repositories of the maintainers and aren't part of this distribution. Some test inputs are not distributed in any public repository; see "Data not distributed" below.

## The transpiler is a separate, source-available repository

The PineScript → C++ transpiler ships as **[`pineforge-codegen`](https://github.com/pineforge-4pass/pineforge-codegen-oss)**, **source-available** under the **PineForge Source License 1.2** from its release 1.3.0 (release 1.2.0 keeps the PineForge Source License 1.1, and releases up to and including 1.1.0 keep the PolyForm Noncommercial License 1.0.0 terms they shipped with): free for noncommercial use and personal trading; investment management and other commercial use need a commercial license (the capital in an account a proprietary-trading firm or funded-trader program provides or allocates, including a challenge, evaluation or simulated account, is investment capital), as its [`LICENSE`](https://github.com/pineforge-4pass/pineforge-codegen-oss/blob/main/LICENSE) states. It is **not** part of this Apache-2.0 runtime and is **not required** to reproduce the parity figure — `generated.cpp` ships in the `corpus/` tree, so the engine + corpus + a C++17 compiler are sufficient end-to-end.

## Third-party components linked into `libpineforge`

| Component | Usage | License |
| --- | --- | --- |
| [Eigen](https://eigen.tuxfamily.org/) | Matrix-typed PineScript (`matrix.*`); linked as `Eigen3::Eigen` | [MPL-2.0](https://www.mozilla.org/en-US/MPL/2.0/) |

MPL-2.0 applies to Eigen source files as used in your build. See [NOTICE](NOTICE) for attribution required by Apache-2.0 § 4(d).

System packages (e.g. Eigen from `apt` or Homebrew) remain under their upstream licenses.

The optional native live runner (`runner/`, `-DPINEFORGE_BUILD_LIVE_RUNNER=ON`) links SQLite (public domain), libcurl (curl license) and OpenSSL (Apache-2.0 for 3.x) into the `pineforge-live` executable only, never into `libpineforge`; see [NOTICE](NOTICE).

## Optional benchmark (`benchmarks/`)

The **library** build and CI do **not** need it. If you run `benchmarks/throughput/reproduce.sh`, the build fetches [Google Benchmark](https://github.com/google/benchmark) (Apache-2.0), and the script needs the Python packages [NumPy](https://numpy.org/) (BSD-3-Clause) and [Matplotlib](https://matplotlib.org/) (its own license, based on the PSF's), which you install yourself. You must comply with **each** upstream license; check the versions on your machine. None of them is linked into `libpineforge`.

## Data not distributed

Some test inputs are not distributed in this repository: price series, strategy scripts and the sources generated from them, and some test programs. The maintainers keep them in a private repository. Tests that need them report themselves as skipped, naming the missing file, when it is absent. The engine itself does not depend on them: it builds without them, and the kernel suites run without them.

## Trademarks and affiliation

**TradingView** and **PineScript** are trademarks of their respective owners. **PineForge** is the name of this project; it is **not** affiliated with, endorsed by, sponsored by, or certified by TradingView. Use of "PineScript v6", "TradingView", and any "parity" or comparison language is **nominative** — it describes factual compatibility and technical testing only, not a partnership or certification.

Other names (e.g. **Eigen**) belong to their respective projects.

## Patents

Apache 2.0 includes § 3 (patent grant) and termination on litigation. That applies to **contributions** under this license as described in the LICENSE file. It does **not** guarantee freedom from third-party patents for every use of the code.

## Contributing

By contributing to this repository, you agree your contributions are licensed under Apache-2.0, as described in [CONTRIBUTING.md](CONTRIBUTING.md). Contributions are accepted with a Developer Certificate of Origin (`Signed-off-by`) attesting you have the right to submit them under that license.

## No warranty

The runtime is provided **"AS IS"** under Apache-2.0 §§ 7–8, without warranty of any kind. Parity figures describe technical testing on a reference corpus; they are **not** investment advice and are **not** a warranty of trading outcomes.

## Security

See [SECURITY.md](SECURITY.md). Vulnerabilities in the `pineforge-codegen` transpiler, TradingView's platform, or third-party strategy code are out of scope for this runtime's tracker unless they concern this runtime's build or execution of untrusted native code.
