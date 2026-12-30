# Run a strategy on Linux without Docker {#linux_without_docker}

This page takes one Pine script on Linux, builds it with g++ and runs it over a
price file. Nothing runs in Docker, and you don't build PineForge itself.

You need Ubuntu 24.04, Debian 12 or a newer system, on x86_64 or arm64. Every
block below is copied whole into a terminal, in order, in one window.

## 1. The tools

```bash
sudo apt-get update
sudo apt-get install -y curl g++ libeigen3-dev python3-venv
```

On another Linux, install a C++ compiler (GCC 12 or newer), Eigen 3.3 or newer,
curl, and Python 3.11 or newer with its `venv` module.

## 2. PineForge

```bash
mkdir -p ~/pineforge-linux && cd ~/pineforge-linux
V=2.0.2
PF="$PWD/pineforge-v$V-linux-$(uname -m)"
curl -fLO https://github.com/pineforge-4pass/pineforge-engine/releases/download/v$V/$(basename "$PF").tar.gz
curl -fLO https://github.com/pineforge-4pass/pineforge-engine/releases/download/v$V/$(basename "$PF").tar.gz.sha256
sha256sum -c "$PF.tar.gz.sha256"
tar -xzf "$PF.tar.gz"
```

You see `pineforge-v2.0.2-linux-x86_64.tar.gz: OK`, with `aarch64` in place of
`x86_64` on an ARM computer. The archive holds the library, its headers and the
program that runs a strategy.

## 3. The converter

The converter turns a Pine script into C++. It has the same version number as
the library.

```bash
python3 -m venv converter
. converter/bin/activate
pip install pineforge-codegen==$V
```

You see `Successfully installed pineforge-codegen-2.0.2`.

## 4. The example

The example is the MACD strategy of the engine's tutorial and a made-up week of
15-minute prices.

```bash
curl -fLO https://raw.githubusercontent.com/pineforge-4pass/pineforge-engine/v$V/tutorial/macd/strategy.pine
curl -fLO https://raw.githubusercontent.com/pineforge-4pass/pineforge-engine/main/tutorial/data/made_up_15m_7d.csv
ls
```

You see those two files, beside the archive and the `converter` folder.

## 5. From Pine to C++

```bash
rm -f strategy.cpp strategy.so report.json
python3 -c 'from pathlib import Path; from pineforge_codegen import transpile_full; r = transpile_full(Path("strategy.pine").read_text(), filename="strategy.pine"); Path("strategy.cpp").write_text(r["cpp"]); [print(d.code, d.message) for d in r["diagnostics"]]'
ls strategy.cpp
```

You see what the converter wants you to know, here that `plot(...)` has no effect,
and then `strategy.cpp`. If it refuses a script, the last line of its answer says
why, and there is no `strategy.cpp`. The first line of the block takes away what an
earlier script has left, so that you never read its trades as yours.

## 6. Build it

```bash
g++ -std=c++17 -O2 -fPIC -shared -ffp-contract=off -w -I "$PF/include" -I /usr/include/eigen3 strategy.cpp \
    -Wl,--whole-archive "$PF/lib/libpineforge.a" -Wl,--no-whole-archive -o strategy.so
ls strategy.so
```

This takes less than a minute, and you see `strategy.so`. Keep
`-ffp-contract=off`: it makes the arithmetic the same on every computer.

## 7. Run it

```bash
"$PF/bin/pineforge-run" --so ./strategy.so --ohlcv made_up_15m_7d.csv > report.json
```

You see nothing, or lines that begin with `warning:` and speak of your file. The
report is in `report.json`.

Other pages of ours write `pineforge-run` without its folder. In this window that
works once you have typed `PATH="$PF/bin:$PATH"`.

## 8. Read the report

```bash
python3 -c 'import json; r = json.load(open("report.json")); print(r.get("error") or json.dumps(r["summary"], indent=2)); print(len(r.get("trades", [])), "trades")'
```

You see a block with `total_trades`, `wins`, `losses`, `net_pnl` and
`max_drawdown` among others, and then a line that counts the trades. That line
can be one more than `total_trades`: the list also holds a trade still open at
the last bar. The list of trades is in `report.json` under `trades`. If the run
was refused, you see the reason and `0 trades`.

## Your own script

Save your script as `strategy.pine` and run sections 5 to 8 again, with the name
of your price file in section 7 in place of `made_up_15m_7d.csv`, in quotation marks
if it has a space in it, as TradingView's names do. A price file has the columns
`timestamp` (Unix milliseconds), `open`, `high`, `low`, `close` and `volume`;
TradingView's "Download chart data" file works as it is, with the volume shown on
the chart.

To try another setting without changing the script, add it to the line of section 7
under the title that the script gives it: ``--inputs '{"Fast Length": 5}'`` in the
example. Then sections 7 and 8 are enough.

**Which market is your file from?** A run takes every file for one of a coin that
trades round the clock, until you say otherwise.
[Say which market it is](https://github.com/pineforge-4pass/pineforge-release#say-which-market-it-is):
write it into a file `market.json` and add `--syminfo market.json` to the line of
section 7.

The converter names what it does not support; change that line of the script
and convert again.

## Later, in a new window

```bash
cd ~/pineforge-linux
. converter/bin/activate
V=2.0.2
PF="$PWD/pineforge-v$V-linux-$(uname -m)"
```
