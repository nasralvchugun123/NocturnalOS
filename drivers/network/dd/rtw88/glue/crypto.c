/*
 * PROJECT:     NocturnalOS RTL8822CE wireless driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     SHA-1, HMAC, PBKDF2, the 802.11 PRF and AES key unwrap for WPA2-PSK
 * FILE:        drivers/network/dd/rtw88/glue/crypto.c
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "rtwcompat.h"
#include "crypto.h"

/* ---------------------------------------------------------------- SHA-1 */

#define ROL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))

static void sha1_block(u32 *h, const u8 *p)
{
    u32 w[80], a, b, c, d, e, t;
    int i;

    for (i = 0; i < 16; i++)
        w[i] = (u32)p[i * 4] << 24 | (u32)p[i * 4 + 1] << 16 | (u32)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (; i < 80; i++)
        w[i] = ROL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

    a = h[0]; b = h[1]; c = h[2]; d = h[3]; e = h[4];
    for (i = 0; i < 80; i++) {
        if (i < 20)
            t = ((b & c) | (~b & d)) + 0x5A827999;
        else if (i < 40)
            t = (b ^ c ^ d) + 0x6ED9EBA1;
        else if (i < 60)
            t = ((b & c) | (b & d) | (c & d)) + 0x8F1BBCDC;
        else
            t = (b ^ c ^ d) + 0xCA62C1D6;
        t += ROL(a, 5) + e + w[i];
        e = d; d = c; c = ROL(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

void sha1_init(struct sha1_ctx *c)
{
    c->h[0] = 0x67452301; c->h[1] = 0xEFCDAB89; c->h[2] = 0x98BADCFE;
    c->h[3] = 0x10325476; c->h[4] = 0xC3D2E1F0;
    c->len = 0;
}

void sha1_update(struct sha1_ctx *c, const void *data, size_t len)
{
    const u8 *p = data;
    size_t fill = (size_t)(c->len & 63);

    c->len += len;
    if (fill) {
        size_t take = min(len, 64 - fill);

        memcpy(c->buf + fill, p, take);
        p += take;
        len -= take;
        if (fill + take < 64)
            return;
        sha1_block(c->h, c->buf);
    }
    while (len >= 64) {
        sha1_block(c->h, p);
        p += 64;
        len -= 64;
    }
    memcpy(c->buf, p, len);
}

void sha1_final(struct sha1_ctx *c, u8 *out)
{
    u64 bits = c->len * 8;
    u8 pad = 0x80, zero = 0, lenb[8];
    int i;

    sha1_update(c, &pad, 1);
    while ((c->len & 63) != 56)
        sha1_update(c, &zero, 1);
    for (i = 0; i < 8; i++)
        lenb[i] = (u8)(bits >> (56 - i * 8));
    sha1_update(c, lenb, 8);
    for (i = 0; i < 20; i++)
        out[i] = (u8)(c->h[i / 4] >> (24 - (i % 4) * 8));
}

void hmac_sha1_vec(const u8 *key, size_t key_len, int n, const u8 *addr[], const size_t *len, u8 *mac)
{
    struct sha1_ctx c;
    u8 k[64], tk[20], pad[64];
    int i;

    if (key_len > 64) {
        sha1_init(&c);
        sha1_update(&c, key, key_len);
        sha1_final(&c, tk);
        key = tk;
        key_len = 20;
    }
    memset(k, 0, sizeof(k));
    memcpy(k, key, key_len);

    for (i = 0; i < 64; i++)
        pad[i] = k[i] ^ 0x36;
    sha1_init(&c);
    sha1_update(&c, pad, 64);
    for (i = 0; i < n; i++)
        sha1_update(&c, addr[i], len[i]);
    sha1_final(&c, mac);

    for (i = 0; i < 64; i++)
        pad[i] = k[i] ^ 0x5c;
    sha1_init(&c);
    sha1_update(&c, pad, 64);
    sha1_update(&c, mac, 20);
    sha1_final(&c, mac);
}

void hmac_sha1(const u8 *key, size_t key_len, const u8 *data, size_t data_len, u8 *mac)
{
    hmac_sha1_vec(key, key_len, 1, &data, &data_len, mac);
}

/* IEEE 802.11i passphrase to PMK: PBKDF2-SHA1, 4096 rounds, 32 bytes */
void pbkdf2_sha1(const char *pass, const u8 *ssid, size_t ssid_len, int iterations, u8 *out, size_t out_len)
{
    size_t pass_len = strlen(pass);
    u32 block = 1;

    while (out_len) {
        u8 cnt[4] = { (u8)(block >> 24), (u8)(block >> 16), (u8)(block >> 8), (u8)block };
        const u8 *addr[2] = { ssid, cnt };
        size_t len[2] = { ssid_len, 4 };
        u8 u[20], t[20];
        size_t take = min(out_len, (size_t)20);
        int i, j;

        hmac_sha1_vec((const u8 *)pass, pass_len, 2, addr, len, u);
        memcpy(t, u, 20);
        for (i = 1; i < iterations; i++) {
            hmac_sha1((const u8 *)pass, pass_len, u, 20, u);
            for (j = 0; j < 20; j++)
                t[j] ^= u[j];
        }
        memcpy(out, t, take);
        out += take;
        out_len -= take;
        block++;
    }
}

/* IEEE 802.11 PRF-n with HMAC-SHA1 */
void prf_sha1(const u8 *key, size_t key_len, const char *label, const u8 *data, size_t data_len,
              u8 *out, size_t out_len)
{
    u8 counter = 0, hash[20];
    size_t label_len = strlen(label) + 1;
    const u8 *addr[3] = { (const u8 *)label, data, &counter };
    size_t len[3] = { label_len, data_len, 1 };

    while (out_len) {
        size_t take = min(out_len, (size_t)20);

        hmac_sha1_vec(key, key_len, 3, addr, len, hash);
        memcpy(out, hash, take);
        out += take;
        out_len -= take;
        counter++;
    }
}

/* ---------------------------------------------------------------- AES-128 */

static const u8 sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16,
};

static u8 inv_sbox[256];

static u8 xtime(u8 x) { return (u8)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }

static u8 gmul(u8 a, u8 b)
{
    u8 p = 0;

    while (b) {
        if (b & 1)
            p ^= a;
        a = xtime(a);
        b >>= 1;
    }
    return p;
}

void aes128_expand(struct aes128 *ctx, const u8 *key)
{
    u8 *rk = ctx->rk;
    u8 rcon = 1, t[4];
    int i;

    if (!inv_sbox[0x63] && !inv_sbox[0]) {
        for (i = 0; i < 256; i++)
            inv_sbox[sbox[i]] = (u8)i;
    }

    memcpy(rk, key, 16);
    for (i = 16; i < 176; i += 4) {
        memcpy(t, rk + i - 4, 4);
        if (i % 16 == 0) {
            u8 x = t[0];

            t[0] = sbox[t[1]] ^ rcon;
            t[1] = sbox[t[2]];
            t[2] = sbox[t[3]];
            t[3] = sbox[x];
            rcon = xtime(rcon);
        }
        rk[i] = rk[i - 16] ^ t[0];
        rk[i + 1] = rk[i - 15] ^ t[1];
        rk[i + 2] = rk[i - 14] ^ t[2];
        rk[i + 3] = rk[i - 13] ^ t[3];
    }
}

static void add_round_key(u8 *s, const u8 *rk)
{
    int i;

    for (i = 0; i < 16; i++)
        s[i] ^= rk[i];
}

void aes128_encrypt(const struct aes128 *ctx, const u8 *in, u8 *out)
{
    u8 s[16], t[16];
    int r, c, i;

    memcpy(s, in, 16);
    add_round_key(s, ctx->rk);
    for (r = 1; r <= 10; r++) {
        for (i = 0; i < 16; i++)
            s[i] = sbox[s[i]];
        /* shift rows: state is column-major */
        for (c = 0; c < 4; c++)
            for (i = 0; i < 4; i++)
                t[c * 4 + i] = s[((c + i) % 4) * 4 + i];
        if (r != 10) {
            for (c = 0; c < 4; c++) {
                u8 *col = t + c * 4, a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];

                s[c * 4] = gmul(a0, 2) ^ gmul(a1, 3) ^ a2 ^ a3;
                s[c * 4 + 1] = a0 ^ gmul(a1, 2) ^ gmul(a2, 3) ^ a3;
                s[c * 4 + 2] = a0 ^ a1 ^ gmul(a2, 2) ^ gmul(a3, 3);
                s[c * 4 + 3] = gmul(a0, 3) ^ a1 ^ a2 ^ gmul(a3, 2);
            }
        } else {
            memcpy(s, t, 16);
        }
        add_round_key(s, ctx->rk + r * 16);
    }
    memcpy(out, s, 16);
}

void aes128_decrypt(const struct aes128 *ctx, const u8 *in, u8 *out)
{
    u8 s[16], t[16];
    int r, c, i;

    memcpy(s, in, 16);
    add_round_key(s, ctx->rk + 160);
    for (r = 9; r >= 0; r--) {
        /* inverse shift rows */
        for (c = 0; c < 4; c++)
            for (i = 0; i < 4; i++)
                t[((c + i) % 4) * 4 + i] = s[c * 4 + i];
        for (i = 0; i < 16; i++)
            t[i] = inv_sbox[t[i]];
        add_round_key(t, ctx->rk + r * 16);
        if (r) {
            for (c = 0; c < 4; c++) {
                u8 *col = t + c * 4, a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];

                s[c * 4] = gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9);
                s[c * 4 + 1] = gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13);
                s[c * 4 + 2] = gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11);
                s[c * 4 + 3] = gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14);
            }
        } else {
            memcpy(s, t, 16);
        }
    }
    memcpy(out, s, 16);
}

/* RFC 3394 key unwrap; n is the number of 64-bit blocks of plaintext */
int aes_unwrap(const u8 *kek, int n, const u8 *cipher, u8 *plain)
{
    struct aes128 ctx;
    u8 a[8], b[16], *r;
    int i, j;

    aes128_expand(&ctx, kek);
    memcpy(a, cipher, 8);
    memcpy(plain, cipher + 8, 8 * n);

    for (j = 5; j >= 0; j--) {
        r = plain + (n - 1) * 8;
        for (i = n; i >= 1; i--) {
            u64 t = (u64)n * j + i;
            int k;

            memcpy(b, a, 8);
            for (k = 0; k < 8; k++)
                b[7 - k] ^= (u8)(t >> (k * 8));
            memcpy(b + 8, r, 8);
            aes128_decrypt(&ctx, b, b);
            memcpy(a, b, 8);
            memcpy(r, b + 8, 8);
            r -= 8;
        }
    }

    for (i = 0; i < 8; i++)
        if (a[i] != 0xa6)
            return -1;
    return 0;
}
