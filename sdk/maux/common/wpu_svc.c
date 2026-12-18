/* A2-1653: see wpu_svc.h. The CoGS HASH shortcut is LLVM-MOS only
 * (cogs_port/cogs_open are LLVM-only members, as in random.c); the
 * cc65 and HOST builds compile the identical software paths. */
#include <string.h>

#include <kstat.h>
#include <wpu.h>
#include <wpu_profile.h>
#include <wpu_svc.h>

#if defined(__clang__) && !defined(WPU_SVC_NO_COGS)
#define WPU_SVC_HAVE_COGS 1
#include <cogs.h>
#include <cogs_port.h>
#include <maux.h>        /* maux_poll */
#endif

/* --- detection --- */

static int hw_proves(unsigned capbit, unsigned slotcls)
{
    struct maux_kstat_hw hw;
    if (maux_kstat_hw(&hw) != 0)
        return 0;
    if (maux_hw_has(&hw, capbit))
        return 1;
    return maux_hw_slot_of(&hw, slotcls) >= 0;
}

int maux_wpu_svc_wpu(void)
{
    return maux_offload_enabled() && hw_proves(MAUX_CAP_WPU, MAUX_HW_SLOT_WPU);
}

int maux_wpu_svc_cogs(void)
{
    return maux_offload_enabled() && hw_proves(MAUX_CAP_COGS, MAUX_HW_SLOT_COGS);
}

/* --- POSIX cksum --- */

/* MMIO offsets mirror firmware/wpu-rp2350/wpu_mmio.h (op 6 = POSIX). */
#define SVC_R_ID      0x0
#define SVC_R_STATUS  0x1
#define SVC_R_CTRL    0x2
#define SVC_R_FEED    0x3
#define SVC_R_R0      0xC
#define SVC_OP_POSIX_INIT 6
#define SVC_OP_FINAL      5
#define SVC_MIN_CHUNK     16

static int svc_exec(unsigned op)
{
    unsigned spins = 0;
    wpu_reg_write(SVC_R_CTRL, (uint8_t)(0x80u | op));
    while (!(wpu_reg_read(SVC_R_STATUS) & 0x80u) && ++spins < 60000)
        ;
    return spins < 60000;
}

static uint32_t svc_rd32(unsigned reg)
{
    return (uint32_t)wpu_reg_read(reg) |
           ((uint32_t)wpu_reg_read(reg + 1) << 8) |
           ((uint32_t)wpu_reg_read(reg + 2) << 16) |
           ((uint32_t)wpu_reg_read(reg + 3) << 24);
}

static uint8_t svc_rd(void *ctx, unsigned off)
{
    (void)ctx;
    return wpu_reg_read(off);
}

static void svc_wr(void *ctx, unsigned off, uint8_t val)
{
    (void)ctx;
    wpu_reg_write(off, val);
}

static int svc_wpu_live(void)
{
    /* A2-1824 (GH16): ID 0x57 alone does not identify the card -- a
     * framed wpu_abi.h card answers it too.  Probe the profile
     * (read-only) and only treat a MMIO_V1 window as live, so a framed
     * card can never receive SVC_R_CTRL/SVC_R_FEED writes. */
    wpu_profile_dev_t dev;
    return maux_wpu_svc_wpu() && wpu_mmio_base() &&
           wpu_profile_bind(&dev, svc_rd, svc_wr, NULL) == 0 &&
           dev.profile == WPU_PROFILE_MMIO_V1;
}

void wpu_cksum_init(wpu_cksum_ctx *ctx)
{
    memset(ctx, 0, sizeof *ctx);
}

void wpu_cksum_update(wpu_cksum_ctx *ctx, const uint8_t *buf, size_t len)
{
    size_t i;
    ctx->len_lo += (uint32_t)len;
    if (ctx->len_lo < (uint32_t)len)
        ctx->len_hi++;
    if (ctx->on_device) {
        for (i = 0; i < len; ++i)
            wpu_reg_write(SVC_R_FEED, buf[i]);
        return;
    }
    if (!ctx->started && len >= SVC_MIN_CHUNK && svc_wpu_live()) {
        if (svc_exec(SVC_OP_POSIX_INIT)) {
            ctx->on_device = 1;
            ctx->started = 1;
            for (i = 0; i < len; ++i)
                wpu_reg_write(SVC_R_FEED, buf[i]);
            return;
        }
    }
    ctx->started = 1;
    ctx->crc = wpu_crcposix_update_sw(ctx->crc, buf, len);
}

uint32_t wpu_cksum_len_lo(const wpu_cksum_ctx *ctx) { return ctx->len_lo; }

