/**
  ******************************************************************************
  * @file    bootloader.c
  * @brief   CAN OTA Bootloader 核心逻辑
  ******************************************************************************
  * @note    决策树（与《Flash分区与链接脚本核对文档.md》§4.2/§7.3 一致）：
  *          CONFIRMED/EMPTY/ROLLBACK_DONE/RECEIVING -> 直接跳 App（无有效 App 则驻留）
  *          PENDING_CONFIRM -> trial=0（首次）：写 trial=1 后跳 App，给一次确认机会；
 *                             trial>=1（复位后仍未确认）-> 立即回滚（O10 试运行回滚）
  *          READY_TO_INSTALL -> 校验暂存区 -> 备份旧 App -> 擦 App 区 -> 搬运 -> 复验
  *                             -> 写 PENDING_CONFIRM -> 跳 App；任一步失败 -> 回滚
  *          INSTALLING（搬运中掉电）-> 备份区有效则回滚恢复，无效则驻留
  *
  *          红线（任务书）：掉电回滚未经真机实测前不得宣称"可靠掉电回滚"。
  *          本模块无 RTOS、无中断（仅 SysTick 时基），跳转前按 §7.1 反初始化。
  */
#include "bootloader.h"
#include "main.h"
#include "spi.h"
#include "bsp_w25q128.h"
#include "sha256.h"
#include "SEGGER_RTT.h"

#include <string.h>

/* ---------------- 内部常量 ---------------- */
#define OTA_HDR_CRC_LEN         60U            /* CRC32 覆盖记录前 60 字节 */
#define OTA_XFER_BUF_SIZE       1024U          /* 搬运块大小（static，避免栈溢出） */

#define BL_APP_SP_LOW           0x20000000U
#define BL_APP_SP_HIGH          0x20020000U    /* SRAM1+SRAM2 顶端 */

/* ---------------- 模块级缓冲（static：Bootloader 栈仅 1KB 级） ---------------- */
static uint8_t  s_xfer_buf[OTA_XFER_BUF_SIZE];
static ota_meta_t s_meta;                       /* 当前有效元数据记录 */

/* ---------------- CRC32（IEEE 802.3，多项式 0xEDB88320） ---------------- */

static uint32_t crc32_calc(const uint8_t *data, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFU;
    uint32_t i;
    uint32_t k;

    for (i = 0U; i < len; i++)
    {
        crc ^= (uint32_t)data[i];
        for (k = 0U; k < 8U; k++)
        {
            crc = (crc >> 1U) ^ (0xEDB88320U & (0U - (crc & 1U)));
        }
    }
    return ~crc;
}

/* ---------------- 内部 Flash 操作 ---------------- */

/* 擦除 App 区覆盖 [BL_APP_ADDR, BL_APP_ADDR+len) 的所有 128KB 扇区 */
static uint8_t flash_erase_app(uint32_t len)
{
    FLASH_EraseInitTypeDef erase;
    uint32_t sector_err = 0U;
    uint32_t n;
    HAL_StatusTypeDef st;

    if ((len == 0U) || (len > BL_APP_MAX_SIZE))
    {
        return 0U;
    }
    n = ((len + BL_APP_SECTOR_SIZE - 1U) / BL_APP_SECTOR_SIZE);

    (void)HAL_FLASH_Unlock();
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP | FLASH_FLAG_OPERR | FLASH_FLAG_WRPERR |
                           FLASH_FLAG_PGAERR | FLASH_FLAG_PGPERR | FLASH_FLAG_PGSERR);

    erase.TypeErase   = FLASH_TYPEERASE_SECTORS;
    erase.Banks       = FLASH_BANK_1;
    erase.Sector      = BL_APP_START_SECTOR;
    erase.NbSectors   = n;
    erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;

    st = HAL_FLASHEx_Erase(&erase, &sector_err);
    (void)HAL_FLASH_Lock();

    return (st == HAL_OK) ? 1U : 0U;
}

