/**
  ******************************************************************************
  * @file    can_proto.c
  * @brief   CAN 报文编解码实现（字段定义见 can_proto.h，与项目任务书一致）
  ******************************************************************************
  */
#include "can_proto.h"
#include <stddef.h>

void CanProto_EncodeStatus(const CanStatusFields_t *f, uint8_t data[8])
{
    if ((f == NULL) || (data == NULL))
    {
        return;
    }
    data[0] = (uint8_t)(f->door_mask & 0x0FU);
    data[1] = (uint8_t)(f->light_mask & 0x07U);
    data[2] = f->mode;
    data[3] = (f->fault != 0U) ? 1U : 0U;
    data[4] = f->fw_major;
    data[5] = f->fw_minor;
    data[6] = f->health;
    data[7] = f->roll_cnt;
}

int CanProto_DecodeCtrlReq(const uint8_t *data, uint8_t dlc, CanCtrlReqFields_t *out)
{
    if ((data == NULL) || (out == NULL))
    {
        return -1;
    }
    if (dlc < 4U)
    {
        return -1;                  /* 无效帧：不越界，调用方按统计处理 */
    }
    out->type  = data[0];
    out->index = data[1];
    /* byte2 原样透传（不归一为 0/1）：type0-4 只用 0/1 行为不变；
     * type5 Flash 注入需携带位掩码（0x01-0x07，O9） */
    out->value = data[2];
    out->seq   = data[3];
    return 0;
}

void CanProto_EncodeDtc(const CanDtcFields_t *f, uint8_t data[8])
{
    if ((f == NULL) || (data == NULL))
    {
        return;
    }
    data[0] = f->active_mask;
    data[1] = f->recovered_mask;
    data[2] = f->cnt_sim;
    data[3] = f->cnt_ovf;
    data[4] = 0U;
    data[5] = 0U;
    data[6] = 0U;
    data[7] = f->roll_cnt;
}
