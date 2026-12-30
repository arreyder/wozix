#!/usr/bin/env python3
"""a2pw.py -- the maux password hash (apps/maux/pwhash.h) in Python (A2-893).

  a2pw.py hash SALT PASSWORD      the 16-character /etc/passwd field
  a2pw.py check FIELD PASSWORD    exit 0 if it matches

apps/maux/pwhash_host_test.c holds the C and this to the same values; the
workstation card's /etc/passwd is seeded with it."""
import sys

ALPHA = './0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz'
ROUNDS = 16
MAXLEN = 24
M = 0xFFFFFFFF


def xtea(v0, v1, k):
    s = 0
    for _ in range(32):
        v0 = (v0 + ((((v1 << 4) ^ (v1 >> 5)) + v1) ^ (s + k[s & 3]))) & M
        s = (s + 0x9E3779B9) & M
        v1 = (v1 + ((((v0 << 4) ^ (v0 >> 5)) + v0) ^ (s + k[(s >> 11) & 3]))) & M
    return v0, v1


def le32(b):
    return b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24


def pw_hash(pw, salt):
    pw = pw.encode()[:MAXLEN]
    salt = salt.encode()
    assert len(salt) == 4
    n_len = len(pw)
    h0 = le32(salt)
    h1 = (~h0 & M) ^ (n_len << 24 | 0x00A2A2A2)
    for rnd in range(ROUNDS):
        n = 0
        while n == 0 or n < n_len:
            blk = bytes((pw[n + i] if n + i < n_len else 0) for i in range(12)) + salt
            k = [le32(blk[4 * i:4 * i + 4]) for i in range(4)]
            k[0] ^= rnd
            k[3] ^= n
            e0, e1 = xtea(h0, h1, k)
            h0 ^= e0
            h1 ^= e1
            n += 12
    out = '$' + salt.decode()
    for _ in range(11):
        out += ALPHA[h0 & 63]
        h0 = ((h0 >> 6) | (h1 << 26)) & M
        h1 >>= 6
    return out


def check(field, pw):
    if not field:
        return True
    return field[0] == '$' and len(field) == 16 and pw_hash(pw, field[1:5]) == field


if __name__ == '__main__':
    if len(sys.argv) == 4 and sys.argv[1] == 'hash':
        print(pw_hash(sys.argv[3], sys.argv[2]))
    elif len(sys.argv) == 4 and sys.argv[1] == 'check':
        sys.exit(0 if check(sys.argv[2], sys.argv[3]) else 1)
    else:
        sys.exit(__doc__)