uint32_t wpu_cksum_finish(wpu_cksum_ctx *ctx)
{
    uint32_t lo = ctx->len_lo, hi = ctx->len_hi;
    if (ctx->on_device) {
        while (lo) {
            wpu_reg_write(SVC_R_FEED, (uint8_t)lo);
            lo >>= 8;
        }
        while (hi) {
            uint8_t b = (uint8_t)hi;
            wpu_reg_write(SVC_R_FEED, b);
            hi >>= 8;
        }
        if (svc_exec(SVC_OP_FINAL))
            return svc_rd32(SVC_R_R0);
        /* device vanished mid-stream: cannot re-seed; fall through
         * is wrong, so return the device-less equivalent marker.
         * (Unreachable with the synchronous model.) */
        return 0xFFFFFFFFu;
    }
    while (lo) {
        uint8_t b = (uint8_t)lo;
        ctx->crc = wpu_crcposix_update_sw(ctx->crc, &b, 1);
        lo >>= 8;
    }
    while (hi) {
        uint8_t b = (uint8_t)hi;
        ctx->crc = wpu_crcposix_update_sw(ctx->crc, &b, 1);
        hi >>= 8;
    }
    return ~ctx->crc;
}

uint32_t wpu_cksum(const uint8_t *buf, size_t len)
{
    wpu_cksum_ctx ctx;
    wpu_cksum_init(&ctx);
    wpu_cksum_update(&ctx, buf, len);
    return wpu_cksum_finish(&ctx);
}

/* --- SHA-256 (software core) --- */

static const uint32_t wpu_sha_k[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
};

