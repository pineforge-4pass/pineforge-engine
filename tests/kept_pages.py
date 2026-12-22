# SPDX-License-Identifier: Apache-2.0
"""One question for every row that compares memory which a process held.

On Linux for ARM the engine leaves the pages of a mapped work file in the
process until the mapping ends (include/pineforge/detail/mapped_pages.hpp). A
process's own figure then has those pages in it, so a row prints its figures
there and does not compare them. kept_pages.hpp is the same for C++.
"""
import platform
import sys


def compares_memory(figures):
    """False where kept pages are in the figures. They are printed there, with the reason."""
    if sys.platform != "linux" or platform.machine() != "aarch64":
        return True
    print(f"memory not compared: {figures}. On Linux for ARM the pages of a mapped work file "
          "stay in the process until the mapping ends, so they are in these figures.", flush=True)
    return False