/* 按字编程写入内部 Flash（addr 须 4 字节对齐） */
static uint8_t flash_program(uint32_t addr, const uint8_t *buf, uint32_t len)
{
    uint32_t i;
    uint32_t n;

    if (((addr % 4U) != 0U) || ((len % 4U) != 0U) ||
        (addr < BL_APP_ADDR) || ((addr + len) > (BL_APP_ADDR + BL_APP_MAX_SIZE)))
    {
        return 0U;
    }
    n = len / 4U;

    if (HAL_FLASH_Unlock() != HAL_OK)
    {
        return 0U;
    }
    for (i = 0U; i < n; i++)
    {
        uint32_t w = ((uint32_t)buf[(i * 4U)]) |
                     ((uint32_t)buf[(i * 4U) + 1U] << 8) |
                     ((uint32_t)buf[(i * 4U) + 2U] << 16) |
                     ((uint32_t)buf[(i * 4U) + 3U] << 24);
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, addr + (i * 4U), w) != HAL_OK)
        {
            (void)HAL_FLASH_Lock();
            return 0U;
        }
    }
    (void)HAL_FLASH_Lock();
    return 1U;
}

/* ---------------- W25Q128 分区辅助 ---------------- */

/* 范围擦除：整 64KB 块用块擦除，余数用扇区擦 */
static uint8_t w25_erase_range(uint32_t addr, uint32_t len)
{
    uint32_t remain = len;
    uint32_t a = addr;

    if (((a % BSP_W25_BLOCK_SIZE) != 0U) || ((a + len) > BSP_W25_TOTAL_SIZE))
    {
        return 0U;
    }
    while (remain >= BSP_W25_BLOCK_SIZE)
    {
        if (BSP_W25Q_BlockErase64K(a) == 0U) { return 0U; }
        a += BSP_W25_BLOCK_SIZE;
        remain -= BSP_W25_BLOCK_SIZE;
    }
    while (remain > 0U)
    {
        if (BSP_W25Q_SectorErase(a) == 0U) { return 0U; }
        a += BSP_W25_SECTOR_SIZE;
        if (remain >= BSP_W25_SECTOR_SIZE) { remain -= BSP_W25_SECTOR_SIZE; }
        else { remain = 0U; }
    }
    return 1U;
}

/* 区间内容 SHA-256（从 W25Q 分块读出流式计算） */
static uint8_t w25_sha256_range(uint32_t addr, uint32_t len, uint8_t out[32])
{
    sha256_ctx ctx;
    uint32_t done = 0U;

    if ((len == 0U) || ((addr + len) > BSP_W25_TOTAL_SIZE))
    {
        return 0U;
    }
    sha256_init(&ctx);
    while (done < len)
    {
        uint32_t chunk = len - done;
        if (chunk > OTA_XFER_BUF_SIZE) { chunk = OTA_XFER_BUF_SIZE; }
        if (BSP_W25Q_Read(addr + done, s_xfer_buf, chunk) == 0U) { return 0U; }
        sha256_update(&ctx, s_xfer_buf, chunk);
        done += chunk;
    }
    sha256_final(&ctx, out);
    return 1U;
}

/* ---------------- 元数据记录操作 ---------------- */

/* 读 A/B 两记录，选 magic+CRC32 有效且 seq 较大者；都无效返回 0 */
static uint8_t meta_load(void)
{
    static ota_meta_t cand[2];
    const uint32_t addr[2] = { OTA_META_A_ADDR, OTA_META_B_ADDR };
    int8_t best = -1;
    uint8_t i;

    for (i = 0U; i < 2U; i++)
    {
        if (BSP_W25Q_Read(addr[i], (uint8_t *)&cand[i], OTA_META_SIZE) == 0U)
        {
            continue;
        }
        if ((cand[i].magic != OTA_META_MAGIC) ||
            (cand[i].crc32_meta != crc32_calc((uint8_t *)&cand[i], OTA_HDR_CRC_LEN)))
        {
            continue;
        }
        if ((best < 0) || (cand[i].seq > cand[best].seq))
        {
            best = (int8_t)i;
        }
    }
    if (best >= 0)
    {
        s_meta = cand[best];
        /* boot_trial 在 CRC 区外：旧记录/擦除态 0xFFFFFFFF 归零按"未试运行"处理 */
        if (s_meta.boot_trial == 0xFFFFFFFFU) { s_meta.boot_trial = 0U; }
        return 1U;
    }
    return 0U;
}

