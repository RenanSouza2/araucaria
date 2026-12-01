#ifndef NUM_STRUCT_H
#define NUM_STRUCT_H

#include <stdbool.h>

#include "../../mods/macros/struct.h"
#include "../../mods/macros/uint.h" // IWYU pragma: keep

typedef uint64_t * chunk_p;
[[maybe_unused]]
constexpr uint64_t chunk_bits_log_2 = 6;
[[maybe_unused]]
constexpr uint64_t chunk_bits = 64;

STRUCT(araucaria_disk_config)
{
    uint64_t disk_threshold_bytes;
    const char* disk_path;
    // RAM one worker may hold resident over a disk backed transform; 0 blocks
    // the FFT passes for cache instead of for RAM
    uint64_t ram_budget_bytes;
    // RAM, as num_mul_estimate_memory charges it, that num_base_to_threads'
    // running tasks may take together; 0 leaves them unbounded
    uint64_t pool_budget_bytes;
};

// count products of n-limb residues modulo 2^(64 (n - 1)) + 1, each below the
// modulus: element i of a, at a + i n, becomes its product with element i of b,
// and b == a squares. Returns how many of the leading elements it multiplied,
// leaving the rest as they were for araucaria. Called from several threads at once
typedef uint64_t (*araucaria_pointwise_fn)(void * ctx, uint64_t * a, const uint64_t * b, uint64_t count, uint64_t n);

STRUCT(araucaria_pointwise_config)
{
    // null leaves every pointwise product to araucaria
    araucaria_pointwise_fn fn;
    void * ctx;
    // smallest n, in limbs, handed to fn
    uint64_t n_min;
};

STRUCT(num)
{
    uint64_t size;
    uint64_t count;
    bool is_mmap;
    // backing file, kept open for the FFT's explicit block I/O; -1 when on heap
    int fd;
    chunk_p chunk;
};

STRUCT(ssm_params)
{
    uint64_t count;
    uint64_t M;
    uint64_t K;
    uint64_t Q;
    uint64_t n;
};

#endif
