/* Standalone cold-start diagnostic. launch discards main's return chain. */
#include <slab.h>
#include <stdint.h>

#define RESULT (*(volatile unsigned char *)0x0600)
#define CHECK(x) do { if (!(x)) { RESULT = __LINE__; stop_probe(); } } while (0)
#define STACK 512
#define ROUNDS 32

extern void launch(void);
extern void checked_yield(void);
extern void stop_probe(void);

static maux_slab pool;
static unsigned char arena[2 * (STACK + 1)];
unsigned char *tops[2];
static volatile unsigned char visits[2];

/* Same activation path in both fibers. Check ownership as well as data:
 * static allocation must fail even when the first value happens to match. */
#ifdef __clang__
__attribute__((noinline))
#endif
static void round_trip(unsigned char id, unsigned char round)
{
    volatile unsigned char local[24];
    unsigned char i;
    unsigned char tag = id * 97 + round;
    CHECK((uintptr_t)local >= (uintptr_t)(tops[id] - STACK + 1));
    CHECK((uintptr_t)(local + sizeof local) <= (uintptr_t)tops[id]);
    for (i = 0; i < sizeof local; ++i)
        local[i] = tag + i;
    ++visits[id];
    checked_yield();
    CHECK(visits[1-id] == round + 1 + id);
    for (i = 0; i < sizeof local; ++i)
        CHECK(local[i] == (unsigned char)(tag + i));
    CHECK(tops[id][-STACK] == 0x5a);
}

static void worker(unsigned char id)
{
    unsigned char round;
    for (round = 0; round < ROUNDS; ++round)
        round_trip(id, round);
}

void first(void)
{
    worker(0);
    /* Resume the last checked call of fiber 1, then park here. */
    ++visits[0];
    checked_yield();
    RESULT = 0xfe;
    stop_probe();
}

void second(void)
{
    worker(1);
    CHECK(visits[0] == ROUNDS + 1 && visits[1] == ROUNDS);
    CHECK(arena[0] == 0x5a && arena[STACK] == 0x5a);
    RESULT = 0xaa;
    stop_probe();
}

int main(void)
{
    unsigned char i;
    CHECK(!maux_slab_init(&pool, arena, sizeof arena, STACK, 1));
    for (i = 0; i < 2; ++i) {
        unsigned char *p = maux_slab_alloc(&pool);
        CHECK(p == arena + i * STACK);
        p[0] = 0x5a;
        tops[i] = p + STACK;
    }
    launch();
    return 1;
}