/* 写新记录到另一扇区（轮替），seq+1；写后回读校验。
 * 先探测两扇区当前有效记录，写到"非最新"扇区（A/B 轮替） */
static uint8_t meta_write_once(uint32_t new_state)
{
    static ota_meta_t probe[2];
    ota_meta_t rec;
    const uint32_t pa[2] = { OTA_META_A_ADDR, OTA_META_B_ADDR };
    uint32_t dst;
    uint8_t i;
    int8_t best = -1;

    for (i = 0U; i < 2U; i++)
    {
        if ((BSP_W25Q_Read(pa[i], (uint8_t *)&probe[i], OTA_META_SIZE) == 0U) ||
            (probe[i].magic != OTA_META_MAGIC) ||
            (probe[i].crc32_meta != crc32_calc((uint8_t *)&probe[i], OTA_HDR_CRC_LEN)))
        {
            probe[i].seq = 0U;
            continue;
        }
        if ((best < 0) || (probe[i].seq > probe[best].seq))
        {
            best = (int8_t)i;
        }
    }
    dst = (best == 0) ? OTA_META_B_ADDR : OTA_META_A_ADDR;

    rec = (best >= 0) ? probe[best] : s_meta;
    rec.magic = OTA_META_MAGIC;
    rec.seq   = (best >= 0) ? (probe[best].seq + 1U) : 1U;
    rec.state = new_state;
    rec.boot_trial = s_meta.boot_trial;     /* 试运行计数随记录延续（调用方改 s_meta） */
    rec.crc32_meta = crc32_calc((uint8_t *)&rec, OTA_HDR_CRC_LEN);

    /* 擦目标扇区 -> 写 96B（单页内） -> 回读比对 */
    if (BSP_W25Q_SectorErase(dst) == 0U) { return 0U; }
    if (BSP_W25Q_PageProgram(dst, (uint8_t *)&rec, OTA_META_SIZE) == 0U) { return 0U; }
    {
        static ota_meta_t rb;
        if ((BSP_W25Q_Read(dst, (uint8_t *)&rb, OTA_META_SIZE) == 0U) ||
            (memcmp(&rb, &rec, OTA_META_SIZE) != 0))
        {
            return 0U;
        }
    }
    s_meta = rec;
    return 1U;
}

/* O11 前置加固（2026-11-24）：C1 实测抓到 meta 写偶发单次失败（App 确认写与
 * BL trial 写各一次，疑 WIP 等待/SPI 读回毛刺）。单次失败会丢一个持久化状态
 * 点，而 A/B 轮替 + seq 单调设计允许安全重试：重试成功只是多一条 seq+1 记录，
 * 失败原因不外乎擦除超时/编程失败/回读不一致，重试前状态不变。故统一重试一次。 */
static uint8_t meta_write(uint32_t new_state)
{
    if (meta_write_once(new_state) != 0U) { return 1U; }
    return meta_write_once(new_state);
}

/* ---------------- 暂存区/备份区头部 ---------------- */

/* 96B 头复用 ota_meta_t 布局，仅 magic 区分（文档 §4.3） */
static uint8_t staging_hdr_valid(const ota_meta_t *hdr)
{
    if ((hdr->magic != OTA_STAG_MAGIC) || (hdr->model_id != OTA_MODEL_ID) ||
        (hdr->image_len == 0U) || (hdr->image_len > BL_APP_MAX_SIZE))
    {
        return 0U;
    }
    /* CRC 覆盖前 60 字节；头部 CRC 字段写在 crc32_meta 位置 */
    return (hdr->crc32_meta == crc32_calc((uint8_t *)hdr, OTA_HDR_CRC_LEN)) ? 1U : 0U;
}

/* ---------------- 安装流程 ---------------- */

/* 擦写后强制失效 ART I/D 缓存（F407 无 SCB cache，走 FLASH_ACR 自清位）。
 * 必须在"编程完成后、内容校验读取前"调用：否则校验可能命中旧缓存行
 * （两版镜像同地址 const 数据相同时恰好相等 -> 假通过）。
 * RM0090：ICRST/DCRST 位只能在对应缓存禁用时写入（2026-11-23 实测确认：
 * 缓存使能态下调 RESET 宏写入被忽略，此前"直接 RESET 再 ENABLE"的写法
 * 实际无效，导致恢复复验假通过跳进坏镜像假死）——必须先 DISABLE 再 RESET */
