/**
  ******************************************************************************
  * @file    ota_task.c
  * @brief   App 侧 CAN OTA 接收任务（协议见 ota_task.h 顶部）
  *
  * 职责（与《Flash分区与链接脚本核对文档.md》§3/§4/§7.3 一致）：
  *   1. 启动自检（W25Q 在位 + CAN 已启动）通过后，元数据 PENDING_CONFIRM
  *      -> 写 CONFIRMED；自检不过不写（留给 Bootloader 下次复位回滚）。
  *   2. OTA 接收状态机：BEGIN（擦暂存区+写 RECEIVING 元数据）->
  *      DATA（按偏移页编程写 W25Q 暂存区）-> SHA（收 32B 摘要）->
  *      END（流式 SHA-256 校验 -> 写 STAG 头 -> 写 READY_TO_INSTALL 元数据）。
  *      ABORT 回空闲。App 不做安装（搬运/回滚归 Bootloader）。
  *
  * 线程模型：
  *   canTask 收到 0x190 -> OTA_App_Feed 入队（非阻塞）-> 本任务逐帧处理。
  *   W25Q 由 defaultTask 初始化（bsp_ready 后本任务才动 W25Q，无并发访问：
  *   defaultTask 之后只扫按键，uiTask 只碰 LCD）。
  *   本任务独占 W25Q 期间 4KB 扇区擦除会阻塞本任务（驱动内超时 500ms），
  *   不影响 canTask 周期报文（独立队列）。
  ******************************************************************************
  */
#include "ota_task.h"
#include "can_app.h"
#include "can_proto.h"
#include "bsp_w25q128.h"
#include "bsp_uart.h"
#include "sha256.h"
#include "dtc_mgr.h"
#include "cmsis_os.h"
#include "health.h"

#include <string.h>

/* ================= 分区/元数据定义（App 侧拷贝） =================
 * 权威定义在 STM32/BodyLoader/Core/Inc/bootloader.h（跨工程不可直接 include，
 * 故拷贝；两处必须同步改，权威值见《Flash分区与链接脚本核对文档.md》§3/§4） */
#define OTA_STAGING_ADDR        0x000000U   /* 新固件暂存区 896KB */
#define OTA_BACKUP_ADDR         0x0E0000U   /* 旧 App 备份区 896KB（App 不写） */
#define OTA_META_A_ADDR         0x1C0000U   /* 元数据 A 记录扇区 */
#define OTA_META_B_ADDR         0x1C1000U   /* 元数据 B 记录扇区 */
#define OTA_META_SIZE           96U         /* 记录总长 */
#define OTA_APP_MAX_SIZE        0x000E0000U /* App 镜像上限 896KB */
#define OTA_APP_BASE            0x08020000U /* App 链接基址（与 uvprojx 一致） */

#define OTA_META_MAGIC          0x4F54414DU /* "MOTA" */
#define OTA_STAG_MAGIC          0x53544147U /* "STAG" 暂存区头 */
#define OTA_MODEL_ID            0x42434D31U /* "BCM1"（与 bootloader.h 一致） */

/* 状态枚举（文档 §4.2 权威值；App 只用 RECEIVING/READY_TO_INSTALL/CONFIRMED） */
#define OTA_ST_RECEIVING        1U
#define OTA_ST_READY_TO_INSTALL 2U
#define OTA_ST_PENDING_CONFIRM  4U
#define OTA_ST_CONFIRMED        5U

typedef struct {
    uint32_t magic;             /* OTA_META_MAGIC */
    uint32_t seq;               /* 单调递增，较大者为最新记录 */
    uint32_t state;             /* 状态枚举 */
    uint32_t fw_version;        /* 新固件版本号 */
    uint32_t image_len;         /* 新固件长度，<=0xE0000 */
    uint32_t old_image_len;     /* 当前（旧）App 长度，App 侧经链接符号填入 */
    uint32_t model_id;          /* 型号校验字 OTA_MODEL_ID */
    uint8_t  sha256[32];        /* 新固件 SHA-256 摘要 */
    uint32_t crc32_meta;        /* 前 60 字节 CRC32（IEEE 802.3） */
    uint32_t boot_trial;        /* 试运行计数（O10，2026-11-23 增补）：Bootloader
                                   维护，App 只透传（借 reserved 前 4B，总长 96B，
                                   位于 CRC 区之外，旧记录 0xFFFFFFFF 按 0 处理） */
    uint8_t  reserved[28];
} App_ota_meta_t;

