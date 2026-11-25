/**
  ******************************************************************************
  * @file    can_app.c
  * @brief   CAN 应用层实现（当前为内部回环模式，见 can_app.h 顶部说明）
  ******************************************************************************
  */
#include "can_app.h"
#include "can_proto.h"
#include "can.h"
#include "vehicle_sm.h"
#include "dtc_mgr.h"
#include "diag_svc.h"
#include "ota_task.h"
#include "bsp_uart.h"
#include "cmsis_os.h"
#include "health.h"

#include <string.h>

/* ---------------- 内部状态 ---------------- */
static osMessageQueueId_t s_rx_queue = NULL;   /* CAN_RxHeaderTypeDef+data 的队列 */
static CanStats_t s_stats;
static uint8_t    s_started = 0U;

/* ---------------- CAN 受控模式（0x180 byte2 / DID 0xF101）----------------
 * 收到任意合法 0x182 控制帧即进入受控态并刷新时刻；静默 >=5s 回退本地模拟。
 * 从未收到 0x182 恒为本地模式（协议规定 D1 仅受控模式生效，上电不误报）。
 * 仅 canTask 上下文读写（RX 消费/周期发送/GetRunMode 调用方均在 canTask） */
#define CAN_CTRL_TIMEOUT_MS   5000U
static volatile uint8_t  s_ctrl_ever = 0U;        /* 上电后是否收到过 0x182 */
static volatile uint32_t s_last_ctrl_tick = 0U;   /* 最近一帧 0x182 时刻 */

/* RX 队列元素：头 + 8 字节数据 */
typedef struct
{
    uint32_t id;
    uint8_t  dlc;
    uint8_t  data[8];
} CanRxMsg_t;

#define CAN_RX_QUEUE_DEPTH   8U

/* ---------------- 过滤器：全部接受 -> FIFO0 ---------------- */
static void can_filter_config(void)
{
    CAN_FilterTypeDef f;
    f.FilterBank           = 0U;
    f.FilterMode           = CAN_FILTERMODE_IDMASK;
    f.FilterScale          = CAN_FILTERSCALE_32BIT;
    f.FilterIdHigh         = 0x0000U;
    f.FilterIdLow          = 0x0000U;
    f.FilterMaskIdHigh     = 0x0000U;   /* 全 0 掩码 = 接受所有报文 */
    f.FilterMaskIdLow      = 0x0000U;
    f.FilterFIFOAssignment = CAN_RX_FIFO0;
    f.FilterActivation     = ENABLE;
    f.SlaveStartFilterBank = 14U;
    (void)HAL_CAN_ConfigFilter(&hcan1, &f);
}

void CAN_App_Init(void)
{
    if (s_started != 0U)
    {
        return;
    }
    memset(&s_stats, 0, sizeof(s_stats));

#if CAN_APP_LOOPBACK_MODE
    /* 切回环模式：MX_CAN1_Init 已跑过，改 Mode 重新 HAL_CAN_Init 一次 */
    hcan1.Init.Mode = CAN_MODE_LOOPBACK;
    if (HAL_CAN_Init(&hcan1) != HAL_OK)
    {
        BSP_UART_Printf("[CAN] loopback re-init FAIL\r\n");
        return;
    }
#endif

    can_filter_config();

    s_rx_queue = osMessageQueueNew(CAN_RX_QUEUE_DEPTH, sizeof(CanRxMsg_t), NULL);

    /* RX FIFO0 挂起中断 + 错误中断 + NVIC（CubeMX 未生成，代码侧使能，USER CODE 防回退） */
    (void)HAL_CAN_ActivateNotification(&hcan1,
                                       CAN_IT_RX_FIFO0_MSG_PENDING |
                                       CAN_IT_BUSOFF | CAN_IT_ERROR);
    HAL_NVIC_SetPriority(CAN1_RX0_IRQn, 5U, 0U);
    HAL_NVIC_EnableIRQ(CAN1_RX0_IRQn);

    if (HAL_CAN_Start(&hcan1) != HAL_OK)
    {
        BSP_UART_Printf("[CAN] start FAIL\r\n");
        return;
    }
    s_started = 1U;
    BSP_UART_Printf("[CAN] started, mode=%s\r\n",
#if CAN_APP_LOOPBACK_MODE
                    "LOOPBACK(internal)");
#else
                    "NORMAL(physical bus)");
