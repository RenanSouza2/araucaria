# Araucaria

An arbitrary precision arithmetic library written in C23. It provides unsigned
and signed integers, fixed-point, floating-point and modular numbers on top of
a single limb-based core.

What sets it apart:

- **Schönhage–Strassen multiplication** for large operands, with hand-written
  x86-64 (BMI2/ADX) and AArch64 assembly inner loops — not just a naive
  bignum implementation.
- **Disk-backed numbers.** Past a configurable size, values live in
  `mmap`-ed temporary files instead of the heap, so a single computation can
  outgrow RAM.
- **Threaded multiply, divide and base conversion.** Every heavy operation
  has a `*_threads` variant that fans the work out over a caller-chosen
  number of threads.
- **Explicit, predictable ownership.** No GC, no refcounting — operations
  consume their inputs and return the only valid pointer, which keeps
  performance predictable in hot loops.

## Getting started

Araucaria is meant to be vendored as a git submodule and linked into your own
project — `src/main.c` in this repo is just a scratch playground for
benchmarks and demos, not the library's entry point.

```bash
git submodule add https://github.com/RenanSouza2/araucaria.git mods/araucaria
git submodule update --init --recursive   # pulls in araucaria's own clu/macros submodules
```

Build the library object and link it into your binary:

```bash
make build -C mods/araucaria/lib   # -> mods/araucaria/lib/lib.o
```

Then include the header file:

```c
#include "mods/araucaria/header.h"
```

Requires `gcc` with C23 support and a POSIX platform (Linux and macOS are
both exercised in CI); the build uses `-march=native`.

## Usage example

```c
#include "mods/araucaria/lib/num/header.h"

int main()
{
    num_p a = num_wrap(2);      // 2
    num_p b = num_pow(a, 100);  // consumes a; b = 2^100

    num_display_dec(b);         // does not consume b

    num_free(b);
    return 0;
}
```