#define OTA_HDR_CRC_LEN         60U     /* CRC 覆盖记录前 60 字节 */
#define OTA_SHA_SEG_NUM         6U      /* 摘要分 6 段传输，6x6=36B 取前 32B */
#define OTA_ACK_WINDOW          8U      /* PC 每 8 帧 DATA 停等一次 ACK */
#define OTA_ACK_WINDOW_BYTES    (OTA_ACK_WINDOW * 4U)   /* 窗口字节数=32，ACK 在窗口边界触发 */

/* 应答结果码（与 ota_task.h 协议注释一致） */
#define OTA_RES_OK              0U
#define OTA_RES_ERR_STATE       1U
#define OTA_RES_ERR_LEN         2U
#define OTA_RES_ERR_ADDR        3U
#define OTA_RES_ERR_SHA         4U
#define OTA_RES_ERR_W25Q        5U
#define OTA_RES_ERR_META        6U
#define OTA_RES_ERR_SHA_SEG     7U

/* ================= 链接符号：当前 App 镜像长度 ================= */
/* Keil 对话框散加载默认区名 ER_IROM1；Limit = 镜像尾（0x08020000 起）。
 * 注意（2026-11-24 O10 实测）：ER_IROM1 Limit 不含 load region 中 RW 数据
 * 初始化器（约 300B，位于执行区之后的 flash），本值比实际烧写内容短；
 * Bootloader 备份长度已改为按 App 区实际内容扫描取长（见 bootloader.c
 * old_app_len_detect），此值仅作元数据记录与兜底，不再决定备份范围 */
extern uint8_t Image$$ER_IROM1$$Limit[];

static uint32_t app_image_len(void)
{
    uint32_t len = (uint32_t)Image$$ER_IROM1$$Limit - OTA_APP_BASE;
    if ((len == 0U) || (len > OTA_APP_MAX_SIZE))
    {
        return 0U;              /* 异常（理论不可达）：返回无效，调用方拒绝 */
    }
    return len;
}

/* ================= CRC32（IEEE 802.3，多项式 0xEDB88320） ================= */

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

/* ================= 元数据 A/B 轮替读写（与 bootloader.c 同逻辑） ================= */

static App_ota_meta_t s_meta;   /* 当前有效元数据（meta_load/meta_write 维护） */

/* 读 A/B 两记录，选 magic+CRC 有效且 seq 较大者；都无效返回 0 */
static uint8_t meta_load(void)
{
    static App_ota_meta_t cand[2];          /* static：96B x2 不占任务栈 */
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
        return 1U;
    }
    return 0U;
}

/* 写新记录到另一扇区（A/B 轮替），seq+1；写后回读校验 */
static uint8_t meta_write_once(uint32_t new_state)
{
    static App_ota_meta_t probe[2];
    App_ota_meta_t rec;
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

    /* 以 s_meta 为基底（调用方已填好全部业务字段），仅 seq 取 A/B 最新值+1。
     * 注意与 bootloader.c 的差异：那边以 probe 记录为基底（只更新 state），
     * App 侧 BEGIN 需要写入 image_len/fw_version/old_image_len 等新值，
     * 若以旧记录为基底会把这些字段丢掉 */
    rec = s_meta;
    rec.magic = OTA_META_MAGIC;
    rec.seq   = (best >= 0) ? (probe[best].seq + 1U) : 1U;
    rec.state = new_state;
    rec.crc32_meta = crc32_calc((uint8_t *)&rec, OTA_HDR_CRC_LEN);

    /* 擦目标扇区 -> 写 96B（单页内）-> 回读比对 */
    if (BSP_W25Q_SectorErase(dst) == 0U) { return 0U; }
    if (BSP_W25Q_PageProgram(dst, (uint8_t *)&rec, OTA_META_SIZE) == 0U) { return 0U; }
    {
        static App_ota_meta_t rb;
        if ((BSP_W25Q_Read(dst, (uint8_t *)&rb, OTA_META_SIZE) == 0U) ||
            (memcmp(&rb, &rec, OTA_META_SIZE) != 0))
        {
            return 0U;
        }
    }
    s_meta = rec;
    return 1U;
}

