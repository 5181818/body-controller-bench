/**
  ******************************************************************************
  * @file    sha256.c
  * @brief   SHA-256 实现（FIPS 180-4），分块流式接口，无外部依赖
  ******************************************************************************
  * @note    与 BodyLoader/Core/Src/sha256.c 为同一份拷贝（勿单边改）。
  */
#include "sha256.h"

#include <string.h>

/* FIPS 180-4 初始哈希值 */
static const uint32_t K[64] = {
    0x428A2F98U, 0x71374491U, 0xB5C0FBCFU, 0xE9B5DBA5U,
    0x3956C25BU, 0x59F111F1U, 0x923F82A4U, 0xAB1C5ED5U,
    0xD807AA98U, 0x12835B01U, 0x243185BEU, 0x550C7DC3U,
    0x72BE5D74U, 0x80DEB1FEU, 0x9BDC06A7U, 0xC19BF174U,
    0xE49B69C1U, 0xEFBE4786U, 0x0FC19DC6U, 0x240CA1CCU,
    0x2DE92C6FU, 0x4A7484AAU, 0x5CB0A9DCU, 0x76F988DAU,
    0x983E5152U, 0xA831C66DU, 0xB00327C8U, 0xBF597FC7U,
    0xC6E00BF3U, 0xD5A79147U, 0x06CA6351U, 0x14292967U,
    0x27B70A85U, 0x2E1B2138U, 0x4D2C6DFCU, 0x53380D13U,
    0x650A7354U, 0x766A0ABBU, 0x81C2C92EU, 0x92722C85U,
    0xA2BFE8A1U, 0xA81A664BU, 0xC24B8B70U, 0xC76C51A3U,
    0xD192E819U, 0xD6990624U, 0xF40E3585U, 0x106AA070U,
    0x19A4C116U, 0x1E376C08U, 0x2748774CU, 0x34B0BCB5U,
    0x391C0CB3U, 0x4ED8AA4AU, 0x5B9CCA4FU, 0x682E6FF3U,
    0x748F82EEU, 0x78A5636FU, 0x84C87814U, 0x8CC70208U,
    0x90BEFFFAU, 0xA4506CEBU, 0xBEF9A3F7U, 0xC67178F2U
};

#define ROTR(x, n)   (((x) >> (n)) | ((x) << (32U - (n))))
#define CH(x, y, z)  (((x) & (y)) ^ (~(x) & (z)))
#define MAJ(x, y, z) (((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))
#define EP0(x)       (ROTR(x, 2U) ^ ROTR(x, 13U) ^ ROTR(x, 22U))
#define EP1(x)       (ROTR(x, 6U) ^ ROTR(x, 11U) ^ ROTR(x, 25U))
#define SIG0(x)      (ROTR(x, 7U) ^ ROTR(x, 18U) ^ ((x) >> 3U))
#define SIG1(x)      (ROTR(x, 17U) ^ ROTR(x, 19U) ^ ((x) >> 10U))

