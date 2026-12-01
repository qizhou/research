// mem_read.c
// Build:  gcc -O2 -std=c11 -pthread mem_read.c -o mem_read
// Run examples:
//   ./mem_read               # defaults (4096 pages, enough to thrash most STLBs)
//   ./mem_read  256          # ~1MB working set, often fits in STLB
//   ./mem_read  4096  10     # 4096 pages, 10 passes
//   sudo taskset -c 1 ./mem_read 4096 10 # pin to CPU 1 (more stable)


#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>
#include <sched.h>
#include <string.h>
#include <sys/mman.h>
#include <errno.h>

#ifndef CLOCK_MONOTONIC_RAW
#define CLOCK_MONOTONIC_RAW CLOCK_MONOTONIC
#endif

static inline uint64_t nsec_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

// Simple xorshift RNG for shuffling
static inline uint32_t xs32(uint32_t *s) {
    uint32_t x = *s;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    *s = x;
    return x;
}

int main(int argc, char *argv[]) {
    const size_t page_bytes = 4096;   // 4K pages
    size_t pages = 4096;              // default: 16 MB working set -> likely thrash STLB on many CPUs
    size_t passes = 5;                // how many sweeps over the working set
    int pin = 0;                      // pin to CPU 0
    if (argc >= 2) pages = strtoull(argv[1], NULL, 10);
    if (argc >= 3) passes = strtoull(argv[2], NULL, 10);

    size_t bytes = pages * page_bytes;
    // Page-aligned allocation. Use mmap so we can control hugepage behavior.
    void *buf = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (buf == MAP_FAILED) { perror("mmap"); return 1; }

    // Disable huge pages so we really exercise 4K TLBs.
    // (This may be a no-op on some systems; still helps reduce THP surprises.)
    if (madvise(buf, bytes, MADV_NOHUGEPAGE) != 0) {
        // Not fatal; ignore if EPERM/ENOSYS
    }

    // Prefault: touch each page to avoid measuring major page faults
    volatile uint8_t sink = 0;
    for (size_t i = 0; i < pages; i++) {
        volatile uint8_t *p = (volatile uint8_t *)buf + i * page_bytes;
        // sink += *p;
    }

    size_t *idx = malloc(pages * sizeof(*idx));
    if (!idx) { perror("malloc"); return 1; }
    for (size_t i = 0; i < pages; i++) idx[i] = i;
    uint32_t seed = 0x12345678u;
    for (size_t i = pages - 1; i > 0; i--) {
        size_t j = xs32(&seed) % (i + 1);
        size_t t = idx[i]; idx[i] = idx[j]; idx[j] = t;
    }

    // Main measurement loop: touch one 32-byte word accross two pages, random order, repeated.
    uint64_t start = nsec_now();
    for (size_t pass = 0; pass < passes; pass++) {
        // for (size_t off = 0; off < 4096; off+=64) {
            for (size_t k = 0; k < pages; k+=1) {
                volatile uint8_t *p = (volatile uint8_t *)buf + 0 + idx[k] * page_bytes;
                sink += *p;
            }
        // }
    }
    uint64_t end = nsec_now();

    // Results
    double total_accesses = (double)bytes * (double)passes / 4096;
    double ns_per_access = (end - start) / total_accesses;

    printf("Random access\n");
    printf("Passes: %zu, total accesses: %.0f (one per page)\n", passes, total_accesses);
    printf("Time: %.3f ms, %.3f ns/access\n", (end - start)/1e6, ns_per_access);
    printf("Sum: %llu\n", (unsigned long long)sink);

    munmap(buf, bytes);
    return 0;
}