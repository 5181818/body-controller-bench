/**
  ******************************************************************************
  * @file    diag_svc.c
  * @brief   有限 UDS 子集诊断服务实现（协议定义与格式见 diag_svc.h）
  ******************************************************************************
  */
#include "diag_svc.h"
#include "can_proto.h"
#include "can_app.h"
#include "vehicle_sm.h"
#include "dtc_mgr.h"
#include "cmsis_os.h"

#include <string.h>

/* ---------------- 配置常量 ---------------- */
#define DIAG_CLEAR_TIMEOUT_MS   500U   /* 0x14 回执序号匹配超时（超时后复读验证） */

/* ---------------- 0x14 挂起清除状态 ---------------- */
static struct
{
    uint8_t  active;        /* 1=有待裁决的清除请求 */
    uint16_t seq;           /* Veh_Submit 返回的请求序号 */
    uint32_t start_tick;    /* 提交时刻 */
    uint8_t  target_id;     /* 0..4 或 0xFF=全部 */
    uint8_t  pre_rec;       /* 提交前"已恢复掩码"中的目标位（超时复读验证用） */
} s_pend;

/* ---------------- 内部辅助 ---------------- */

static int diag_neg(uint8_t sid, uint8_t nrc, uint8_t resp[8], uint8_t *len)
{
    resp[0] = 0x03U;
    resp[1] = DIAG_NEG_SID;
    resp[2] = sid;
    resp[3] = nrc;
    *len = 4U;
    return 1;
}

static uint8_t sat255(uint32_t v)
{
    return (v > 255U) ? 255U : (uint8_t)v;
}

/* 读 DID（返回数据长度，0=不支持 -> NRC 0x31）；DID 表见 diag_svc.h */
static uint8_t did_read(uint16_t did, uint8_t *out)
{
    switch (did)
    {
    case DIAG_DID_DOOR:
    {
        VehState_t st;
        Veh_GetSnapshot(&st);
        out[0] = (uint8_t)((st.door[0] ? 0x01U : 0U) | (st.door[1] ? 0x02U : 0U) |
                           (st.door[2] ? 0x04U : 0U) | (st.door[3] ? 0x08U : 0U));
        return 1U;
    }

    case DIAG_DID_LIGHT:
    {
        VehState_t st;
        Veh_GetSnapshot(&st);
        out[0] = (uint8_t)((st.turn[0] ? 0x01U : 0U) | (st.turn[1] ? 0x02U : 0U) |
                           (st.hazard ? 0x04U : 0U));
        return 1U;
    }

    case DIAG_DID_FW_VER:
        out[0] = CAN_PROTO_FW_MAJOR;
        out[1] = CAN_PROTO_FW_MINOR;
        return 2U;

    case DIAG_DID_ECU_MODE:
        out[0] = CAN_App_GetRunMode();
        return 1U;

    case DIAG_DID_CAN_STATS:
    {
        CanStats_t s;
        CAN_App_GetStats(&s);
        out[0] = sat255(s.tx_ok);
        out[1] = sat255(s.rx_ok);
        out[2] = sat255(s.rx_overrun);
        out[3] = sat255(s.err_count);
        return 4U;
    }

    case DIAG_DID_OTA_STATUS:
        out[0] = 0x00U;         /* OTA 未实现（预留） */
        return 1U;

    case DIAG_DID_HEALTH:
    {
        uint8_t act = 0U;
        Dtc_GetMask(&act, NULL);
        out[0] = (act != 0U) ? 0x01U : 0x00U;
        return 1U;
    }

    default:
        return 0U;
    }
}

/* ---------------- SID 处理 ---------------- */

static int svc_22(const uint8_t *p, uint8_t sf_len, uint8_t resp[8], uint8_t *len)
{
    uint16_t did;
    uint8_t  n;

    if (sf_len != 3U)       /* PCI, SID, DID_hi, DID_lo：单 DID 单帧 */
    {
        return diag_neg(DIAG_SID_RDBI, DIAG_NRC_BAD_LENGTH, resp, len);
    }

    did = (uint16_t)(((uint16_t)p[1] << 8) | (uint16_t)p[2]);
    n = did_read(did, &resp[4]);
    if (n == 0U)
    {
        return diag_neg(DIAG_SID_RDBI, DIAG_NRC_REQUEST_OUT_OF_RANGE, resp, len);
    }

    resp[0] = (uint8_t)(3U + n);    /* PCI = 0x62+DID+数据 */
    resp[1] = DIAG_SID_RDBI + 0x40U;
    resp[2] = (uint8_t)(did >> 8);
    resp[3] = (uint8_t)(did & 0xFFU);
    *len = (uint8_t)(4U + n);
    return 1;
}