#endif
}

/* ---------------- 通用发送（0x180 状态 / 0x182 注入测试共用） ---------------- */
static uint8_t s_roll_cnt = 0U;   /* 0x180/0x181 byte7 滚动计数器 */
static uint8_t s_dtc_roll = 0U;

static uint8_t can_send_frame(uint32_t std_id, const uint8_t *data, uint8_t dlc)
{
    CAN_TxHeaderTypeDef hdr;
    uint32_t mailbox;

    hdr.StdId = std_id;
    hdr.ExtId = 0U;
    hdr.IDE   = CAN_ID_STD;
    hdr.RTR   = CAN_RTR_DATA;
    hdr.DLC   = dlc;
    hdr.TransmitGlobalTime = DISABLE;

    if (HAL_CAN_AddTxMessage(&hcan1, &hdr, (uint8_t *)data, &mailbox) != HAL_OK)
    {
        s_stats.tx_fail++;
        return 0U;
    }
    s_stats.tx_ok++;
    return 1U;
}

static uint8_t can_send_status(void)
{
    VehState_t st;
    CanStatusFields_t f;
    uint8_t data[8];

    Veh_GetSnapshot(&st);

    f.door_mask  = (uint8_t)((st.door[0] ? 0x01U : 0U) | (st.door[1] ? 0x02U : 0U) |
                             (st.door[2] ? 0x04U : 0U) | (st.door[3] ? 0x08U : 0U));
    f.light_mask = (uint8_t)((st.turn[0] ? 0x01U : 0U) | (st.turn[1] ? 0x02U : 0U) |
                             (st.hazard ? 0x04U : 0U));
    f.mode     = CAN_App_GetRunMode();
    f.fault    = st.fault;
    f.fw_major = CAN_PROTO_FW_MAJOR;
    f.fw_minor = CAN_PROTO_FW_MINOR;
    /* 健康位：有活动/待确认 DTC 时置 0x01（含义见 can_proto.h） */
    {
        uint8_t act_mask = 0U;
        Dtc_GetMask(&act_mask, NULL);
        f.health = (act_mask != 0U) ? 0x01U : 0x00U;
    }
    f.roll_cnt = s_roll_cnt++;

    CanProto_EncodeStatus(&f, data);
    return can_send_frame(CAN_ID_STATUS, data, 8U);
}

/* ---------------- 周期发送 0x181 DTC 与故障统计 ---------------- */
static uint8_t can_send_dtc(void)
{
    CanDtcFields_t f;
    uint8_t data[8];
    DtcInfo_t info;

    memset(&f, 0, sizeof(f));
    Dtc_GetMask(&f.active_mask, &f.recovered_mask);

    Dtc_GetInfo((uint8_t)DTC_ID_SIM_INPUT, &info);
    f.cnt_sim = (info.occur_cnt > 255U) ? 255U : (uint8_t)info.occur_cnt;
    Dtc_GetInfo((uint8_t)DTC_ID_CAN_RX_OVF, &info);
    f.cnt_ovf = (info.occur_cnt > 255U) ? 255U : (uint8_t)info.occur_cnt;

    f.roll_cnt = s_dtc_roll++;
    CanProto_EncodeDtc(&f, data);
    return can_send_frame(CAN_ID_DTC, data, 8U);
}

