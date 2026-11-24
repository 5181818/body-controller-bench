/**
  ******************************************************************************
  * @file    sha256.h
  * @brief   SHA-256 摘要接口（App OTA 接收侧固件完整性校验用，无外部依赖）
  ******************************************************************************
  * @note    纯软件实现，分块 update 流式喂入；与 PC 端 hashlib.sha256 结果一致。
  *          与 BodyLoader/Core/Inc/sha256.h 为同一份拷贝（布局一致，勿单边改）。
  *          本项目未实现固件签名，SHA-256 仅做完整性校验（任务书 §13 红线声明）。
  */
#ifndef __SHA256_H
#define __SHA256_H

#include <stdint.h>
#include <stddef.h>

#define SHA256_DIGEST_SIZE      32U

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t  buf[64];
    uint32_t buflen;
} sha256_ctx;

void sha256_init(sha256_ctx *ctx);
void sha256_update(sha256_ctx *ctx, const uint8_t *data, uint32_t len);
void sha256_final(sha256_ctx *ctx, uint8_t out[SHA256_DIGEST_SIZE]);
/* 便捷函数：一次性摘要 */
void sha256(const uint8_t *data, uint32_t len, uint8_t out[SHA256_DIGEST_SIZE]);

#endif /* __SHA256_H */