/* O11 前置加固（2026-11-24）：C1 实测抓到 App 确认写偶发单次失败（与
 * bootloader.c 同步加固，见该处注释）。A/B 轮替 + seq 单调允许安全重试。 */
static uint8_t meta_write(uint32_t new_state)
{
    if (meta_write_once(new_state) != 0U) { return 1U; }
    return meta_write_once(new_state);
}

/* ================= W25Q 写辅助 ================= */

/* 页编程分段：任意长度/任意起始地址（驱动拒绝跨页，此处逐 256B 窗口切） */
static uint8_t w25_write_span(uint32_t addr, const uint8_t *buf, uint32_t len)
{
    uint32_t remain = len;
    uint32_t p = 0U;

    while (remain > 0U)
    {
        uint32_t page_off = addr % BSP_W25_PAGE_SIZE;
        uint32_t n = BSP_W25_PAGE_SIZE - page_off;
        if (n > remain) { n = remain; }
        if (BSP_W25Q_PageProgram(addr, &buf[p], n) == 0U) { return 0U; }
        addr += n;
        p += n;
        remain -= n;
    }
    return 1U;
}

/* 从 W25Q 分块读出流式 SHA-256（static 缓冲，避免任务栈压力） */
static uint8_t w25_sha256_range(uint32_t addr, uint32_t len, uint8_t out[32])
{
    static uint8_t chunk_buf[512];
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
        if (chunk > sizeof(chunk_buf)) { chunk = sizeof(chunk_buf); }
        if (BSP_W25Q_Read(addr + done, chunk_buf, chunk) == 0U) { return 0U; }
        sha256_update(&ctx, chunk_buf, chunk);
        done += chunk;
        /* 同 ota_begin 擦除：长操作在单次迭代内，需同步活跃标志并直喂 */
        Health_Alive(HEALTH_ID_OTA);
        Health_Feed();
    }
    sha256_final(&ctx, out);
    return 1U;
}

/* ================= 接收会话状态 ================= */

static osMessageQueueId_t s_ota_queue = NULL;
static uint8_t  s_session = 0U;         /* 1=RECEIVING 接收中 */
static uint32_t s_image_len = 0U;       /* BEGIN 下发的镜像长度 */
static uint32_t s_rx_bytes = 0U;        /* 已收字节数：连续覆盖水位（bxCAN 满队 ACK 后丢帧会造成洞，高水位口径会漏检） */
static uint64_t s_pend_bits = 0U;       /* 超前于连续水位的已写帧位图：bit i ↔ 偏移 s_rx_bytes+4*(i+1)（覆盖 256B，停等窗口 32B 内足够） */
static uint8_t  s_sha_rx[32];           /* PC 下发的摘要 */
static uint8_t  s_sha_seg = 0U;         /* 摘要段位图 bit0..5 */
static uint16_t s_fw_version = 0U;      /* BEGIN 下发的版本号 */

/* ---------------- 应答（0x191 经 CAN_App_SendFrame 统一出口） ---------------- */
static void ota_ack(uint8_t cmd, uint8_t result, uint32_t rx_bytes)
{
    uint8_t f[8];

    f[0] = cmd;
    f[1] = result;
    f[2] = (uint8_t)(rx_bytes);
    f[3] = (uint8_t)(rx_bytes >> 8);
    f[4] = (uint8_t)(rx_bytes >> 16);
    f[5] = (uint8_t)(rx_bytes >> 24);
    f[6] = 0U;
    f[7] = 0U;
    (void)CAN_App_SendFrame(CAN_ID_OTA_UP, f, 8U);
}

/* ================= 命令处理 ================= */