static void sha256_transform(sha256_ctx *ctx, const uint8_t block[64])
{
    uint32_t w[64];
    uint32_t a, b, c, d, e, f, g, h;
    uint32_t t1, t2;
    uint32_t i;

    /* 大端取入消息调度 */
    for (i = 0U; i < 16U; i++)
    {
        w[i] = ((uint32_t)block[i * 4U] << 24) |
               ((uint32_t)block[(i * 4U) + 1U] << 16) |
               ((uint32_t)block[(i * 4U) + 2U] << 8) |
               ((uint32_t)block[(i * 4U) + 3U]);
    }
    for (i = 16U; i < 64U; i++)
    {
        w[i] = SIG1(w[i - 2U]) + w[i - 7U] + SIG0(w[i - 15U]) + w[i - 16U];
    }

    a = ctx->state[0]; b = ctx->state[1]; c = ctx->state[2]; d = ctx->state[3];
    e = ctx->state[4]; f = ctx->state[5]; g = ctx->state[6]; h = ctx->state[7];

    for (i = 0U; i < 64U; i++)
    {
        t1 = h + EP1(e) + CH(e, f, g) + K[i] + w[i];
        t2 = EP0(a) + MAJ(a, b, c);
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }

    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

void sha256_init(sha256_ctx *ctx)
{
    ctx->state[0] = 0x6A09E667U; ctx->state[1] = 0xBB67AE85U;
    ctx->state[2] = 0x3C6EF372U; ctx->state[3] = 0xA54FF53AU;
    ctx->state[4] = 0x510E527FU; ctx->state[5] = 0x9B05688CU;
    ctx->state[6] = 0x1F83D9ABU; ctx->state[7] = 0x5BE0CD19U;
    ctx->bitlen  = 0U;
    ctx->buflen  = 0U;
}

void sha256_update(sha256_ctx *ctx, const uint8_t *data, uint32_t len)
{
    uint32_t i;

    for (i = 0U; i < len; i++)
    {
        ctx->buf[ctx->buflen++] = data[i];
        if (ctx->buflen == 64U)
        {
            sha256_transform(ctx, ctx->buf);
            ctx->bitlen += 512U;
            ctx->buflen = 0U;
        }
    }
}

void sha256_final(sha256_ctx *ctx, uint8_t out[SHA256_DIGEST_SIZE])
{
    uint32_t i;
    uint32_t bitlen_hi;
    uint32_t bitlen_lo;
    uint64_t total_bits;

    /* 总位数 = 完整块累计 + 最后未满块的位数（2026-11-23 修复：原实现漏加
     * buflen*8，消息长度非 64B 整数倍时长度字段错误 -> 摘要与 PC hashlib 不符） */
    total_bits = ctx->bitlen + ((uint64_t)ctx->buflen * 8U);

    i = ctx->buflen;
    /* 填充：0x80 + 0x00...，末 8 字节放位长度（大端） */
    ctx->buf[i++] = 0x80U;
    if (i > 56U)
    {
        while (i < 64U) { ctx->buf[i++] = 0x00U; }
        sha256_transform(ctx, ctx->buf);
        i = 0U;
    }
    while (i < 56U) { ctx->buf[i++] = 0x00U; }

    bitlen_hi = (uint32_t)(total_bits >> 32);
    bitlen_lo = (uint32_t)(total_bits);
    ctx->buf[63] = (uint8_t)(bitlen_lo);
    ctx->buf[62] = (uint8_t)(bitlen_lo >> 8);
    ctx->buf[61] = (uint8_t)(bitlen_lo >> 16);
    ctx->buf[60] = (uint8_t)(bitlen_lo >> 24);
    ctx->buf[59] = (uint8_t)(bitlen_hi);
    ctx->buf[58] = (uint8_t)(bitlen_hi >> 8);
    ctx->buf[57] = (uint8_t)(bitlen_hi >> 16);
    ctx->buf[56] = (uint8_t)(bitlen_hi >> 24);
    sha256_transform(ctx, ctx->buf);

    for (i = 0U; i < 4U; i++)
    {
        out[i]       = (uint8_t)(ctx->state[0] >> (24U - (8U * i)));
        out[i + 4U]  = (uint8_t)(ctx->state[1] >> (24U - (8U * i)));
        out[i + 8U]  = (uint8_t)(ctx->state[2] >> (24U - (8U * i)));
        out[i + 12U] = (uint8_t)(ctx->state[3] >> (24U - (8U * i)));
        out[i + 16U] = (uint8_t)(ctx->state[4] >> (24U - (8U * i)));
        out[i + 20U] = (uint8_t)(ctx->state[5] >> (24U - (8U * i)));
        out[i + 24U] = (uint8_t)(ctx->state[6] >> (24U - (8U * i)));
        out[i + 28U] = (uint8_t)(ctx->state[7] >> (24U - (8U * i)));
    }
}

void sha256(const uint8_t *data, uint32_t len, uint8_t out[SHA256_DIGEST_SIZE])
{
    sha256_ctx ctx;

    sha256_init(&ctx);
    sha256_update(&ctx, data, len);
    sha256_final(&ctx, out);
}