static void bl_flash_cache_invalidate(void)
{
    __HAL_FLASH_INSTRUCTION_CACHE_DISABLE();
    __HAL_FLASH_DATA_CACHE_DISABLE();
    __HAL_FLASH_INSTRUCTION_CACHE_RESET();
    __HAL_FLASH_DATA_CACHE_RESET();
    __HAL_FLASH_INSTRUCTION_CACHE_ENABLE();
    __HAL_FLASH_DATA_CACHE_ENABLE();
}

static uint8_t old_app_len_detect(uint32_t *out_len)
{
    uint32_t a;
    const uint8_t *mem = (const uint8_t *)BL_APP_ADDR;
    uint32_t scan_len = 0U;

    /* 2026-11-24 O10 实测教训：App 经 Image$$ER_IROM1$$Limit 上报的长度
     * 不含 load region 里 RW 数据初始化器（约 300B，位于执行区之后），
     * 以它为备份长度会把旧 App 尾部 RW init 备份漏掉，恢复出的 App RAM
     * 初始化为垃圾 -> 调度器假死。备份长度以"从 App 区顶向下扫描最后
     * 一个非 FF 字"为准（宁多勿少：多备无害，少备致命），上报值仅作
     * 扫描失败（App 区全空）时的兜底 */
    for (a = BL_APP_MAX_SIZE; a >= 4U; a -= 4U)
    {
        uint32_t w = *(const uint32_t *)&mem[a - 4U];
        if (w != 0xFFFFFFFFU)
        {
            scan_len = a;
            break;
        }
    }
    if (scan_len != 0U)
    {
        if ((s_meta.old_image_len > scan_len) && (s_meta.old_image_len <= BL_APP_MAX_SIZE))
        {
            scan_len = s_meta.old_image_len;    /* 上报值更大时取更大者 */
        }
        *out_len = scan_len;
        return 1U;
    }
    /* 兜底：App 区全 FF（理论上不会发生，保留旧逻辑） */
    if ((s_meta.old_image_len > 0U) && (s_meta.old_image_len <= BL_APP_MAX_SIZE))
    {
        *out_len = s_meta.old_image_len;
        return 1U;
    }
    return 0U;
}