/* BEGIN：擦暂存区内容扇区 + 写 RECEIVING 元数据，开新会话 */
static void ota_begin(const uint8_t *d)
{
    uint32_t len = (uint32_t)d[1] | ((uint32_t)d[2] << 8) |
                   ((uint32_t)d[3] << 16) | ((uint32_t)d[4] << 24);
    uint32_t n_sector;
    uint32_t i;

    if ((len == 0U) || (len > OTA_APP_MAX_SIZE))
    {
        (void)BSP_UART_Printf("[OTA] BEGIN len=%lu invalid\r\n", (unsigned long)len);
        ota_ack(0x01U, OTA_RES_ERR_LEN, 0U);
        return;
    }

    /* 擦暂存区本次会话要用的全部 4KB 扇区（头 96B + 内容 len）。
     * 现镜像约 21KB -> 7 个扇区毫秒级；上限 896KB -> 225 个扇区约 20s+
     * （阻塞本任务，PC 端 BEGIN 后须等 ACK 超时放宽） */
    n_sector = (OTA_META_SIZE + len + BSP_W25_SECTOR_SIZE - 1U) / BSP_W25_SECTOR_SIZE;
    for (i = 0U; i < n_sector; i++)
    {
        /* 大批量擦除最坏 20s+，远超 IWDG 3s 预算：擦除循环内直喂
         * （循环推进即进度，i 单调递增，标准长操作喂狗法）。
         * 同时同步置活跃标志：擦除在 otaTask 单次迭代内完成，主循环
         * 的 Health_Alive 走不到，HealthTask 会误判 ota 停摆写 BKP 标记
         * （2026-11-25 实测踩坑） */
        Health_Feed();
        Health_Alive(HEALTH_ID_OTA);
        if (BSP_W25Q_SectorErase(OTA_STAGING_ADDR + (i * BSP_W25_SECTOR_SIZE)) == 0U)
        {
            (void)BSP_UART_Printf("[OTA] BEGIN erase FAIL @%u\r\n", (unsigned)i);
            Dtc_NotifyFlashError();     /* O9：W25Q 失败 -> D3 FLASH_ERROR */
            ota_ack(0x01U, OTA_RES_ERR_W25Q, 0U);
            return;
        }
    }

    s_meta.state        = OTA_ST_RECEIVING;
    s_meta.fw_version   = (uint32_t)d[5] | ((uint32_t)d[6] << 8);
    s_meta.image_len    = len;
    s_meta.old_image_len = app_image_len();     /* 备份用：链接符号实测长度 */
    s_meta.model_id     = OTA_MODEL_ID;

    if (meta_write(OTA_ST_RECEIVING) == 0U)
    {
        (void)BSP_UART_Printf("[OTA] BEGIN meta(RECEIVING) FAIL\r\n");
        Dtc_NotifyFlashError();     /* O9：meta_write 亦走 W25Q 写，失败同属 Flash 故障 */
        ota_ack(0x01U, OTA_RES_ERR_META, 0U);
        return;
    }

    s_session   = 1U;
    s_image_len = len;
    s_fw_version = (uint16_t)s_meta.fw_version;
    s_rx_bytes  = 0U;
    s_pend_bits = 0U;
    s_sha_seg   = 0U;
    (void)BSP_UART_Printf("[OTA] BEGIN len=%lu ver=0x%04X old_len=%lu\r\n",
                          (unsigned long)len, (unsigned)s_fw_version,
                          (unsigned long)s_meta.old_image_len);
    ota_ack(0x01U, OTA_RES_OK, 0U);
}

/* DATA：按偏移页编程写暂存区内容区。
 * 收包口径（2026-11-23 实机 SHA 不符修复）：s_rx_bytes 为连续覆盖水位。
 * bxCAN 在 RX FIFO/队列满时仍 ACK 但丢帧（发送方不重发），若按"已收最大偏移"
 * 记账，洞不会被检测；且 ACK 按"已处理帧计数"触发会被重发重复帧打乱相位，
 * PC 端推进窗口后洞永不再补 -> END 长度够但 SHA 不符。现口径：
 *   - off == 水位：写入并推进水位（连带消费超前位图），水位跨过窗口边界
 *     （32B 对齐）或到达 image_len 时回一次 ACK
 *   - off >  水位：超前帧先写暂存区并在位图登记（不回 ACK，PC 停等超时整窗重发补洞）
 *   - off <  水位：重发重复帧，幂等重写后补发 ACK（覆盖"ACK 丢失后 PC 重发"场景）
 * END 的长度检查因此等价于"无洞检查"，残留 SHA 不符即为真实字节损坏 */
