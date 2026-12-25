/* SPDX-License-Identifier: Apache-2.0
 * Loaded ahead of a program (LD_PRELOAD), this counts where it waits for a disk: writes into a file that go
 * past the page cache, and calls that return once a file has reached the disk. The two numbers stand in the
 * file of sixteen bytes that DISK_WAITS names, however the program ends. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

static atomic_ullong before[2], *counts = before; /* the writes, then the waits */

__attribute__((constructor)) static void open_the_file(void) {
    const char *path = getenv("DISK_WAITS");
    const int file = path ? open(path, O_RDWR) : -1;
    if (file < 0) return;
    void *place = mmap(NULL, sizeof before, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
    if (place != MAP_FAILED) counts = place;
    close(file);
}

static void count_write(int file) {
    const int flags = fcntl(file, F_GETFL);
    if (flags >= 0 && (flags & O_DIRECT)) atomic_fetch_add_explicit(&counts[0], 1, memory_order_relaxed);
}

ssize_t write(int file, const void *data, size_t size) {
    count_write(file);
    return syscall(SYS_write, file, data, size);
}

ssize_t pwrite(int file, const void *data, size_t size, off_t at) {
    count_write(file);
    return syscall(SYS_pwrite64, file, data, size, at);
}

ssize_t pwrite64(int file, const void *data, size_t size, off64_t at) {
    count_write(file);
    return syscall(SYS_pwrite64, file, data, size, at);
}

int fsync(int file) {
    atomic_fetch_add_explicit(&counts[1], 1, memory_order_relaxed);
    return (int)syscall(SYS_fsync, file);
}

int fdatasync(int file) {
    atomic_fetch_add_explicit(&counts[1], 1, memory_order_relaxed);
    return (int)syscall(SYS_fdatasync, file);
}
