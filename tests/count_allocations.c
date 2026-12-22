/* SPDX-License-Identifier: Apache-2.0
 * Loaded ahead of a program (LD_PRELOAD), this counts how often it asks the heap for memory. The number
 * stands in the file of eight bytes that ALLOCATION_COUNT names, however the program ends. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

extern void *__libc_malloc(size_t size);

static atomic_ullong before, *count = &before;

__attribute__((constructor)) static void open_the_file(void) {
    const char *path = getenv("ALLOCATION_COUNT");
    const int file = path ? open(path, O_RDWR) : -1;
    if (file < 0) return;
    void *place = mmap(NULL, sizeof *count, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
    if (place != MAP_FAILED) count = place;
    close(file);
}

void *malloc(size_t size) {
    atomic_fetch_add_explicit(count, 1, memory_order_relaxed);
    return __libc_malloc(size);
}