/* ---------------- 诊断响应 0x708 发送 + RTT 日志（ASCII） ---------------- */
static void diag_log_frame(const char *tag, uint32_t std_id, const uint8_t *d, uint8_t len)
{
    char hex[3U * 8U + 1U];
    uint8_t i, pos = 0U;
    static const char HEXC[] = "0123456789ABCDEF";

    for (i = 0U; (i < len) && ((pos + 3U) < sizeof(hex)); i++)
    {
        hex[pos++] = HEXC[(d[i] >> 4) & 0x0FU];
        hex[pos++] = HEXC[d[i] & 0x0FU];
        hex[pos++] = ' ';
    }
    hex[pos] = '\0';
    BSP_UART_Printf("[DIAG] %s 0x%03lX len=%u: %s\r\n", tag,
                    (unsigned long)std_id, (unsigned)len, hex);
}

static void diag_send_resp(const uint8_t *resp, uint8_t len)
{
    if ((len > 0U) && (len <= 8U))
    {
        diag_log_frame("TX", CAN_ID_DIAG_RSP, resp, len);
        (void)can_send_frame(CAN_ID_DIAG_RSP, resp, len);
    }
}

/* ---------------- 启动自检：回环发一帧并等回读 ---------------- */
static void can_selftest(void)
{
#if CAN_APP_LOOPBACK_MODE
    uint8_t i;

    (void)can_send_status();

    for (i = 0U; i < 20U; i++)          /* 最多等 200ms */
    {
        CanRxMsg_t msg;
        if (osMessageQueueGet(s_rx_queue, &msg, NULL, 10U) == osOK)
        {
            s_stats.rx_ok++;
            s_stats.selftest_ok = 1U;
            BSP_UART_Printf("[CAN] selftest PASS: echo ID=0x%03lX DLC=%u d0=0x%02X\r\n",
                            (unsigned long)msg.id, (unsigned)msg.dlc,
                            (unsigned)msg.data[0]);
            return;
        }
    }
    s_stats.selftest_ok = 0U;
    BSP_UART_Printf("[CAN] selftest FAIL: no echo in 200ms\r\n");
#else
    /* 正常模式（物理总线）：无回读路径，验证状态帧能否交到 TX
       （适配器在总线上会 ACK；链路质量由 PC 端收包/滚动计数验证） */
    s_stats.selftest_ok = (can_send_status() != 0U) ? 1U : 0U;
    BSP_UART_Printf("[CAN] selftest %s: status frame %s (normal mode)\r\n",
                    (s_stats.selftest_ok != 0U) ? "PASS" : "FAIL",
                    (s_stats.selftest_ok != 0U) ? "TX ok" : "TX fail");
#endif
}

/* 回环注入 0x182 序列（步骤机）：端到端验证 CAN->RX->状态机->UI。
 * 序列 = 双闪开 -> 左转向开（双闪期间，预期状态机拒绝 ack4）-> 双闪关
 *        -> 故障注入开（600ms，D0 经 300ms 去抖转活动）-> 注入关（转已恢复）
 *        -> 清除全部（预期 ack1）
 * 必须在主循环内分步发送：每步之间主循环正常消费 RX 队列，回读帧实时处理，
 * bodyTask 能在 fault 保持窗口内多次运行 Dtc_Update，去抖/恢复真实生效。
 * 禁止改回"循环前阻塞连发"——那会把 6 帧堆进 RX 队列被一次性突发裁决，
 * fault 窗口被压缩到单个 Dtc_Update 周期内，去抖永远无法确认（已踩坑）。
 * 仅回环阶段验证；正常模式后由 PC 发送，步骤机不再启动 */
#if CAN_APP_LOOPBACK_MODE
static uint8_t  s_inj_step = 0U;    /* 0..5 发送步骤，6=完成 */
static uint32_t s_inj_next = 0U;    /* 下一步发送时刻 */