/* 备份旧 App -> 备份区（含 BKUP 头），失败返回 0 */
static uint8_t do_backup(uint32_t old_len)
{
    ota_meta_t hdr;
    uint8_t sha[32];
    uint32_t done;
    uint32_t dst = OTA_BACKUP_ADDR + OTA_META_SIZE;   /* 头后开始存内容 */

    /* 内容 SHA-256（对内部 Flash 当前旧 App 原区域直接哈希） */
    {
        sha256_ctx ctx;
        sha256_init(&ctx);
        for (done = 0U; done < old_len; done += OTA_XFER_BUF_SIZE)
        {
            uint32_t chunk = old_len - done;
            if (chunk > OTA_XFER_BUF_SIZE) { chunk = OTA_XFER_BUF_SIZE; }
            sha256_update(&ctx, (const uint8_t *)(BL_APP_ADDR + done), chunk);
        }
        sha256_final(&ctx, sha);
    }

    /* 擦备份区（头扇区 + 内容区） */
    if (w25_erase_range(OTA_BACKUP_ADDR, OTA_META_SECTOR_SIZE + old_len) == 0U)
    {
        return 0U;
    }

    /* 写内容 */
    for (done = 0U; done < old_len; done += OTA_XFER_BUF_SIZE)
    {
        uint32_t chunk = old_len - done;
        if (chunk > OTA_XFER_BUF_SIZE) { chunk = OTA_XFER_BUF_SIZE; }
        memcpy(s_xfer_buf, (const uint8_t *)(BL_APP_ADDR + done), chunk);
        /* 页编程逐页写（页对齐保证：起始 = META_SIZE=96 不是 256 倍数 → 逐 256B 窗口内分段） */
        {
            uint32_t a = dst + done;
            uint32_t remain = chunk;
            uint32_t p = 0U;
            while (remain > 0U)
            {
                uint32_t page_off = a % BSP_W25_PAGE_SIZE;
                uint32_t n = BSP_W25_PAGE_SIZE - page_off;
                if (n > remain) { n = remain; }
                if (BSP_W25Q_PageProgram(a, &s_xfer_buf[p], n) == 0U) { return 0U; }
                a += n;
                p += n;
                remain -= n;
            }
        }
    }

    /* 写 BKUP 头 */
    memset(&hdr, 0xFF, sizeof(hdr));
    hdr.magic      = OTA_BKUP_MAGIC;
    hdr.seq        = s_meta.seq;
    hdr.image_len  = old_len;
    hdr.model_id   = OTA_MODEL_ID;
    memcpy(hdr.sha256, sha, 32);
    hdr.crc32_meta = crc32_calc((uint8_t *)&hdr, OTA_HDR_CRC_LEN);
    if (BSP_W25Q_PageProgram(OTA_BACKUP_ADDR, (uint8_t *)&hdr, OTA_META_SIZE) == 0U)
    {
        return 0U;
    }

    /* 头回读 + 内容首尾抽样回读（读不受页约束，直接读即可） */
    {
        static ota_meta_t rb;
        uint8_t s0[16];
        if ((BSP_W25Q_Read(OTA_BACKUP_ADDR, (uint8_t *)&rb, OTA_META_SIZE) == 0U) ||
            (memcmp(&rb, &hdr, OTA_META_SIZE) != 0))
        {
            return 0U;
        }
        if ((BSP_W25Q_Read(OTA_BACKUP_ADDR + OTA_META_SIZE, s0, 16U) == 0U) ||
            (memcmp(s0, (const uint8_t *)BL_APP_ADDR, 16U) != 0))
        {
            return 0U;
        }
        if (old_len > 16U)
        {
            uint32_t tail_off = old_len - 16U;
            uint8_t tail[16];
            if ((BSP_W25Q_Read(OTA_BACKUP_ADDR + OTA_META_SIZE + tail_off, tail, 16U) == 0U) ||
                (memcmp(tail, (const uint8_t *)(BL_APP_ADDR + tail_off), 16U) != 0))
            {
                return 0U;
            }
        }
        return 1U;
    }
}

/* 从备份区恢复 App（回滚），成功返回 1。
 * 各失败点打 RTT（ASCII）便于回滚实测定位：src=源预检 / erase / copy / ver=复验 */