From a consuming project that's `mods/araucaria/lib/lib.o` (or
`mods/araucaria/lib/debug_full.o`, built with `make dbg`, which also pulls in
the `clu` allocation tracker) — see [Getting started](#getting-started).

## Modules

| Module | Type | Summary |
| --- | --- | --- |
| `num` | `num_p` | Arbitrary precision **unsigned integers**. The core. Add, sub, mul, div/mod, pow, square, gcd, shifts, base conversion, decimal I/O, disk backing. |
| `sig` | `sig_num_t` | **Signed integers** — a `num` plus a sign. |
| `fxd` | `fxd_num_t` | **Fixed-point** — a `sig` plus a fixed limb position, for high-precision fractions. |
| `flt` | `flt_num_t` | **Floating-point** — a `sig` with an exponent and a target mantissa size. Includes `flt_num_safe_add`, which reports when a term no longer affects the result (useful as a series termination test). |
| `mod` | `mod_num_t` | **Modular arithmetic** over a `num` modulus. |
| `file` | `file_p` | Binary serialisation primitives; `sig`, `fxd` and `flt` build `*_save` / `*_load` on top of it. |

Values are stored little-endian as arrays of 64-bit limbs.

## Disk-backed numbers

```c
#include "mods/araucaria/lib/num/header.h"
#include "mods/araucaria/lib/num/struct.h"

araucaria_disk_config_t config = {
    .disk_path            = "./cache",  // must already exist
    .disk_threshold_bytes = 8192,       // bytes; larger allocations go to disk
};
araucaria_disk_config_set(&config);
```

Allocations whose backing size (in bytes) exceeds `disk_threshold_bytes` come
from an anonymous `mmap` over a temporary file that's `unlink`-ed
immediately, so it disappears when the number is freed or the process exits.
The default threshold is `UINT64_MAX` (nothing goes to disk);
`num_realloc_disk` (and the `sig` / `flt` equivalents) moves an
already-allocated value to disk on demand.

The file is created sparse, so a full disk would otherwise surface as `SIGBUS`
on the first write to an unbacked page. Every disk allocation checks
`disk_path` for free space first and fails there instead.

### Multiplying past RAM

`ram_budget_bytes` governs a multiply whose Schönhage–Strassen transform arrays
are disk-backed. It defaults to `0`, which works those arrays in place through
the mapping.

```c
araucaria_disk_config_t config = {
    .disk_path            = "./cache",
    .disk_threshold_bytes = U64(2) * 1024 * 1024 * 1024,
    .ram_budget_bytes     = U64(4) * 1024 * 1024 * 1024,
};
```

`ram_budget_bytes` is how much RAM one multiply may keep resident. For a
disk-backed array the FFT passes are fused into blocks of that size (divided by
the worker count), so the transform sweeps the array a few times instead of once
per stage, and each block is read into RAM and written back with explicit
`pread`/`pwrite` rather than faulted through the mapping. Keep it at or below
**RAM/2**: past what the page cache can hold, blocks are evicted mid-pass and
I/O multiplies.

`disk_threshold_bytes` decides which arrays reach disk at all. An array that
fits in RAM is faster left there, and a multiply holds two transform arrays at
once, so around **RAM/3** keeps every multiply that can run in RAM in RAM.

Scratch space is the binding constraint out of core. A transform array is
about twice the product, and a multiply holds two of them plus an operand, so
budget roughly **9× one operand**: 8 GB operands need ~72 GB of `disk_path`.

Every Schönhage–Strassen product is checked for length on the way out: a
product of `c1` and `c2` limbs has at most `c1 + c2` limbs, and at least
`c1 + c2 - 1` when both operands' top limbs are nonzero. A product that breaks
this aborts through `assert`, which stays live in production, instead of being
returned. The check catches a corrupted transform, which leaves garbage in the
zero padding above the product, but not damage confined below its top limbs.

A product whose transform arrays are on disk is also checked by value. The
operands are reduced modulo 2^64 - 59 from the limbs the transform reads, the
product from the limbs it assembles, and the product of the first two has to
equal the third; a mismatch aborts the same way. That covers everything between
reading the operands and assembling the product, whichever layer did the damage:
a wrong product of the right length included. It does not cover a product chunk
that was assembled right and written wrong, or a number damaged while it sat on
disk between two operations. A multiply whose arrays are in RAM is checked the
same way only while a [pointwise hook](#pointwise-hook) is set.

### Pointwise hook

Between its forward and inverse transforms, a Schönhage–Strassen multiply makes
`K` independent products of `n`-limb residues modulo 2^(64(n−1)) + 1.
`araucaria_pointwise_config_set` hands them to a function of the caller's, a GPU
for instance, and araucaria does everything else:

```c
// element i of a, at a + i * n, becomes a_i * b_i modulo 2^(64 (n - 1)) + 1, and
// b == a squares; returns how many of the leading elements it multiplied
static uint64_t pointwise(void *ctx, uint64_t *a, const uint64_t *b, uint64_t count, uint64_t n);

araucaria_pointwise_config_t hook = { .fn = pointwise, .ctx = NULL, .n_min = 9217 };
araucaria_pointwise_config_set(&hook);
```

- Products of elements below `n_min` limbs stay with araucaria, as do the
  multiplies inside one element's product.
- Each element is below the modulus on the way in, its top limb 0 or else 1
  with every other limb 0, and each product has to be on the way out.
- Worker threads call the function at once, each with its own run of
  consecutive elements. Whatever it leaves of a run, the elements past the count
  it returns, araucaria multiplies itself, so a device that fails part way costs
  only time.
- Set it between multiplies, never during one; `{0}` turns it off.
- While it is set, every product is checked by value as above, in RAM too.

## Saved numbers

`sig_num_save`, `fxd_num_save`, `flt_num_save` and the `file_write_*_num` calls
store a number's limbs followed by their residue modulo 2^64 - 59, the same
reduction the multiply check uses. Loading recomputes the residue from the limbs
as they are read and aborts through `assert` on a mismatch. That catches limbs
that changed between the write and the read: a bad write, a file damaged on
disk, a bad read. It covers the limbs and their count, not the other words
stored with them (sign, exponent, size), and not a number that was already
wrong when it was saved.

## Threading

Every heavy operation has a `*_threads` counterpart taking a thread count as
its last argument. The plain name is the sequential entry point and is exactly
the `*_threads` one called with `1`:

```c
num_p c = num_mul_threads(a, b, 8);   // consumes a and b, same as num_mul
```

| Module | Threaded entry points |
| --- | --- |
| `num` | `num_mul_threads`, `num_sqr_threads`, `num_pow_threads`, `num_div_threads`, `num_mod_threads`, `num_div_mod_threads`, `num_base_to_threads`, `num_display_dec_threads` |
| `sig` | `sig_num_mul_threads`, `sig_num_div_threads`, `sig_num_display_dec_threads` |
| `fxd` | `fxd_num_mul_threads`, `fxd_num_div_threads`, `fxd_num_mul_sig_threads`, `fxd_num_div_sig_threads`, `fxd_num_display_dec_threads` |
| `flt` | `flt_num_mul_threads`, `flt_num_div_threads`, `flt_num_mul_sig_threads`, `flt_num_div_sig_threads`, `flt_num_display_dec_threads` |

Rules:

- `threads` must be at least `1`; `1` runs the sequential path. Zero is an
  assertion failure, not undefined behaviour.
- Threads are created and joined inside the call. There is no pool that
  outlives it and no global state to initialise or tear down.
- The count is an upper bound, not a promise. Operands too small to be worth
  splitting run sequentially whatever is asked for. `num_mul_threads_ceiling`
  reports the limit a Schönhage–Strassen multiply of a given operand pair is
  clamped to, so a scheduler can size its request against the same number.
- Ownership is unchanged from the sequential call — the `*_threads` variant
  consumes and returns the same way.

Link with `-pthread`; the bundled makefiles already do.

### Estimating memory

`num_mul_estimate_memory(count_1, count_2, threads)` returns the time-weighted
average RAM, in bytes, a `num_mul_threads` of that shape holds live — a
scheduler can use it to decide how many multiplies to admit at once.

It reads `disk_threshold_bytes` and `ram_budget_bytes` from the configuration
set by `araucaria_disk_config_set`, so the estimate always describes the
multiply that would actually run. A buffer large enough to be `mmap`-ed is
charged at a fraction of its size, since the pages past the threshold are
reclaimable page cache. When `ram_budget_bytes` is set that fraction is also
capped by it, since the budget is what bounds a disk-backed buffer's resident
set. Past the size where that cap saturates, the charge stops growing with the
operands — a scheduler comparing two joins on it should expect the larger one
to charge no more, and sometimes slightly less.

`num_base_to_threads` schedules its own task pool on it. With
`pool_budget_bytes` set, a task starts only while the tasks running, it
included, are charged within the budget, each at the estimate of its first
product; a task always starts when none is running. The default `0` starts
every outstanding task at once. A piece waiting in the pool is trimmed to its
count, and one over `ram_budget_bytes` waits in a file-backed mapping, as the
conversion's powers of the base and their reciprocals do. With the budget set,
the powers and reciprocals of the levels the pool splits on are held in
file-backed mappings whatever their size, since only those levels' splits read
them. Every task, a leaf converting its whole subtree included, runs on its
share of the threads.

## Ownership

- **Operations consume their inputs.** `num_add`, `num_mul`, `num_pow`,
  `num_div_mod` and friends free or reuse the pointers passed to them; the
  returned pointer is the only valid one afterwards. To keep an operand
  alive, pass `num_copy(x)` instead of `x`.
- **Read-only operations do not.** Comparisons, predicates and display
  functions leave their arguments untouched.

In debug builds, `clu` tracks every allocation so `assert(clu_mem_is_empty())`
at the end of a program catches a missed `num_free`.

`mods/clu` is a separate memory-debugging library
([RenanSouza2/clu](https://github.com/RenanSouza2/clu)); `mods/macros` holds
the shared assert/test/integer macros
([RenanSouza2/c-macros](https://github.com/RenanSouza2/c-macros)).

## Upgrading

Changes that break a consuming project.

| Before | Now | Note |
| --- | --- | --- |
| `araucaria_disk_config_t.disk_threshold` | `.disk_threshold_bytes` | **Unit changed from limbs to bytes.** A field initialiser by name stops compiling, but a positional one does not — check any `araucaria_disk_config_t` you build. `1024` limbs is `8192` bytes. |
| `num_mul_estimate_memory(count_1, count_2, disk_threshold)` | `num_mul_estimate_memory(count_1, count_2, threads)` | Lost the threshold argument, which is now read from the configuration; gained a trailing `threads` argument, matching what will be passed to `num_mul_threads`. Pass `1` to keep the old meaning. |
| `araucaria_disk_config_get_threshold()` | — | Removed; the threshold is read from the configuration internally. |
| `num_estimate_ram_bytes(count, disk_threshold)` | — | Removed; it had no callers. |
| `araucaria_disk_config_t.is_set` | — | Removed from the struct. It was internal state in a caller-facing field, and the setter overwrote whatever was put there. `araucaria_disk_config_is_set()` stays, and now reports whether a `disk_path` was given. |

## Development

| Target | Alias | What it does |
| --- | --- | --- |
| `make build` | `b` | Optimised build (`-O3 -flto`) → `src/main.out` |
| `make dbg` | `d` | Debug build (ASan/UBSan/LeakSanitizer) → `src/debug.out` |
| `make test` | `t` | Build every module in debug mode and run its test suite |
| `make clean` | `c` | Remove objects, binaries and dependency files |
| `make lint` | `l` | Static checks over the test sources (requires `python3`) |

Each module under `lib/` has its own `test/` directory; see the module for
details. CI (`.github/workflows/test.yml`) builds and tests on Linux and
macOS, with and without the assembly inner loops.