static void inject_step_run(void)
{
    uint32_t now = osKernelGetTickCount();

    if ((s_inj_step >= 6U) || (now < s_inj_next))
    {
        return;
    }

    switch (s_inj_step)
    {
    case 0:     /* 双闪开 */
    {
        uint8_t f[4] = { 2U, 0U, 1U, 0U };
        (void)can_send_frame(CAN_ID_CTRL_REQ, f, 4U);
        s_inj_next = now + 50U;
        s_inj_step = 1U;
        break;
    }
    case 1:     /* 左转向开（双闪期间，预期 ack4） */
    {
        uint8_t f[4] = { 1U, 0U, 1U, 0U };
        (void)can_send_frame(CAN_ID_CTRL_REQ, f, 4U);
        s_inj_next = now + 50U;
        s_inj_step = 2U;
        break;
    }
    case 2:     /* 双闪关 */
    {
        uint8_t f[4] = { 2U, 0U, 0U, 0U };
        (void)can_send_frame(CAN_ID_CTRL_REQ, f, 4U);
        BSP_UART_Printf("[CAN] inject seq: haz ON -> turn L (expect ack4) -> haz OFF\r\n");
        s_inj_next = now + 600U;
        s_inj_step = 3U;
        break;
    }
    case 3:     /* 故障注入开（保持 600ms，D0 去抖 300ms 确认） */
    {
        uint8_t f[4] = { 3U, 0U, 1U, 0U };
        (void)can_send_frame(CAN_ID_CTRL_REQ, f, 4U);
        s_inj_next = now + 600U;
        s_inj_step = 4U;
        break;
    }
    case 4:     /* 故障注入关（300ms 恢复确认后转已恢复） */
    {
        uint8_t f[4] = { 3U, 0U, 0U, 0U };
        (void)can_send_frame(CAN_ID_CTRL_REQ, f, 4U);
        s_inj_next = now + 600U;
        s_inj_step = 5U;
        break;
    }
    case 5:     /* 清除全部（D0 已恢复 -> 已清除；未触发 DTC 保持未触发） */
    {
        uint8_t f[4] = { 4U, 0xFFU, 0U, 0U };
        (void)can_send_frame(CAN_ID_CTRL_REQ, f, 4U);
        BSP_UART_Printf("[CAN] inject dtc seq: fault ON -> OFF -> clr ALL (expect ack1)\r\n");
        s_inj_step = 6U;
        break;
    }
    default:
        s_inj_step = 6U;
        break;
    }
}
#endif /* CAN_APP_LOOPBACK_MODE */

/* ---------------- 诊断通道回环自检步骤机（仅回环模式） ----------------
 * 车身注入序列完成后 500ms 启动：分步回环发送 0x700 诊断请求（含故意非法
 * 用例）+ 0x182 故障注入联动，验证 0x22/0x19/0x14 全路径与否定响应。
 * 必须与 RX 消费交错分步发送（防堆帧突发，见 inject_step_run 教训）。
 * 实机验证口径：RTT [DIAG] 行的 TX/INJ 帧内容逐条比对 expect 字段。 */
#if CAN_APP_LOOPBACK_MODE
typedef struct
{
    uint32_t    id;         /* 帧类型：0x700 诊断 / 0x182 控制 */
    uint8_t     len;
    uint8_t     data[4];
    uint32_t    gap_ms;     /* 发送后等待（保证前序请求/响应已消费完） */
    const char *expect;     /* 期望响应（RTT 日志核对用） */
} DiagTestStep_t;