static void ota_data(const uint8_t *d)
{
    uint32_t off = (uint32_t)d[1] | ((uint32_t)d[2] << 8) | ((uint32_t)d[3] << 16);

    if ((s_session == 0U) || (s_meta.state != OTA_ST_RECEIVING))
    {
        ota_ack(0x02U, OTA_RES_ERR_STATE, s_rx_bytes);
        return;
    }
    if ((off + 4U) > s_image_len)           /* 尾包允许短于 4B：按 image_len 截断 */
    {
        ota_ack(0x02U, OTA_RES_ERR_ADDR, s_rx_bytes);
        return;
    }
    if ((off > s_rx_bytes) && ((off - s_rx_bytes) >= 256U))
    {
        /* 超前超过位图覆盖范围（停等窗口内不应发生） */
        ota_ack(0x02U, OTA_RES_ERR_ADDR, s_rx_bytes);
        return;
    }
    if (w25_write_span(OTA_STAGING_ADDR + OTA_META_SIZE + off, &d[4], 4U) == 0U)
    {
        Dtc_NotifyFlashError();         /* O9：W25Q 失败 -> D3 FLASH_ERROR */
        ota_ack(0x02U, OTA_RES_ERR_W25Q, s_rx_bytes);
        return;
    }

    if (off == s_rx_bytes)
    {
        s_rx_bytes += 4U;
        s_pend_bits >>= 1U;
        while ((s_pend_bits & 1U) != 0U)
        {
            s_pend_bits >>= 1U;
            s_rx_bytes += 4U;
        }
        if ((s_rx_bytes == s_image_len) || ((s_rx_bytes % OTA_ACK_WINDOW_BYTES) == 0U))
        {
            ota_ack(0x02U, OTA_RES_OK, s_rx_bytes);
        }
    }
    else if (off > s_rx_bytes)
    {
        uint32_t bit = ((off - s_rx_bytes) / 4U) - 1U;   /* 已由 256B 上限校验，bit < 64 */
        s_pend_bits |= (uint64_t)1U << bit;
    }
    else
    {
        ota_ack(0x02U, OTA_RES_OK, s_rx_bytes);   /* 重发重复帧：补 ACK（水位不变） */
    }
}

/* SHA：收 PC 端摘要（6 段 x 6B，取前 32B） */
static void ota_sha(const uint8_t *d)
{
    uint8_t seg = d[1];
    uint8_t i;

    if ((s_session == 0U) || (s_meta.state != OTA_ST_RECEIVING))
    {
        ota_ack(0x05U, OTA_RES_ERR_STATE, 0U);
        return;
    }
    if (seg >= OTA_SHA_SEG_NUM)
    {
        ota_ack(0x05U, OTA_RES_ERR_ADDR, 0U);
        return;
    }
    for (i = 0U; i < 6U; i++)
    {
        uint32_t idx = ((uint32_t)seg * 6U) + i;
        if (idx < 32U)
        {
            s_sha_rx[idx] = d[2U + i];
        }
    }
    s_sha_seg |= (uint8_t)(1U << seg);
    ota_ack(0x05U, OTA_RES_OK, 0U);
}