static int svc_19(const uint8_t *p, uint8_t sf_len, uint8_t resp[8], uint8_t *len)
{
    uint8_t sub;

    if (sf_len < 2U)
    {
        return diag_neg(DIAG_SID_RDTCI, DIAG_NRC_BAD_LENGTH, resp, len);
    }

    sub = p[1];
    if (sub == 0x01U)       /* 报告有记录 DTC 数量 */
    {
        uint8_t i, cnt = 0U;

        if (sf_len != 2U)
        {
            return diag_neg(DIAG_SID_RDTCI, DIAG_NRC_BAD_LENGTH, resp, len);
        }
        for (i = 0U; i < (uint8_t)DTC_ID_NUM; i++)
        {
            DtcInfo_t info;
            Dtc_GetInfo(i, &info);
            if (info.state != DTC_ST_NONE)
            {
                cnt++;
            }
        }
        resp[0] = 0x03U;
        resp[1] = DIAG_SID_RDTCI + 0x40U;
        resp[2] = sub;
        resp[3] = cnt;
        *len = 4U;
        return 1;
    }

    if (sub == 0x02U)       /* 查询单个 DTC（状态+次数，项目状态编码） */
    {
        uint8_t id;
        DtcInfo_t info;

        if (sf_len != 3U)
        {
            return diag_neg(DIAG_SID_RDTCI, DIAG_NRC_BAD_LENGTH, resp, len);
        }
        id = p[2];
        if (id >= (uint8_t)DTC_ID_NUM)
        {
            return diag_neg(DIAG_SID_RDTCI, DIAG_NRC_REQUEST_OUT_OF_RANGE, resp, len);
        }
        Dtc_GetInfo(id, &info);
        resp[0] = 0x05U;        /* PCI = 0x59+sub+id+state+cnt（5 字节） */
        resp[1] = DIAG_SID_RDTCI + 0x40U;
        resp[2] = sub;
        resp[3] = id;
        resp[4] = (uint8_t)info.state;
        resp[5] = sat255(info.occur_cnt);
        *len = 6U;
        return 1;
    }

    return diag_neg(DIAG_SID_RDTCI, DIAG_NRC_SUBFUNC_UNSUPPORTED, resp, len);
}

static int svc_14(const uint8_t *p, uint8_t sf_len, uint8_t resp[8], uint8_t *len)
{
    uint8_t id;
    uint8_t rec_mask = 0U;
    uint8_t pre_rec;
    VehAck_t imm = VEH_ACK_NONE;
    uint16_t seq;

    if (sf_len != 2U)       /* PCI, SID, dtc_id：1 字节 DTC 编号（0..4/0xFF） */
    {
        return diag_neg(DIAG_SID_CDTCI, DIAG_NRC_BAD_LENGTH, resp, len);
    }

    id = p[1];
    if ((id != DTC_ID_ALL) && (id >= (uint8_t)DTC_ID_NUM))
    {
        return diag_neg(DIAG_SID_CDTCI, DIAG_NRC_REQUEST_OUT_OF_RANGE, resp, len);
    }

    /* 清除必须经 vehicle_sm 请求队列裁决（dtc_mgr.h/vehicle_sm.h 约定），
     * 响应在 Diag_Poll 中根据回执发出——此处不返回肯定响应 */
    Dtc_GetMask(NULL, &rec_mask);
    pre_rec = (id == DTC_ID_ALL) ? rec_mask : (uint8_t)(rec_mask & (uint8_t)(1U << id));

    seq = Veh_Submit(VEH_REQ_DTC_CLEAR, VEH_SRC_CAN, id, 0U, &imm);
    if (seq == 0U)
    {
        return diag_neg(DIAG_SID_CDTCI, DIAG_NRC_CONDITIONS_NOT_CORRECT, resp, len);
    }
    if (imm == VEH_ACK_QUEUE_FULL)
    {
        return diag_neg(DIAG_SID_CDTCI, DIAG_NRC_RESPONSE_PENDING, resp, len);
    }

    s_pend.active     = 1U;
    s_pend.seq        = seq;
    s_pend.start_tick = osKernelGetTickCount();
    s_pend.target_id  = id;
    s_pend.pre_rec    = pre_rec;
    return 0;
}