static const DiagTestStep_t DIAG_TEST_SEQ[] = {
    /* 读固件版本 DID 0xF100 -> 期望 05 62 F1 00 00 03 */
    { CAN_ID_DIAG_REQ, 4U, { 0x03U, 0x22U, 0xF1U, 0x00U }, 300U, "05 62 F1 00 00 03" },
    /* 读 CAN 统计 DID 0xF102 -> 期望 07 62 F1 02 tx rx ovf err */
    { CAN_ID_DIAG_REQ, 4U, { 0x03U, 0x22U, 0xF1U, 0x02U }, 300U, "07 62 F1 02 ..." },
    /* 非法 DID 0x9999 -> 期望否定 03 7F 22 31 */
    { CAN_ID_DIAG_REQ, 4U, { 0x03U, 0x22U, 0x99U, 0x99U }, 300U, "03 7F 22 31" },
    /* 读门状态 DID 0x0100 -> 期望 04 62 01 00 mask */
    { CAN_ID_DIAG_REQ, 4U, { 0x03U, 0x22U, 0x01U, 0x00U }, 300U, "04 62 01 00 mm" },
    /* 0x19/0x01 有记录 DTC 数量 -> 期望 03 59 01 cnt */
    { CAN_ID_DIAG_REQ, 3U, { 0x02U, 0x19U, 0x01U }, 300U, "03 59 01 nn" },
    /* 0x19/0x02 查 D0（车身注入后 D0=已清除(05) 0 次）-> 期望 05 59 02 00 05 00 */
    { CAN_ID_DIAG_REQ, 4U, { 0x03U, 0x19U, 0x02U, 0x00U }, 300U, "05 59 02 00 05 00" },
    /* 0x182 故障注入开（等待 D0 经 300ms 去抖转活动） */
    { CAN_ID_CTRL_REQ, 4U, { 0x03U, 0x00U, 0x01U, 0x00U }, 500U, "(SM ack1, D0 ACT)" },
    /* 0x14 清 D0，D0 活动 -> 期望否定 03 7F 14 22（活动故障拒清） */
    { CAN_ID_DIAG_REQ, 3U, { 0x02U, 0x14U, 0x00U }, 400U, "03 7F 14 22" },
    /* 0x182 故障注入关（等待 D0 恢复确认转已恢复） */
    { CAN_ID_CTRL_REQ, 4U, { 0x03U, 0x00U, 0x00U, 0x00U }, 500U, "(SM ack1, D0 RECOV)" },
    /* 0x14 清 D0，D0 已恢复 -> 期望肯定 01 54（经裁决异步回执） */
    { CAN_ID_DIAG_REQ, 3U, { 0x02U, 0x14U, 0x00U }, 400U, "01 54" },
    /* 0x14 非法 DTC 编号 5 -> 期望否定 03 7F 14 31 */
    { CAN_ID_DIAG_REQ, 3U, { 0x02U, 0x14U, 0x05U }, 300U, "03 7F 14 31" },
    /* 0x19/0x01 复读 DTC 计数 -> 期望 03 59 01 01（D0 已清除仍算"有记录"，cnt=1） */
    { CAN_ID_DIAG_REQ, 3U, { 0x02U, 0x19U, 0x01U }, 300U, "03 59 01 01" },
    /* 0x19/0x02 复读 D0 -> 期望 05 59 02 00 05 00（已清除，次数归零） */
    { CAN_ID_DIAG_REQ, 4U, { 0x03U, 0x19U, 0x02U, 0x00U }, 0U, "05 59 02 00 05 00" },
};
#define DIAG_TEST_NUM   (sizeof(DIAG_TEST_SEQ) / sizeof(DIAG_TEST_SEQ[0]))

static uint8_t  s_dtest_step  = 0U;
static uint8_t  s_dtest_armed = 0U;     /* 车身注入序列完成后置位 */
static uint32_t s_dtest_next  = 0U;

static void diag_test_step_run(void)
{
    uint32_t now = osKernelGetTickCount();

    if ((s_dtest_armed == 0U) || (s_dtest_step >= DIAG_TEST_NUM) || (now < s_dtest_next))
    {
        return;
    }
    {
        const DiagTestStep_t *st = &DIAG_TEST_SEQ[s_dtest_step];

        diag_log_frame("INJ", st->id, st->data, st->len);
        BSP_UART_Printf("[DIAG] step%u expect: %s\r\n", (unsigned)s_dtest_step, st->expect);
        (void)can_send_frame(st->id, st->data, st->len);
        s_dtest_next = now + st->gap_ms;
        s_dtest_step++;
        if (s_dtest_step >= DIAG_TEST_NUM)
        {
            BSP_UART_Printf("[DIAG] diag inject seq done\r\n");
        }
    }
}
#endif /* CAN_APP_LOOPBACK_MODE */
/* 0x182 异步 ACK 回执跟踪：pending 登记 -> 快照裁决落地 -> 回帧 */
typedef struct
{
    uint8_t  used;
    uint16_t vseq;      /* Veh_Submit 内部序号（匹配快照 last_ack_seq） */
    uint8_t  type;
    uint8_t  index;
    uint8_t  req_seq;   /* 请求自带 seq（回显给 PC） */
} CanAckPend_t;
static CanAckPend_t s_ack_pend[4];

