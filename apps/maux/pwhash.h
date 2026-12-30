/* pwhash.h -- the password hash of /etc/passwd (A2-893).
 *
 * "$" + 4 salt characters + 11 hash characters, from "./0-9A-Za-z": 16
 * characters in the passwd file's second field. A blank field is no
 * password, anything else that does not start with "$" (the old "x", "*")
 * is a locked account.
 *
 * The hash is Davies-Meyer over XTEA: the 64-bit state is encrypted under the
 * 128-bit block (12 password characters, then the salt) and XORed back in,
 * for every block of the password, PW_ROUNDS times (the round number goes
 * into the key). One block is 49,000 cycles a round on a 65C02, so a password
 * of up to 12 characters takes 0.8 s to check and one of 24 takes 1.7 s; it is
 * small, and salted, so equal passwords differ and a table of hashes is no use; it is
 * not a defence against a fast offline guess of a short password, which is
 * what a hash readable in /etc/passwd allows. scripts/a2pw.py is the same
 * function in Python (the card is seeded with it); pwhash_host_test.c holds
 * the two to the same values. */
#ifndef MAUX_PWHASH_H
#define MAUX_PWHASH_H

#include <stdint.h>

#define PW_ROUNDS  16
#define PW_MAXLEN  24                   /* characters used: two blocks */
#define PW_FIELD   17                   /* the field and its NUL */

static const char pw_alpha[] =
    "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";

/* A password lives in a process's memory, and a freed bank keeps what it
 * held (a warm respawn, or the next process that gets it, reads it as
 * uncleared): whoever has had one in a buffer wipes it. volatile, so the
 * stores are not optimised away. */
static void pw_wipe(void *p, unsigned n)
{
    volatile uint8_t *q = (volatile uint8_t *)p;

    while (n--)
        *q++ = 0;
}

static void pw_xtea(uint32_t *v, const uint32_t *k)
{
    uint32_t v0 = v[0], v1 = v[1], sum = 0;
    uint8_t i;

    for (i = 0; i < 32; i++) {
        v0 += (((v1 << 4) ^ (v1 >> 5)) + v1) ^ (sum + k[sum & 3]);
        sum += 0x9E3779B9UL;
        v1 += (((v0 << 4) ^ (v0 >> 5)) + v0) ^ (sum + k[(sum >> 11) & 3]);
    }
    v[0] = v0;
    v[1] = v1;
}

static uint32_t pw_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

/* out: PW_FIELD bytes. salt: 4 characters. */
static __attribute__((unused)) void pw_hash(const char *pw, const char *salt, char *out)
{
    uint32_t h[2], k[4];
    uint8_t blk[16], n = 0, round, i, c;
    uint8_t len = 0;

    while (pw[len] && len < PW_MAXLEN)
        len++;
    h[0] = pw_le32((const uint8_t *)salt);
    h[1] = ~h[0] ^ ((uint32_t)len << 24 | 0x00A2A2A2UL);
    for (round = 0; round < PW_ROUNDS; round++) {
        for (n = 0; n == 0 || n < len; n += 12) {
            for (i = 0; i < 12; i++)
                blk[i] = (uint8_t)(n + i < len ? pw[n + i] : 0);
            for (i = 0; i < 4; i++)
                blk[12 + i] = (uint8_t)salt[i];
            for (i = 0; i < 4; i++)
                k[i] = pw_le32(blk + 4 * i);
            k[0] ^= round;
            k[3] ^= n;
            {
                uint32_t e[2];

                e[0] = h[0];
                e[1] = h[1];
                pw_xtea(e, k);
                h[0] ^= e[0];
                h[1] ^= e[1];
            }
        }
    }
    out[0] = '$';
    for (i = 0; i < 4; i++)
        out[1 + i] = salt[i];
    /* 64 bits as 11 characters of 6, low bits first */
    for (i = 0; i < 11; i++) {
        c = (uint8_t)(h[0] & 63);
        h[0] = h[0] >> 6 | h[1] << 26;
        h[1] >>= 6;
        out[5 + i] = pw_alpha[c];
    }
    out[16] = 0;
    pw_wipe(blk, sizeof blk);           /* what the key was made of */
    pw_wipe(k, sizeof k);
    pw_wipe(h, sizeof h);
}

/* 1 if the stored field accepts pw: a hash it reproduces, or no password at
 * all. A locked field ("x", "*", short or damaged) accepts nothing. */
static __attribute__((unused)) int pw_check(const char *stored, const char *pw)
{
    char again[PW_FIELD];
    uint8_t i, diff = 0;

    if (!stored[0])
        return 1;
    if (stored[0] != '$')
        return 0;
    for (i = 0; i < 16; i++)
        if (!stored[i])
            return 0;
    if (stored[16])
        return 0;
    pw_hash(pw, stored + 1, again);
    for (i = 0; i < 16; i++)
        diff |= (uint8_t)(again[i] ^ stored[i]);
    return diff == 0;
}

#endif