/* END：收全检查 -> 暂存区流式 SHA-256 校验 -> 写 STAG 头 -> READY_TO_INSTALL */
static void ota_end(void)
{
    uint8_t sha_calc[32];
    App_ota_meta_t hdr;

    if ((s_session == 0U) || (s_meta.state != OTA_ST_RECEIVING))
    {
        ota_ack(0x03U, OTA_RES_ERR_STATE, s_rx_bytes);
        return;
    }
    if (s_rx_bytes != s_image_len)
    {
        (void)BSP_UART_Printf("[OTA] END len mismatch rx=%lu exp=%lu\r\n",
                              (unsigned long)s_rx_bytes, (unsigned long)s_image_len);
        ota_ack(0x03U, OTA_RES_ERR_LEN, s_rx_bytes);
        return;
    }
    if (s_sha_seg != ((1U << OTA_SHA_SEG_NUM) - 1U))
    {
        ota_ack(0x03U, OTA_RES_ERR_SHA_SEG, s_rx_bytes);
        return;
    }

    /* 暂存区内容全量 SHA-256（从 W25Q 流式读出）与 PC 摘要比对 */
    if (w25_sha256_range(OTA_STAGING_ADDR + OTA_META_SIZE, s_image_len, sha_calc) == 0U)
    {
        Dtc_NotifyFlashError();         /* O9：W25Q 失败 -> D3 FLASH_ERROR */
        ota_ack(0x03U, OTA_RES_ERR_W25Q, s_rx_bytes);
        return;
    }
    if (memcmp(sha_calc, s_sha_rx, 32U) != 0)
    {
        (void)BSP_UART_Printf("[OTA] END SHA mismatch rx=%lu (contig)\r\n",
                              (unsigned long)s_rx_bytes);
        ota_ack(0x03U, OTA_RES_ERR_SHA, s_rx_bytes);
        return;
    }

    /* 写 STAG 暂存区头（96B 复用元数据布局，仅 magic 区分；文档 §4.3）。
     * 头区域在 BEGIN 时已随扇区 0 一起擦除且 DATA 从 +96 起写，保持擦除态 */
    memset(&hdr, 0xFF, sizeof(hdr));
    hdr.magic      = OTA_STAG_MAGIC;
    hdr.seq        = s_meta.seq;
    hdr.state      = OTA_ST_RECEIVING;      /* 头内 state 无语义，填当前值 */
    hdr.fw_version = s_meta.fw_version;
    hdr.image_len  = s_meta.image_len;
    hdr.old_image_len = s_meta.old_image_len;
    hdr.model_id   = OTA_MODEL_ID;
    memcpy(hdr.sha256, s_sha_rx, 32U);
    hdr.crc32_meta = crc32_calc((uint8_t *)&hdr, OTA_HDR_CRC_LEN);
    if (BSP_W25Q_PageProgram(OTA_STAGING_ADDR, (uint8_t *)&hdr, OTA_META_SIZE) == 0U)
    {
        Dtc_NotifyFlashError();         /* O9：W25Q 失败 -> D3 FLASH_ERROR */
        ota_ack(0x03U, OTA_RES_ERR_W25Q, s_rx_bytes);
        return;
    }

    /* 元数据 -> READY_TO_INSTALL（sha256 一并记录，供 0xF100/DID 与追溯） */
    memcpy(s_meta.sha256, s_sha_rx, 32U);
    if (meta_write(OTA_ST_READY_TO_INSTALL) == 0U)
    {
        Dtc_NotifyFlashError();     /* O9：meta_write 亦走 W25Q 写，失败同属 Flash 故障 */
        ota_ack(0x03U, OTA_RES_ERR_META, s_rx_bytes);
        return;
    }

    s_session = 0U;
    (void)BSP_UART_Printf("[OTA] END OK: READY_TO_INSTALL seq=%lu len=%lu\r\n",
                          (unsigned long)s_meta.seq, (unsigned long)s_image_len);
    ota_ack(0x03U, OTA_RES_OK, s_rx_bytes);
}

/* ---------------- 单帧分发 ---------------- */

static void ota_process_frame(const OtaFrame_t *f)
{
    const uint8_t *d = f->data;

    if (f->dlc == 0U)
    {
        return;
    }
    switch (d[0])
    {
    case 0x01U:                 /* BEGIN */
        if (f->dlc == 8U) { ota_begin(d); }
        else { ota_ack(0x01U, OTA_RES_ERR_LEN, 0U); }
        break;
    case 0x02U:                 /* DATA */
        if (f->dlc == 8U) { ota_data(d); }
        else { ota_ack(0x02U, OTA_RES_ERR_LEN, s_rx_bytes); }
        break;
    case 0x03U:                 /* END */
        ota_end();
        break;
    case 0x04U:                 /* ABORT：关会话（暂存区内容保留，下次 BEGIN 重擦） */
        s_session = 0U;
        (void)BSP_UART_Printf("[OTA] ABORT rx=%lu\r\n", (unsigned long)s_rx_bytes);
        ota_ack(0x04U, OTA_RES_OK, 0U);
        break;
    case 0x05U:                 /* SHA */
        if (f->dlc == 8U) { ota_sha(d); }
        else { ota_ack(0x05U, OTA_RES_ERR_LEN, 0U); }
        break;
    default:
        ota_ack(d[0], OTA_RES_ERR_STATE, 0U);
        break;
    }
}