#define RR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static uint32_t wpu_sha_w[64];
static void wpu_sha_block(uint32_t h[8], const uint8_t *p)
{
    uint32_t *w = wpu_sha_w;
    int i;
    for (i = 0; i < 16; ++i)
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];
    for (i = 16; i < 64; ++i) {
        uint32_t s0 = RR(w[i - 15], 7) ^ RR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = RR(w[i - 2], 17) ^ RR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    {   uint32_t a,b,c,d,e,f,g,hh;
        a=h[0]; b=h[1]; c=h[2]; d=h[3]; e=h[4]; f=h[5]; g=h[6]; hh=h[7];
        for (i = 0; i < 64; ++i) {
            uint32_t S1 = RR(e, 6) ^ RR(e, 11) ^ RR(e, 25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t t1 = hh + S1 + ch + wpu_sha_k[i] + w[i];
            uint32_t S0 = RR(a, 2) ^ RR(a, 13) ^ RR(a, 22);
            uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + mj;
            hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;
    }
}

void wpu_sha256_init(wpu_sha256_ctx *ctx)
{
    static const uint32_t h0[8] = {0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
                                   0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u};
    memset(ctx, 0, sizeof *ctx);
    memcpy(ctx->h, h0, sizeof h0);
}

void wpu_sha256_update(wpu_sha256_ctx *ctx, const uint8_t *buf, size_t len)
{
    { uint32_t b4 = (uint32_t)len;
      ctx->total_lo += b4;
      if (ctx->total_lo < b4)
          ctx->total_hi++; }
    while (len) {
        unsigned take = 64 - ctx->used;
        if (take > len) take = (unsigned)len;
        memcpy(ctx->block + ctx->used, buf, take);
        ctx->used += take;
        buf += take;
        len -= take;
        if (ctx->used == 64) {
            wpu_sha_block(ctx->h, ctx->block);
            ctx->used = 0;
        }
    }
}

void wpu_sha256_finish(wpu_sha256_ctx *ctx, uint8_t md[32])
{
    uint32_t bits_lo = ctx->total_lo << 3;
    uint32_t bits_hi = (ctx->total_hi << 3) | (ctx->total_lo >> 29);
    uint8_t pad = 0x80;
    int i;
    wpu_sha256_update(ctx, &pad, 1);
    pad = 0;
    while (ctx->used != 56)
        wpu_sha256_update(ctx, &pad, 1);
    for (i = 0; i < 8; ++i)
        ctx->block[63 - i] = (uint8_t)(i < 4 ? (bits_lo >> (i * 8))
                                            : (bits_hi >> ((i - 4) * 8)));
    wpu_sha_block(ctx->h, ctx->block);
    for (i = 0; i < 8; ++i) {
        md[i * 4]     = (uint8_t)(ctx->h[i] >> 24);
        md[i * 4 + 1] = (uint8_t)(ctx->h[i] >> 16);
        md[i * 4 + 2] = (uint8_t)(ctx->h[i] >> 8);
        md[i * 4 + 3] = (uint8_t)(ctx->h[i]);
    }
}

void wpu_sha256_sw(const uint8_t *buf, size_t len, uint8_t md[32])
{
    wpu_sha256_ctx ctx;
    wpu_sha256_init(&ctx);
    wpu_sha256_update(&ctx, buf, len);
    wpu_sha256_finish(&ctx, md);
}

#ifdef WPU_SVC_HAVE_COGS
static void wpu_cogs_yield(void)
{
    struct maux_tickinfo tick;
    if (maux_tick(&tick) == 0)
        (void)maux_poll(0, tick.ticks + 6);
}
#endif

void wpu_sha256_oneshot(const uint8_t *buf, size_t len, uint8_t md[32])
{
#ifdef WPU_SVC_HAVE_COGS
    if (len <= 0xFFFFu && maux_wpu_svc_cogs() &&
        cogs_aq_hash_worthwhile(1, (unsigned)len)) {
        static struct cogs_aq aq;
        static struct cogs_port port;
        if (cogs_open_default(&aq, &port, 0) == 0 &&
            cogs_aq_hash_once(&aq, buf, (unsigned)len, md, 10000,
                              wpu_cogs_yield) == 0)
            return;
    }
#endif
    wpu_sha256_sw(buf, len, md);
}

/* --- PackBits RLE --- */

static void rle_flush_lit(wpu_rle_enc_ctx *ctx, unsigned n)
{
    unsigned i;
    ctx->emit(ctx->ud, (uint8_t)(n - 1));
    for (i = 0; i < n; ++i)
        ctx->emit(ctx->ud, ctx->lit[i]);
    memmove(ctx->lit, ctx->lit + n, ctx->litlen - n);
    ctx->litlen = (uint8_t)(ctx->litlen - n);
}

void wpu_rle_enc_init(wpu_rle_enc_ctx *ctx, wpu_emit_fn emit, void *ud)
{
    memset(ctx, 0, sizeof *ctx);
    ctx->emit = emit;
    ctx->ud = ud;
}

void wpu_rle_enc_update(wpu_rle_enc_ctx *ctx, const uint8_t *buf, size_t len)
{
    size_t i;
    for (i = 0; i < len; ++i) {
        uint8_t b = buf[i];
        ctx->lit[ctx->litlen++] = b;
        if (ctx->litlen == 128) {
            /* a run ending exactly at the buffer edge still compresses */
            if (ctx->litlen >= 3 && ctx->lit[127] == ctx->lit[126] &&
                ctx->lit[126] == ctx->lit[125]) {
                unsigned run = 3;
                while (run < (unsigned)ctx->litlen &&
                       ctx->lit[ctx->litlen - 1 - run] == b)
                    ++run;
                if (run >= 3) {
                    if (ctx->litlen > run)
                        rle_flush_lit(ctx, ctx->litlen - run);
                    ctx->emit(ctx->ud, (uint8_t)(257u - run));
                    ctx->emit(ctx->ud, b);
                    ctx->litlen = 0;
                    continue;
                }
            }
            rle_flush_lit(ctx, 128);
            continue;
        }
        if (ctx->litlen >= 3 && b == ctx->lit[ctx->litlen - 2] &&
            b == ctx->lit[ctx->litlen - 3]) {
            /* trailing run reached 3: keep consuming the run here */
            unsigned run = 3;
            ++i;
            while (i < len && buf[i] == b && run < 128) {
                ++run;
                ++i;
            }
            --i;    /* outer loop ++i */
            if (ctx->litlen > run)
                rle_flush_lit(ctx, ctx->litlen - run);
            ctx->emit(ctx->ud, (uint8_t)(257u - run));
            ctx->emit(ctx->ud, b);
            ctx->litlen = 0;
        }
    }
}

void wpu_rle_enc_finish(wpu_rle_enc_ctx *ctx)
{
    if (ctx->litlen)
        rle_flush_lit(ctx, ctx->litlen);
}

void wpu_rle_dec_init(wpu_rle_dec_ctx *ctx, wpu_emit_fn emit, void *ud)
{
    memset(ctx, 0, sizeof *ctx);
    ctx->emit = emit;
    ctx->ud = ud;
}

void wpu_rle_dec_update(wpu_rle_dec_ctx *ctx, const uint8_t *buf, size_t len)
{
    size_t i = 0;
    while (i < len) {
        if (!ctx->valid) {
            uint8_t h = buf[i++];
            if (h == 0x80)
                continue;               /* NOP */
            ctx->valid = 1;
            ctx->left = (h < 0x80) ? (int)h + 1 : -(257 - (int)h);
            continue;
        }
        if (ctx->left > 0) {
            ctx->emit(ctx->ud, buf[i++]);
            if (--ctx->left == 0)
                ctx->valid = 0;
        } else {
            uint8_t b = buf[i++];
            int n = -ctx->left;
            while (n-- > 0)
                ctx->emit(ctx->ud, b);
            ctx->valid = 0;
        }
    }
}