static void can_ack_pend_add(uint16_t vseq, uint8_t type, uint8_t index, uint8_t req_seq)
{
    if (vseq == 0U)
    {
        return;
    }
    for (uint8_t i = 0U; i < 4U; i++)
    {
        if (s_ack_pend[i].used == 0U)
        {
            s_ack_pend[i].used    = 1U;
            s_ack_pend[i].vseq    = vseq;
            s_ack_pend[i].type    = type;
            s_ack_pend[i].index   = index;
            s_ack_pend[i].req_seq = req_seq;
            return;
        }
    }
    /* 满则覆盖最旧（PC 端同步等待，实际并发 <=1；GUI 连点风险可接受） */
    static uint8_t rot = 0U;
    s_ack_pend[rot].used    = 1U;
    s_ack_pend[rot].vseq    = vseq;
    s_ack_pend[rot].type    = type;
    s_ack_pend[rot].index   = index;
    s_ack_pend[rot].req_seq = req_seq;
    rot = (uint8_t)((rot + 1U) & 3U);
}

static void can_ack_poll(void)
{
    VehState_t snap;
    Veh_GetSnapshot(&snap);
    if (snap.last_ack_src != VEH_SRC_CAN || snap.last_ack_seq == 0U)
    {
        return;
    }
    for (uint8_t i = 0U; i < 4U; i++)
    {
        if (s_ack_pend[i].used != 0U && s_ack_pend[i].vseq == snap.last_ack_seq)
        {
            uint8_t ackd[4] = { snap.last_ack_type, s_ack_pend[i].index,
                                (uint8_t)snap.last_ack, s_ack_pend[i].req_seq };
            (void)can_send_frame(CAN_ID_CTRL_REQ, ackd, 4U);
            s_ack_pend[i].used = 0U;
            break;
        }
    }
}