/* ================= 启动自检确认（文档 §7.3） ================= */

/* 自检口径（诚实记录）：W25Q 在位（JEDEC 读回）+ CAN 已启动 + 调度器存活
 * （本任务能运行即为证）。LVGL 渲染就绪不单独探测——UI 与 W25Q/CAN 无耦合，
 * 以 bsp_ready（LCD/触摸/W25Q 自检已过）+ 1s 宽限近似。
 * 任一自检不过 -> 不写 CONFIRMED（留给 Bootloader 下次复位回滚，红线）。 */
static void ota_confirm_if_pending(void)
{
    if (BSP_W25Q_ReadID() != BSP_W25_JEDEC_ID)
    {
        (void)BSP_UART_Printf("[OTA] confirm skip: W25Q absent\r\n");
        return;
    }
    if (CAN_App_IsStarted() == 0U)
    {
        (void)BSP_UART_Printf("[OTA] confirm skip: CAN not started\r\n");
        return;
    }
    if (meta_load() != 0U)
    {
        (void)BSP_UART_Printf("[OTA] meta state=%lu seq=%lu\r\n",
                              (unsigned long)s_meta.state, (unsigned long)s_meta.seq);
        if (s_meta.state == OTA_ST_PENDING_CONFIRM)
        {
            if (meta_write(OTA_ST_CONFIRMED) != 0U)
            {
                (void)BSP_UART_Printf("[OTA] CONFIRMED seq=%lu\r\n",
                                      (unsigned long)s_meta.seq);
            }
            else
            {
                /* 写失败：不重试刷写（保持 PENDING_CONFIRM，复位走回滚），
                 * 如实报错交人工排查 */
                (void)BSP_UART_Printf("[OTA] write CONFIRMED FAIL\r\n");
            }
        }
    }
    else
    {
        (void)BSP_UART_Printf("[OTA] no valid meta (first boot)\r\n");
    }
}

/* ================= 任务主体 ================= */

void OTA_App_Task(void *argument)
{
    (void)argument;

    s_ota_queue = osMessageQueueNew(OTA_FRAME_QUEUE_DEPTH, sizeof(OtaFrame_t), NULL);
    if (s_ota_queue == NULL)
    {
        (void)BSP_UART_Printf("[OTA] queue create FAIL, task exit\r\n");
        osThreadExit();
    }

    /* 等 defaultTask 完成 W25Q 自检（bsp_ready）与 CAN_App_Init（含回环自检） */
    while ((CAN_App_IsStarted() == 0U) || (APP_BspReady() == 0U))
    {
        osDelay(10U);
    }
    osDelay(1000U);             /* §7.3 宽限：LCD/触摸/调度稳定后再确认 */

    ota_confirm_if_pending();

    for (;;)
    {
        OtaFrame_t f;

        if (osMessageQueueGet(s_ota_queue, &f, NULL, 100U) == osOK)
        {
            ota_process_frame(&f);
        }
        /* 100ms 空转：无超时中断逻辑——RECEIVING 停滞无害（Bootloader 对
         * RECEIVING 直接跳 App），PC 端重发 BEGIN 即可重开会话 */
        Health_Alive(HEALTH_ID_OTA);
    }
}

void OTA_App_Feed(const uint8_t *data, uint8_t dlc)
{
    OtaFrame_t f;

    if ((s_ota_queue == NULL) || (data == NULL) || (dlc == 0U) || (dlc > 8U))
    {
        return;
    }
    f.dlc = dlc;
    memcpy(f.data, data, 8U);   /* 整 8 字节拷贝（data[8] 定长） */
    (void)osMessageQueuePut(s_ota_queue, &f, 0U, 0U);   /* 满则丢，PC 停等重发兜底 */
}
