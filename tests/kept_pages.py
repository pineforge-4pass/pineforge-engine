# SPDX-License-Identifier: Apache-2.0
"""What every row needs that compares memory which a process held.

On Linux for ARM the engine leaves the pages of a mapped work file in the
process until the mapping ends (include/pineforge/detail/mapped_pages.hpp). A
process's own figure then has those pages in it, so a row prints its figures
there and does not compare them. And a run that is measured is started so that
it stays on one processor. kept_pages.hpp is the same for C++. Two runs whose
time is compared go beside each other on that processor.
"""
from concurrent.futures import ThreadPoolExecutor
import contextlib
import os
import platform
import random
import sys


def compares_memory(figures):
    """False where kept pages are in the figures. They are printed there, with the reason."""
    if sys.platform != "linux" or platform.machine() != "aarch64":
        return True
    print(f"memory not compared: {figures}. On Linux for ARM the pages of a mapped work file "
          "stay in the process until the mapping ends, so they are in these figures.", flush=True)
    return False


@contextlib.contextmanager
def on_one_processor():
    """What is started in here stays on one of the processors that this process may use, and not
    always on the same one, because other rows run beside this one.

    Linux counts a process's pages on each processor that it runs on, and adds a processor's count
    to the figure only in batches. So a run that is moved about reads some megabytes more or less
    than it holds."""
    if not hasattr(os, "sched_setaffinity"):
        yield
        return
    allowed = os.sched_getaffinity(0)
    os.sched_setaffinity(0, {random.choice(sorted(allowed))})
    try:
        yield
    finally:
        os.sched_setaffinity(0, allowed)


def beside_each_other(*runs):
    """What each of these runs gives back. They go at the same time and share one processor, which the
    system gives them in turns of a few milliseconds. So whatever else the machine does slows all of them
    alike, and the system counts the processor time of each by itself."""
    with on_one_processor(), ThreadPoolExecutor(len(runs)) as pool:
        return list(pool.map(lambda run: run(), runs))