void CAN_App_Task(void *argument)
{
    (void)argument;

    /* 等 defaultTask 完成 CAN_App_Init */
    while (s_started == 0U)
    {
        osDelay(10U);
    }

    can_selftest();
#if CAN_APP_LOOPBACK_MODE
    s_inj_next = osKernelGetTickCount() + 200U;   /* 自检后 200ms 开始分步注入 */
#endif

    uint32_t last_tx = osKernelGetTickCount();
    uint32_t last_stat = last_tx;

    for (;;)
    {
        CanRxMsg_t msg;

        /* RX 队列消费：0x182 -> 状态机请求；0x700 -> 诊断服务；其余忽略计数 */
        while (osMessageQueueGet(s_rx_queue, &msg, NULL, 0U) == osOK)
        {
            s_stats.rx_ok++;        /* 收到即计数（含回环回读） */
            if (msg.id == CAN_ID_CTRL_REQ)
            {
                CanCtrlReqFields_t req;
                if (CanProto_DecodeCtrlReq(msg.data, msg.dlc, &req) == 0)
                {
                    VehAck_t ack;
                    uint16_t vseq = Veh_Submit((VehReqType_t)req.type, VEH_SRC_CAN,
                                               req.index, req.value, &ack);
                    s_stats.rx_ctrl++;
                    /* ACK 回执（CAN报文协议文档 §3，ack=最终裁决 1/2/3/4/5）：
                     * Veh_Submit 异步裁决，登记 pending，等快照 last_ack_seq 落地后
                     * 由 can_ack_poll 发 0x182 DLC=4 回帧。byte3 回显请求自带 seq
                     * （PC 端按自身序号匹配，板内全局 s_seq 不可回显）。 */
                    can_ack_pend_add(vseq, req.type, req.index, req.seq);
                    /* 受控态刷新：合法 0x182（含回执外的任意 type）即视为 PC 在线 */
                    s_ctrl_ever = 1U;
                    s_last_ctrl_tick = osKernelGetTickCount();
                }
                else
                {
                    s_stats.rx_unknown++;   /* DLC 不足按无效帧统计 */
                }
            }
            else if (msg.id == CAN_ID_DIAG_REQ)
            {
                uint8_t dresp[8];
                uint8_t dlen = 0U;

                s_stats.rx_diag++;
                if (Diag_ProcessRequest(msg.data, msg.dlc, dresp, &dlen) != 0)
                {
                    diag_send_resp(dresp, dlen);
                }
            }
            else if (msg.id == CAN_ID_OTA_DOWN)
            {
                /* OTA 下行转发 otaTask（非阻塞入队，W25Q 写/擦在对方任务做，
                 * 不阻塞本任务周期报文） */
                s_stats.rx_ota++;
                OTA_App_Feed(msg.data, msg.dlc);
            }
            else
            {
                /* 回环自收的 0x180/0x181/0x708/0x191，仅计数 */
                s_stats.rx_unknown++;
            }
        }

#if CAN_APP_LOOPBACK_MODE
        inject_step_run();      /* 分步注入（与消费交错，见函数头注释） */
        /* 车身注入完成后 500ms 启动诊断自检序列 */
        if ((s_inj_step >= 6U) && (s_dtest_armed == 0U))
        {
            s_dtest_armed = 1U;
            s_dtest_next = osKernelGetTickCount() + 500U;
        }
        diag_test_step_run();
#endif

        /* 0x14 清除回执跟踪（异步，响应经此发出） */
        {
            uint8_t dresp[8];
            uint8_t dlen = 0U;
            if (Diag_Poll(dresp, &dlen) != 0)
            {
                diag_send_resp(dresp, dlen);
            }
        }

        /* 周期发送 0x180 状态 + 0x181 DTC 统计 */
        uint32_t now = osKernelGetTickCount();

        /* 受控模式裁决 + D1 CAN_COMM_ERROR 条件评估（协议：仅受控模式生效） */
        {
            uint8_t ctrl = ((s_ctrl_ever != 0U) &&
                            ((now - s_last_ctrl_tick) < CAN_CTRL_TIMEOUT_MS)) ? 1U : 0U;
            static uint8_t s_ctrl_prev = 0U;    /* 上电未受控，首个循环不打印 */

            if (ctrl != s_ctrl_prev)
            {
                if (ctrl != 0U)
                {
                    BSP_UART_Printf("[CAN] mode -> CAN_CTRL(0x02) (0x182 active)\r\n");
                }
                else
                {
                    BSP_UART_Printf("[CAN] mode -> LOCAL_SIM(0x01) (0x182 silent >=5s, D1 set)\r\n");
                }
                s_ctrl_prev = ctrl;
            }
            /* D1 条件：曾受控且当前静默 >=5s；收到新 0x182 后条件消失，
             * 经 100ms 恢复确认转已恢复（非锁存，可反复触发） */
            Dtc_NotifyCanComm((uint8_t)((s_ctrl_ever != 0U) && (ctrl == 0U)));
        }

        can_ack_poll();
        if ((now - last_tx) >= CAN_STATUS_PERIOD_MS)
        {
            last_tx = now;
            (void)can_send_status();
            (void)can_send_dtc();
        }

        /* 每 5s 打印一次统计（回环阶段验证用，正常模式保留） */
        if ((now - last_stat) >= 5000U)
        {
            last_stat = now;
            /* debug-ota-end-app-freeze 插桩：stat 行增 txf（AddTxMessage 失败计数），
             * 用于区分"任务冻结"与"TX 通道瘫（mailbox 满/bus-off）"两类挂死 */
            BSP_UART_Printf("[CAN] stat tx=%lu txf=%lu rx=%lu ctrl=%lu diag=%lu ota=%lu unk=%lu err=%lu\r\n",
                            (unsigned long)s_stats.tx_ok,
                            (unsigned long)s_stats.tx_fail,
                            (unsigned long)s_stats.rx_ok,
                            (unsigned long)s_stats.rx_ctrl,
                            (unsigned long)s_stats.rx_diag,
                            (unsigned long)s_stats.rx_ota,
                            (unsigned long)s_stats.rx_unknown,
                            (unsigned long)s_stats.err_count);
            /* 调试：bxCAN 错误取证（ESR bit[15:8]=TEC, bit[23:16]=REC, LEC 3=ACK错） */
            {
                uint32_t esr = hcan1.Instance->ESR;
                BSP_UART_Printf("[CAN] dbg esr=0x%08lX lec=%lu tec=%lu rec=%lu\r\n",
                                (unsigned long)esr,
                                (unsigned long)(esr & 0x7U),
                                (unsigned long)((esr >> 8) & 0xFFU),
                                (unsigned long)((esr >> 16) & 0xFFU));
                /* 模式/位时序/发送状态取证：MCR bit4=NART；TSR bit[31:29]=TME */
                BSP_UART_Printf("[CAN] dbg2 mcr=0x%08lX btr=0x%08lX tsr=0x%08lX rate=%u\r\n",
                                (unsigned long)hcan1.Instance->MCR,
                                (unsigned long)hcan1.Instance->BTR,
                                (unsigned long)hcan1.Instance->TSR);
            }
        }

        Health_Alive(HEALTH_ID_CAN);
        osDelay(10U);
    }
}