/* ---------------- 对外接口 ---------------- */

int Diag_ProcessRequest(const uint8_t *data, uint8_t dlc,
                        uint8_t resp[8], uint8_t *len)
{
    uint8_t sf_len;
    uint8_t sid;

    if (dlc < 2U)
    {
        return 0;                       /* 连 PCI+SID 都不完整，不响应 */
    }

    sf_len = (uint8_t)(data[0] & 0x0FU);
    if ((data[0] & 0xF0U) != 0U)        /* 仅支持单帧（FF/CF 不支持） */
    {
        return diag_neg(data[1], DIAG_NRC_BAD_LENGTH, resp, len);
    }
    if ((sf_len == 0U) || (dlc < (uint8_t)(sf_len + 1U)))
    {
        return diag_neg(data[1], DIAG_NRC_BAD_LENGTH, resp, len);
    }

    sid = data[1];
    switch (sid)
    {
    case DIAG_SID_RDBI:     return svc_22(&data[1], sf_len, resp, len);
    case DIAG_SID_RDTCI:    return svc_19(&data[1], sf_len, resp, len);
    case DIAG_SID_CDTCI:    return svc_14(&data[1], sf_len, resp, len);
    default:                /* 含未实现的 0x10/0x3E/0x31 */
        return diag_neg(sid, DIAG_NRC_SERVICE_UNSUPPORTED, resp, len);
    }
}

int Diag_Poll(uint8_t resp[8], uint8_t *len)
{
    VehState_t st;
    uint32_t now;

    if (s_pend.active == 0U)
    {
        return 0;
    }

    Veh_GetSnapshot(&st);

    /* 回执序号匹配：bodyTask 已裁决本清除请求 */
    if ((st.last_ack_seq == s_pend.seq) &&
        (st.last_ack_type == (uint8_t)VEH_REQ_DTC_CLEAR) &&
        (st.last_ack_src == (uint8_t)VEH_SRC_CAN))
    {
        s_pend.active = 0U;
        if (st.last_ack == VEH_ACK_OK)
        {
            resp[0] = 0x01U;
            resp[1] = DIAG_SID_CDTCI + 0x40U;
            *len = 2U;
            return 1;
        }
        /* REJECT_ACTIVE=活动/待确认拒绝 -> NRC 0x22；其他拒绝按 0x31 处理 */
        return diag_neg(DIAG_SID_CDTCI,
                        (st.last_ack == VEH_ACK_REJECT_ACTIVE)
                            ? DIAG_NRC_CONDITIONS_NOT_CORRECT
                            : DIAG_NRC_REQUEST_OUT_OF_RANGE,
                        resp, len);
    }

    /* 超时兜底（回执被其他请求覆盖等竞态）：复读 DTC 状态验证实际结果，
     * 满足"清除请求后必须重新读取 DTC 验证"（任务书 §10） */
    now = osKernelGetTickCount();
    if ((now - s_pend.start_tick) >= DIAG_CLEAR_TIMEOUT_MS)
    {
        uint8_t i, rec_mask = 0U, ok = 1U;

        s_pend.active = 0U;
        Dtc_GetMask(NULL, &rec_mask);
        if ((s_pend.pre_rec & rec_mask) != 0U)
        {
            ok = 0U;                    /* 目标 DTC 仍有"已恢复"记录：未清除成功 */
        }
        else
        {
            /* 提交前有记录的 DTC 必须已转"已清除"才算成功 */
            for (i = 0U; i < (uint8_t)DTC_ID_NUM; i++)
            {
                uint8_t bit = (uint8_t)(1U << i);
                DtcInfo_t info;
                if ((s_pend.pre_rec & bit) == 0U)
                {
                    continue;
                }
                Dtc_GetInfo(i, &info);
                if (info.state != DTC_ST_CLEARED)
                {
                    ok = 0U;
                    break;
                }
            }
        }

        if (ok != 0U)
        {
            resp[0] = 0x01U;
            resp[1] = DIAG_SID_CDTCI + 0x40U;
            *len = 2U;
            return 1;
        }
        return diag_neg(DIAG_SID_CDTCI, DIAG_NRC_CONDITIONS_NOT_CORRECT, resp, len);
    }

    return 0;
}