static uint8_t do_restore_from_backup(void)
{
    static ota_meta_t hdr;
    uint8_t sha[32];
    uint32_t src = OTA_BACKUP_ADDR + OTA_META_SIZE;
    uint32_t done;

    if (BSP_W25Q_Read(OTA_BACKUP_ADDR, (uint8_t *)&hdr, OTA_META_SIZE) == 0U)
    {
        (void)SEGGER_RTT_WriteString(0, "BL: restore hdr read FAIL\r\n");
        return 0U;
    }
    if ((hdr.magic != OTA_BKUP_MAGIC) || (hdr.image_len == 0U) ||
        (hdr.image_len > BL_APP_MAX_SIZE) ||
        (hdr.crc32_meta != crc32_calc((uint8_t *)&hdr, OTA_HDR_CRC_LEN)))
    {
        (void)SEGGER_RTT_WriteString(0, "BL: restore hdr bad\r\n");
        return 0U;
    }
    (void)SEGGER_RTT_printf(0, "BL: restore len=%u\r\n", (unsigned)hdr.image_len);
    if (w25_sha256_range(src, hdr.image_len, sha) == 0U)
    {
        (void)SEGGER_RTT_WriteString(0, "BL: restore src read FAIL\r\n");
        return 0U;
    }
    if (memcmp(sha, hdr.sha256, 32) != 0)
    {
        (void)SEGGER_RTT_WriteString(0, "BL: restore src SHA FAIL\r\n");
        return 0U;
    }

    if (flash_erase_app(hdr.image_len) == 0U)
    {
        (void)SEGGER_RTT_WriteString(0, "BL: restore erase FAIL\r\n");
        return 0U;
    }
    for (done = 0U; done < hdr.image_len; done += OTA_XFER_BUF_SIZE)
    {
        uint32_t chunk = hdr.image_len - done;
        if (chunk > OTA_XFER_BUF_SIZE) { chunk = OTA_XFER_BUF_SIZE; }
        if (BSP_W25Q_Read(src + done, s_xfer_buf, chunk) == 0U)
        {
            (void)SEGGER_RTT_printf(0, "BL: restore src read FAIL @%u\r\n", (unsigned)done);
            return 0U;
        }
        /* 内部 Flash 按字编程：补齐 4 字节余数 */
        {
            uint32_t pad = ((chunk + 3U) / 4U) * 4U;
            while (chunk < pad) { s_xfer_buf[chunk++] = 0xFFU; }
            if (flash_program(BL_APP_ADDR + done, s_xfer_buf, pad) == 0U)
            {
                (void)SEGGER_RTT_printf(0, "BL: restore prog FAIL @%u\r\n", (unsigned)done);
                return 0U;
            }
        }
    }

    /* 复验：对内部 Flash 已写入内容重新哈希，与备份区摘要比对。
     * （先失效 ART 缓存，防止读到旧缓存行假通过——2026-11-23 O10 实测：
     *   恢复搬运曾出现尾部数据丢失，校验命中旧缓存行假通过后跳进坏镜像假死）
     * 复验失败 -> 返回 0 驻留错误循环，meta 仍 PENDING_CONFIRM，
     * 下次复位自动重试恢复 */
    bl_flash_cache_invalidate();
    {
        sha256_ctx ctx;
        sha256_init(&ctx);
        for (done = 0U; done < hdr.image_len; done += OTA_XFER_BUF_SIZE)
        {
            uint32_t chunk = hdr.image_len - done;
            if (chunk > OTA_XFER_BUF_SIZE) { chunk = OTA_XFER_BUF_SIZE; }
            sha256_update(&ctx, (const uint8_t *)(BL_APP_ADDR + done), chunk);
        }
        sha256_final(&ctx, sha);
        if (memcmp(sha, hdr.sha256, 32) != 0)
        {
            (void)SEGGER_RTT_WriteString(0, "BL: restore verify FAIL\r\n");
            return 0U;
        }
    }
    return 1U;
}

/* 安装：暂存区 -> App 区，含复验；成功写 PENDING_CONFIRM */
static uint8_t do_install(void)
{
    ota_meta_t hdr;
    uint8_t sha[32];
    uint32_t src = OTA_STAGING_ADDR + OTA_META_SIZE;
    uint32_t old_len;
    uint32_t done;

    /* 1. 暂存区头校验 */
    if (BSP_W25Q_Read(OTA_STAGING_ADDR, (uint8_t *)&hdr, OTA_META_SIZE) == 0U)
    {
        return 0U;
    }
    if (staging_hdr_valid(&hdr) == 0U) { return 0U; }

    /* 2. 暂存区内容 SHA-256 全量校验（与头中摘要比对） */
    if (w25_sha256_range(src, hdr.image_len, sha) == 0U) { return 0U; }
    if (memcmp(sha, hdr.sha256, 32) != 0) { return 0U; }

    /* 3. 备份旧 App（无旧 App 时跳过：old_image_len 检测失败且 App 区为空可接受首装） */
    if (old_app_len_detect(&old_len) != 0U)
    {
        if (do_backup(old_len) == 0U) { return 0U; }
    }

    /* 3.5 写 INSTALLING（2026-11-24 O11 前置修复）：备份完成后、动 App 区之前
     * 落盘"搬运中"标记。此后擦除/搬运/复验任一点断电，重启元数据仍为
     * INSTALLING -> 决策树走 do_restore_from_backup 回滚。修复前此处不写
     * INSTALLING，断电重启会走 READY_TO_INSTALL 重装路径，把半擦半写的
     * App 区误当"旧 App"重新备份，备份区被垃圾覆盖 -> 后续真回滚必假死 */
    if (meta_write(OTA_STATE_INSTALLING) == 0U) { return 0U; }

    /* 4. 擦 App 区 -> 搬运（按字编程，尾部补 0xFF 对齐） */
    if (flash_erase_app(hdr.image_len) == 0U) { return 0U; }
    for (done = 0U; done < hdr.image_len; done += OTA_XFER_BUF_SIZE)
    {
        uint32_t chunk = hdr.image_len - done;
        if (chunk > OTA_XFER_BUF_SIZE) { chunk = OTA_XFER_BUF_SIZE; }
        if (BSP_W25Q_Read(src + done, s_xfer_buf, chunk) == 0U) { return 0U; }
        {
            uint32_t pad = ((chunk + 3U) / 4U) * 4U;
            while (chunk < pad) { s_xfer_buf[chunk++] = 0xFFU; }
            if (flash_program(BL_APP_ADDR + done, s_xfer_buf, pad) == 0U) { return 0U; }
        }
    }

    /* 5. 复验：对内部 Flash 已写入内容重新哈希，与暂存区摘要比对
     *    （先失效 ART 缓存，防止读到旧缓存行假通过） */
    bl_flash_cache_invalidate();
    {
        sha256_ctx ctx;
        sha256_init(&ctx);
        for (done = 0U; done < hdr.image_len; done += OTA_XFER_BUF_SIZE)
        {
            uint32_t chunk = hdr.image_len - done;
            if (chunk > OTA_XFER_BUF_SIZE) { chunk = OTA_XFER_BUF_SIZE; }
            sha256_update(&ctx, (const uint8_t *)(BL_APP_ADDR + done), chunk);
        }
        sha256_final(&ctx, sha);
        if (memcmp(sha, hdr.sha256, 32) != 0) { return 0U; }
    }

    /* 6. 写 PENDING_CONFIRM（fw_version 取暂存区头记录值；试运行计数清零） */
    s_meta.fw_version = hdr.fw_version;
    s_meta.boot_trial = 0U;
    return meta_write(OTA_STATE_PENDING_CONFIRM);
}

