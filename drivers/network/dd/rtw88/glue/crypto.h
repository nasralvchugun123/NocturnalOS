/*
 * PROJECT:     NocturnalOS RTL8822CE wireless driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     WPA2 crypto primitives
 * FILE:        drivers/network/dd/rtw88/glue/crypto.h
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#ifndef _RTW_CRYPTO_H_
#define _RTW_CRYPTO_H_

struct sha1_ctx { u32 h[5]; u64 len; u8 buf[64]; };
struct aes128 { u8 rk[176]; };

void sha1_init(struct sha1_ctx *c);
void sha1_update(struct sha1_ctx *c, const void *data, size_t len);
void sha1_final(struct sha1_ctx *c, u8 *out);
void hmac_sha1_vec(const u8 *key, size_t key_len, int n, const u8 *addr[], const size_t *len, u8 *mac);
void hmac_sha1(const u8 *key, size_t key_len, const u8 *data, size_t data_len, u8 *mac);
void pbkdf2_sha1(const char *pass, const u8 *ssid, size_t ssid_len, int iterations, u8 *out, size_t out_len);
void prf_sha1(const u8 *key, size_t key_len, const char *label, const u8 *data, size_t data_len,
              u8 *out, size_t out_len);
void aes128_expand(struct aes128 *ctx, const u8 *key);
void aes128_encrypt(const struct aes128 *ctx, const u8 *in, u8 *out);
void aes128_decrypt(const struct aes128 *ctx, const u8 *in, u8 *out);
int aes_unwrap(const u8 *kek, int n, const u8 *cipher, u8 *plain);

#endif
