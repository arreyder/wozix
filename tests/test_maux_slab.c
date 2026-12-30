#include "slab.h"
#include <stdint.h>

#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)

static maux_slab pool;
static maux_slab_info info;
static unsigned char arena[4 * 513];

static int exercise(void)
{
    unsigned char *a, *b, *c, *d;
    CHECK(!maux_slab_init(&pool, arena, sizeof arena, 512, 1));
    CHECK(maux_slab_free(&pool, arena) == -1);
    a = maux_slab_alloc(&pool);
    b = maux_slab_alloc(&pool);
    c = maux_slab_alloc(&pool);
    d = maux_slab_alloc(&pool);
    CHECK(a == arena && b == arena + 512 && c == arena + 1024 && d == arena + 1536);
    a[511] = 42;
    d[511] = 99;
    CHECK(!maux_slab_alloc(&pool));
    CHECK(maux_slab_free(&pool, b + 1) == -1);
    CHECK(maux_slab_free(&pool, arena + 2048) == -1);
    CHECK(!maux_slab_free(&pool, b));
    CHECK(!maux_slab_free(&pool, c));
    CHECK(maux_slab_free(&pool, b) == -1);
    CHECK(!maux_slab_stats(&pool, &info));
    CHECK(info.used == 2 && info.peak == 4 && info.capacity == 4 && info.block_size == 512);
    CHECK(maux_slab_alloc(&pool) == c && maux_slab_alloc(&pool) == b);
    CHECK(a[511] == 42 && d[511] == 99);
    CHECK(!maux_slab_free(&pool, a) && !maux_slab_free(&pool, b));
    CHECK(!maux_slab_free(&pool, c) && !maux_slab_free(&pool, d));
    CHECK(!maux_slab_stats(&pool, &info) && !info.used);
    return 0;
}

#ifdef SLAB_TARGET
int main(void)
{
    volatile unsigned char *result = (volatile unsigned char *)0x0600;
    result[0] = exercise();
    result[1] = sizeof pool;
    result[2] = sizeof info;
    result[3] = 0xaa;
    ((void (*)(void))0x0700)();
    return 0;
}
#else
#include <assert.h>
#include <string.h>
#include <stdio.h>

static void churn(size_t size, unsigned n)
{
    unsigned char buf[32768], *live[254] = {0};
    unsigned used = 0, peak = 0, i, j;
    uint32_t seed = 17;
    size_t bytes = n * (size + 1);
    assert(bytes < sizeof buf);
    buf[bytes] = 123;
    assert(!maux_slab_init(&pool, buf, bytes, size, 1));
    for (i = 0; i < 100000; i++) {
        seed = seed * 1664525u + 1013904223u;
        j = (seed >> 8) % n;
        if (live[j]) {
            for (size_t k = 0; k < size; k++)
                assert(live[j][k] == j);
            assert(!maux_slab_free(&pool, live[j]));
            assert(maux_slab_free(&pool, live[j]) == -1);
            live[j] = NULL;
            used--;
        } else {
            live[j] = maux_slab_alloc(&pool);
            assert(live[j] && live[j] >= buf && live[j] < buf + n * size);
            assert((live[j] - buf) % size == 0);
            memset(live[j], j, size);
            if (++used > peak)
                peak = used;
        }
        assert(!maux_slab_stats(&pool, &info));
        assert(info.used == used && info.peak == peak && info.capacity == n);
    }
    for (i = 0; i < n; i++)
        if (live[i])
            assert(!maux_slab_free(&pool, live[i]));
    memset(buf, 0, n * size);
    for (i = 0; i < n; i++) {
        unsigned char *p = maux_slab_alloc(&pool);
        assert(p && !*p);
        *p = 1;
    }
    assert(!maux_slab_alloc(&pool) && buf[bytes] == 123);
}

int main(void)
{
    _Alignas(16) unsigned char b[1024];
    assert(!exercise());
    assert(maux_slab_init(NULL, b, 100, 8, 1));
    assert(maux_slab_init(&pool, NULL, 100, 8, 1));
    assert(maux_slab_init(&pool, &pool, sizeof pool, 1, 1));
    assert(maux_slab_init(&pool, b, 0, 1, 1));
    assert(maux_slab_init(&pool, b, 8, 8, 1));
    assert(maux_slab_init(&pool, b, 100, 0, 1));
    assert(maux_slab_init(&pool, b, SIZE_MAX, 1, 1));
    assert(maux_slab_init(&pool, b, 100, SIZE_MAX, 1));
    assert(maux_slab_init(&pool, b, 100, 8, 0));
    assert(maux_slab_init(&pool, b, 100, 9, 3));
    assert(maux_slab_init(&pool, b + 1, 100, 8, 8));
    assert(maux_slab_init(&pool, b, 100, 8, 16));
    assert(!maux_slab_init(&pool, b + 16, 100, 16, 16));
    assert(maux_slab_alloc(&pool) == b + 16);
    assert(maux_slab_free(&pool, b) && maux_slab_free(&pool, b + 116));
    assert(maux_slab_free(&pool, NULL) && maux_slab_free(NULL, b));
    assert(!maux_slab_alloc(NULL) && maux_slab_stats(NULL, &info));
    assert(maux_slab_stats(&pool, NULL));
    assert(!maux_slab_init(&pool, b, sizeof b, 1, 1));
    assert(!maux_slab_stats(&pool, &info) && info.capacity == 254);
    churn(1, 254);
    churn(37, 173);
    churn(1024, 31);
    churn(512, 1);
    puts("slab: PASS (400000 churn operations)");
    return 0;
}
#endif
