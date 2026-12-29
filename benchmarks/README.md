# Engine benchmarks

[`throughput/`](throughput/) measures how many bars a second PineForge runs, strategy by strategy, with the bar magnifier off, and how long a small parameter sweep takes. [Its page](throughput/README.md) has the figures, the machine they were measured on and how to check them.

**The strategies and prices behind the figures aren't public.** The prices and 100 of the 201 strategies lie in the submodule `benchmarks/assets`, a private repository; the other 101 are the maintainers' closed scripts. Whoever has the right to read the submodule measures its 100 again, from the repository's root. Install `numpy` and `matplotlib` first, by the three lines under [Prerequisites](throughput/README.md#1-prerequisites): the script asks for them only behind the measuring.

```bash
git submodule update --init --checkout benchmarks/assets
bash benchmarks/throughput/reproduce.sh
```

Compare the result with the median of these 100 alone, which the page gives below its table. The run writes over the published results and the chart; `git restore benchmarks/throughput` brings them back.

The script builds the engine, one library for each strategy and the timing program [`speed/pineforge_bench.cpp`](speed/pineforge_bench.cpp), runs it, draws the chart and runs the sweep, in minutes, not hours. It needs CMake 3.20 or newer, a C++17 compiler, Python 3 with `numpy` and `matplotlib`, and the network: the build fetches [Google Benchmark](https://github.com/google/benchmark).
