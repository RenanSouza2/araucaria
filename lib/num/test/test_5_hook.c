#define NAME "hook"
#include "behavior.c"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>



// 2^64 - 59
constexpr uint64_t hook_residue_prime = UINT64_MAX - 58;

// NUM mod hook_residue_prime
static uint64_t num_residue(num_p num)
{
    uint64_t res = 0;
    for(uint64_t i=num->count; i>0; i--)
    {
        res = LOW(U128HL(res, num->chunk[i-1]) % hook_residue_prime);
    }
    return res;
}

static _Atomic uint64_t hook_calls;

static bool hook_limbs_zero(const uint64_t * limbs, uint64_t count)
{
    for(uint64_t k=0; k<count; k++)
    {
        if(limbs[k])
        {
            return false;
        }
    }
    return true;
}

// A B modulo 2^(64 (n - 1)) + 1 into A, both below the modulus; PROD holds 2n limbs
static void hook_mul_mod(uint64_t * a, const uint64_t * b, uint64_t n, uint64_t * prod)
{
    uint64_t m = n - 1;

    memset(prod, 0, 2 * n * sizeof(uint64_t));
    for(uint64_t i=0; i<n; i++)
    {
        uint64_t carry = 0;
        for(uint64_t j=0; j<n; j++)
        {
            uint128_t t = MUL(a[i], b[j]) + prod[i + j] + carry;
            prod[i + j] = LOW(t);
            carry = HIGH(t);
        }
        prod[i + n] = carry;
    }

    // prod is lo + 2^N (hi + 2^N top), and 2^N is -1: lo - hi + top
    uint64_t borrow = 0;
    for(uint64_t k=0; k<m; k++)
    {
        uint64_t diff = prod[k] - prod[m + k];
        uint64_t under = prod[k] < prod[m + k];
        prod[k] = diff - borrow;
        borrow = under | (diff < borrow);
    }
    int64_t sign = -(int64_t)borrow;

    uint128_t add = U128HL(prod[(2 * m) + 1], prod[2 * m]);
    for(uint64_t k=0; k<m && add; k++)
    {
        add += prod[k];
        prod[k] = LOW(add);
        add = HIGH(add);
    }
    sign += (int64_t)LOW(add);

    while(sign < 0)
    {
        uint64_t k = 0;
        while(k < m && ++prod[k] == 0)
        {
            k++;
        }
        sign += (k == m) ? 2 : 1;
    }

    while(sign > 1 || (sign == 1 && !hook_limbs_zero(prod, m)))
    {
        uint64_t k = 0;
        while(k < m && prod[k]-- == 0)
        {
            k++;
        }
        sign -= (k == m) ? 2 : 1;
    }

    memcpy(a, prod, m * sizeof(uint64_t));
    a[m] = (uint64_t)sign;
}

// of every three calls one multiplies all, one the first half and one none, so
// araucaria multiplies the rest itself
static uint64_t hook_cpu(void * ctx, uint64_t * a, const uint64_t * b, uint64_t count, uint64_t n)
{
    (void)ctx;
    uint64_t turn = atomic_fetch_add(&hook_calls, 1) % 3;
    uint64_t done = turn == 0 ? count : (turn == 1 ? count / 2 : 0);

    uint64_t * prod = malloc(2 * n * sizeof(uint64_t));
    assert(prod);
    for(uint64_t i=0; i<done; i++)
    {
        hook_mul_mod(&a[i * n], &b[i * n], n, prod);
    }
    free(prod);
    return done;
}

// 5000 limbs make elements below the recursive threshold, 20000 above it
static void test_fuzz_num_ssm_hook(bool show)
{
    TEST_FN_OPEN

    #define TEST_FUZZ_NUM_SSM_HOOK_MUL(TAG, COUNT, RUNS, THREADS)                          \
    {                                                                                       \
        TEST_FUZZ_CASE_OPEN(TAG, RUNS)                                                      \
        {                                                                                   \
            fuzz_seed(_tag);                                                                \
            uint64_t calls = atomic_load(&hook_calls);                                      \
            num_p num_1 = num_create_rand(COUNT);                                           \
            num_p num_2 = num_create_rand(COUNT);                                           \
            num_p num_res_1 = num_mul_threads(num_copy(num_1), num_copy(num_2), THREADS);   \
            num_p num_res_2 = num_mul_classic(num_1, num_2);                                \
            assert(num_eq_dbg(num_res_1, num_res_2));                                       \
            num_free(num_1);                                                                \
            num_free(num_2);                                                                \
            assert(atomic_load(&hook_calls) > calls);                                       \
        }                                                                                   \
        TEST_FUZZ_CASE_CLOSE                                                                \
    }

    TEST_FUZZ_NUM_SSM_HOOK_MUL(1, 5000, 4, 1)
    TEST_FUZZ_NUM_SSM_HOOK_MUL(2, 5000, 4, 4)
    TEST_FUZZ_NUM_SSM_HOOK_MUL(3, 20000, 2, 1)
    TEST_FUZZ_NUM_SSM_HOOK_MUL(4, 20000, 2, 4)

    #undef TEST_FUZZ_NUM_SSM_HOOK_MUL

    #define TEST_FUZZ_NUM_SSM_HOOK_SQR(TAG, COUNT, RUNS, THREADS)       \
    {                                                                   \
        TEST_FUZZ_CASE_OPEN(TAG, RUNS)                                  \
        {                                                               \
            fuzz_seed(_tag);                                            \
            uint64_t calls = atomic_load(&hook_calls);                  \
            num_p num = num_create_rand(COUNT);                         \
            num_p num_res_1 = num_sqr_threads(num_copy(num), THREADS);  \
            num_p num_res_2 = num_sqr_classic(num);                     \
            assert(num_eq_dbg(num_res_1, num_res_2));                   \
            assert(atomic_load(&hook_calls) > calls);                   \
        }                                                               \
        TEST_FUZZ_CASE_CLOSE                                            \
    }

    TEST_FUZZ_NUM_SSM_HOOK_SQR(5, 5000, 4, 1)
    TEST_FUZZ_NUM_SSM_HOOK_SQR(6, 5000, 4, 4)
    TEST_FUZZ_NUM_SSM_HOOK_SQR(7, 20000, 2, 1)
    TEST_FUZZ_NUM_SSM_HOOK_SQR(8, 20000, 2, 4)

    #undef TEST_FUZZ_NUM_SSM_HOOK_SQR

    TEST_FN_CLOSE
}