/* ---------------- App 有效性检查与跳转 ---------------- */

static uint8_t app_vector_valid(void)
{
    uint32_t sp = *(const uint32_t *)BL_APP_ADDR;
    uint32_t pc = *(const uint32_t *)(BL_APP_ADDR + 4U);

    if ((sp < BL_APP_SP_LOW) || (sp > BL_APP_SP_HIGH)) { return 0U; }
    if ((pc < BL_APP_ADDR) || (pc >= (BL_APP_ADDR + BL_APP_MAX_SIZE)) ||
        ((pc & 1U) == 0U))
    {
        return 0U;
    }
    return 1U;
}

static void jump_to_app(void)
{
    /* ART 缓存失效（2026-11-23 O10 实测发现）：擦写 App 区后 ART 缓存可能
     * 残留旧镜像的缓存行（普通复位不清 ART 缓存），直接跳转会执行旧指令/
     * 读到旧数据，导致 App 调度器假死。必须在读向量与跳转之前失效 */
    bl_flash_cache_invalidate();

    uint32_t sp = *(const uint32_t *)BL_APP_ADDR;
    uint32_t pc = *(const uint32_t *)(BL_APP_ADDR + 4U);
    void (*app_reset)(void) = (void (*)(void))pc;

    /* §7.1 反初始化清单 */
    (void)HAL_SPI_DeInit(&hspi1);           /* SPI1 + PB3/4/5 引脚 */
    (void)HAL_FLASH_Lock();
    HAL_RCC_DeInit();                       /* 时钟回 HSI（App SystemClock_Config 重建） */
    SysTick->CTRL = 0U;
    SysTick->LOAD = 0U;
    SysTick->VAL  = 0U;
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;     /* 清 SysTick pending */
    (void)SEGGER_RTT_WriteString(0, "BL: jump to app\r\n");

    __set_MSP(sp);
    app_reset();                            /* 跳转（不返回） */
}

/* ---------------- LED 状态输出 ---------------- */

void Boot_LedInit(void)
{
    GPIO_InitTypeDef gpio = {0};

    __HAL_RCC_GPIOF_CLK_ENABLE();
    HAL_GPIO_WritePin(LED1_FAULT_GPIO_Port, LED1_FAULT_Pin, GPIO_PIN_SET);  /* 默认灭 */
    gpio.Pin   = LED1_FAULT_Pin;
    gpio.Mode  = GPIO_MODE_OUTPUT_PP;
    gpio.Pull  = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    (void)HAL_GPIO_Init(LED1_FAULT_GPIO_Port, &gpio);
}