void CAN_App_GetStats(CanStats_t *out)
{
    if (out != NULL)
    {
        __disable_irq();
        *out = s_stats;
        __enable_irq();
    }
}

uint8_t CAN_App_GetRunMode(void)
{
    /* 收到过 0x182 且距最近一帧 <5s = CAN 受控；否则本地模拟
     * （与 0x180 byte2 / DID 0xF101 口径一致） */
    if ((s_ctrl_ever != 0U) &&
        ((osKernelGetTickCount() - s_last_ctrl_tick) < CAN_CTRL_TIMEOUT_MS))
    {
        return CAN_PROTO_MODE_CAN_CTRL;
    }
    return CAN_PROTO_MODE_LOCAL_SIM;
}

uint8_t CAN_App_IsStarted(void)
{
    return s_started;
}

uint8_t CAN_App_SendFrame(uint32_t std_id, const uint8_t *data, uint8_t dlc)
{
    return can_send_frame(std_id, data, dlc);
}

/* ---------------- HAL 回调（中断上下文） ---------------- */

void HAL_CAN_RxFifo0MsgPendingCallback(CAN_HandleTypeDef *hcan)
{
    CAN_RxHeaderTypeDef hdr;
    uint8_t data[8];
    CanRxMsg_t msg;

    if (HAL_CAN_GetRxMessage(hcan, CAN_RX_FIFO0, &hdr, data) != HAL_OK)
    {
        return;
    }
    msg.id  = (hdr.IDE == CAN_ID_STD) ? hdr.StdId : hdr.ExtId;
    msg.dlc = (uint8_t)hdr.DLC;
    memcpy(msg.data, data, 8U);
    if (osMessageQueuePut(s_rx_queue, &msg, 0U, 0U) != osOK)
    {
        /* 队列满丢帧：计数并触发 CAN_RX_OVERFLOW DTC（5s 静默后恢复） */
        s_stats.rx_overrun++;
        Dtc_NotifyRxOverflow();
    }
}

void HAL_CAN_ErrorCallback(CAN_HandleTypeDef *hcan)
{
    (void)hcan;
    s_stats.err_count++;
}