// 16 threads need 131072 limbs in the shorter operand (num_mul_threads_ceiling)
static void test_fuzz_num_ssm_hook_wide(bool show)
{
    TEST_FN_OPEN

    #define TEST_FUZZ_NUM_SSM_HOOK_WIDE_MUL(TAG, COUNT_1, COUNT_2, RUNS, THREADS)   \
    {                                                                               \
        TEST_FUZZ_CASE_OPEN(TAG, RUNS)                                              \
        {                                                                           \
            fuzz_seed(_tag);                                                        \
            num_p num_1 = num_create_rand(COUNT_1);                                 \
            num_p num_2 = num_create_rand(COUNT_2);                                 \
            uint128_t res = MUL(num_residue(num_1), num_residue(num_2));            \
            num_p num_res = num_mul_threads(num_1, num_2, THREADS);                 \
            assert(uint64(num_residue(num_res), LOW(res % hook_residue_prime)));    \
            num_free(num_res);                                                      \
        }                                                                           \
        TEST_FUZZ_CASE_CLOSE                                                        \
    }

    TEST_FUZZ_NUM_SSM_HOOK_WIDE_MUL(1, 131072, 131072, 2, 16)
    TEST_FUZZ_NUM_SSM_HOOK_WIDE_MUL(2, 300000, 300000, 1, 16)
    TEST_FUZZ_NUM_SSM_HOOK_WIDE_MUL(3, 140000, 400000, 1, 16)

    #undef TEST_FUZZ_NUM_SSM_HOOK_WIDE_MUL

    #define TEST_FUZZ_NUM_SSM_HOOK_WIDE_SQR(TAG, COUNT, RUNS, THREADS)              \
    {                                                                               \
        TEST_FUZZ_CASE_OPEN(TAG, RUNS)                                              \
        {                                                                           \
            fuzz_seed(_tag);                                                        \
            num_p num = num_create_rand(COUNT);                                     \
            uint64_t res_num = num_residue(num);                                    \
            uint128_t res = MUL(res_num, res_num);                                  \
            num_p num_res = num_sqr_threads(num, THREADS);                          \
            assert(uint64(num_residue(num_res), LOW(res % hook_residue_prime)));    \
            num_free(num_res);                                                      \
        }                                                                           \
        TEST_FUZZ_CASE_CLOSE                                                        \
    }

    TEST_FUZZ_NUM_SSM_HOOK_WIDE_SQR(4, 131072, 2, 16)
    TEST_FUZZ_NUM_SSM_HOOK_WIDE_SQR(5, 300000, 1, 16)

    #undef TEST_FUZZ_NUM_SSM_HOOK_WIDE_SQR

    TEST_FN_CLOSE
}



static void test_num_hook()
{
    TEST_LIB

    bool show = false;

    araucaria_pointwise_config_t hook = { .fn = hook_cpu };
    araucaria_pointwise_config_set(&hook);

    araucaria_disk_config_t config = {
        .disk_path = "./cache",
        .disk_threshold_bytes = 8192,
        .ram_budget_bytes = U64(8) * 1024 * 1024
    };
    araucaria_disk_config_set(&config);

    test_all(show);
    test_fuzz_num_ssm_hook(show);

    // keeps every worker's share above the 1 MiB cache block for 16 workers
    config.ram_budget_bytes = U64(32) * 1024 * 1024;
    araucaria_disk_config_set(&config);

    test_fuzz_num_ssm_hook_wide(show);

    // in RAM the transforms are neither staged nor read back for the product's check
    config.disk_threshold_bytes = UINT64_MAX;
    araucaria_disk_config_set(&config);

    test_fuzz_num_ssm_hook(show);
    test_fuzz_num_ssm_hook_wide(show);

    araucaria_pointwise_config_set(&(araucaria_pointwise_config_t){0});

    TEST_ASSERT_MEM_EMPTY
}



int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    test_seed_init();
    test_num_hook();
    printf("\n\n\tTest successful\n\n");
    return 0;
}