void Boot_LedSet(uint8_t on)
{
    /* LED1 低电平点亮（板上默认输出 SET=灭） */
    HAL_GPIO_WritePin(LED1_FAULT_GPIO_Port, LED1_FAULT_Pin,
                      on ? GPIO_PIN_RESET : GPIO_PIN_SET);
}

void Boot_ErrorLoop(uint32_t period_ms)
{
    for (;;)
    {
        Boot_LedSet(1U);
        HAL_Delay(period_ms);
        Boot_LedSet(0U);
        HAL_Delay(period_ms);
    }
}

/* ---------------- 主决策树 ---------------- */

void Boot_Run(void)
{
    /* 先失效 ART 缓存再读 App 区（向量检查/do_backup 拷贝均经核心数据总线）：
     * 普通复位不清 ART 缓存，跨复位/跨烧录会话的旧行会让备份把脏数据当
     * 旧 App 存入备份区（2026-11-24 实测：备份区自洽损坏、恢复复验"合法"
     * 通过后跳进坏镜像假死的根因） */
    bl_flash_cache_invalidate();

    uint8_t have_meta = meta_load();
    uint32_t state = have_meta ? s_meta.state : (uint32_t)OTA_STATE_EMPTY;

    (void)SEGGER_RTT_printf(0, "BL: meta=%u state=%u\r\n",
                            (unsigned)(have_meta ? 1U : 0U), (unsigned)state);

    switch (state)
    {
        case OTA_STATE_READY_TO_INSTALL:
            (void)SEGGER_RTT_WriteString(0, "BL: install begin\r\n");
            if (do_install() != 0U)
            {
                (void)SEGGER_RTT_WriteString(0, "BL: install OK\r\n");
                if (app_vector_valid() != 0U) { jump_to_app(); }
                Boot_ErrorLoop(200U);           /* 安装成功但 App 向量无效 */
            }
            /* 安装失败 -> 尝试回滚 */
            (void)SEGGER_RTT_WriteString(0, "BL: install FAIL, rollback\r\n");
            if (do_restore_from_backup() != 0U)
            {
                (void)meta_write(OTA_STATE_ROLLBACK_DONE);
                if (app_vector_valid() != 0U) { jump_to_app(); }
            }
            Boot_ErrorLoop(100U);               /* 安装失败且回滚失败 */

        case OTA_STATE_INSTALLING:
            (void)SEGGER_RTT_WriteString(0, "BL: interrupted install, restore\r\n");
            if (do_restore_from_backup() != 0U)
            {
                (void)meta_write(OTA_STATE_ROLLBACK_DONE);
                if (app_vector_valid() != 0U) { jump_to_app(); }
            }
            Boot_ErrorLoop(100U);

        case OTA_STATE_PENDING_CONFIRM:
            /* O10 试运行回滚（文档 §7.3）：trial=0（首次）写 trial=1 后跳 App，
             * 给其一次自检写 CONFIRMED 的机会；复位后仍处 PENDING_CONFIRM
             * （trial>=1）说明上次启动未确认，立即回滚到备份区旧 App */
            if ((s_meta.boot_trial == 0U) && (app_vector_valid() != 0U))
            {
                (void)SEGGER_RTT_WriteString(0, "BL: pending confirm, trial 1\r\n");
                s_meta.boot_trial = 1U;
                if (meta_write(OTA_STATE_PENDING_CONFIRM) == 0U)
                {
                    /* 写计数失败仍跳 App（App 确认可自愈；未确认下次再试） */
                    (void)SEGGER_RTT_WriteString(0, "BL: trial write FAIL\r\n");
                }
                jump_to_app();
            }
            (void)SEGGER_RTT_WriteString(0, "BL: trial used/app invalid, rollback\r\n");
            if (do_restore_from_backup() != 0U)
            {
                (void)meta_write(OTA_STATE_ROLLBACK_DONE);
                if (app_vector_valid() != 0U) { jump_to_app(); }
            }
            Boot_ErrorLoop(100U);

        default:    /* EMPTY / CONFIRMED / ROLLBACK_DONE / RECEIVING / 未知态 */
            if (app_vector_valid() != 0U)
            {
                jump_to_app();
            }
            (void)SEGGER_RTT_WriteString(0, "BL: no valid app\r\n");
            Boot_ErrorLoop(400U);               /* 慢闪：无有效 App */
    }
}
