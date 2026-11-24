/**
  * @file    ui_main.c
  * @brief   BodyCtrl UI（阶段二）：状态页 + 车身控制页，按钮经请求队列接状态机
  *
  * 页面结构（240x320 竖屏）：
  *   P1 STATUS  : 固件版本 / 数据来源 / 运行模式 / 故障注入 + 跳转按钮
  *   P2 CONTROL : 四门 2x2 按钮 + 左/右转向灯 + 双闪 + ACK 回显 + 返回按钮
 *   P3 DTC     : 5 条 DTC 状态/次数 + 清除按钮（经队列裁决）+ ACK 回显 + 返回
  *
  * 请求链路（补任务书 §5.2 / §7）：
  *   按钮回调只提交 Veh_Submit() 请求 -> bodyTask 状态机裁决 ->
  *   lv_timer(100ms, 本任务内) 读权威快照回显；界面不本地伪造最终状态。
  */
#include "ui_main.h"
#include "can_proto.h"
#include "vehicle_sm.h"
#include "dtc_mgr.h"
#include "bsp_uart.h"

/* ---------------- 页面对象 ---------------- */
static lv_obj_t *s_page_status;
static lv_obj_t *s_page_ctrl;
static lv_obj_t *s_page_dtc;

/* 状态页标签 */
static lv_obj_t *s_lbl_fault;

/* 控制页对象 */
static lv_obj_t *s_btn_door[4];
static lv_obj_t *s_lbl_door[4];
static lv_obj_t *s_btn_turn[2];
static lv_obj_t *s_lbl_turn[2];
static lv_obj_t *s_btn_hazard;
static lv_obj_t *s_lbl_hazard;
static lv_obj_t *s_lbl_ack;

/* DTC 页对象 */
static lv_obj_t *s_lbl_dtc[DTC_ID_NUM];
static lv_obj_t *s_lbl_dtc_ack;

static const char *DOOR_NAME[4] = { "FL", "FR", "RL", "RR" };

/* ---------------- 页面切换 ----------------
 * LVGL 只渲染当前活动屏幕（lv_scr_act），屏幕级对象不能用 HIDDEN 标志切换，
 * 必须用 lv_scr_load() 换屏（隐藏标志只对同一屏幕内的子容器有效） */
static void page_switch(lv_obj_t *show)
{
    lv_scr_load(show);
    BSP_UART_Printf("[UI] page -> %s\r\n",
                    (show == s_page_status) ? "status" :
                    (show == s_page_dtc)    ? "dtc"    : "control");
}

static void btn_to_ctrl_cb(lv_event_t *e)
{
    (void)e;
    page_switch(s_page_ctrl);
}

static void btn_to_status_cb(lv_event_t *e)
{
    (void)e;
    page_switch(s_page_status);
}

static void btn_to_dtc_cb(lv_event_t *e)
{
    (void)e;
    page_switch(s_page_dtc);
}

/* ---------------- 控制页按钮回调：只提交请求，不改权威状态 ---------------- */
static void door_cb(lv_event_t *e)
{
    lv_obj_t *btn = lv_event_get_target(e);
    int i;
    for (i = 0; i < 4; i++)
    {
        if (btn == s_btn_door[i])
        {
            uint8_t open = lv_obj_has_state(btn, LV_STATE_CHECKED) ? 1U : 0U;
            VehAck_t ack;
            uint16_t seq = Veh_Submit(VEH_REQ_DOOR, VEH_SRC_LCD,
                                      (uint8_t)i, open, &ack);
            (void)seq;
            /* 队列满时定时器会回显 ACK=QUEUE_FULL；此处只打印 */
            BSP_UART_Printf("[UI] door%u -> %s (req)\r\n", (unsigned)i,
                            open ? "OPEN" : "CLOSE");
            return;
        }
    }
}

static void turn_cb(lv_event_t *e)
{
    lv_obj_t *btn = lv_event_get_target(e);
    int i;
    for (i = 0; i < 2; i++)
    {
        if (btn == s_btn_turn[i])
        {
            uint8_t on = lv_obj_has_state(btn, LV_STATE_CHECKED) ? 1U : 0U;
            VehAck_t ack;
            uint16_t seq = Veh_Submit(VEH_REQ_TURN, VEH_SRC_LCD,
                                      (uint8_t)i, on, &ack);
            (void)seq;
            BSP_UART_Printf("[UI] turn%u -> %u (req)\r\n", (unsigned)i,
                            (unsigned)on);
            return;
        }
    }
}

static void hazard_cb(lv_event_t *e)
{
    lv_obj_t *btn = lv_event_get_target(e);
    uint8_t on = lv_obj_has_state(btn, LV_STATE_CHECKED) ? 1U : 0U;
    VehAck_t ack;
    uint16_t seq = Veh_Submit(VEH_REQ_HAZARD, VEH_SRC_LCD, 0U, on, &ack);
    (void)seq;
    BSP_UART_Printf("[UI] hazard -> %u (req)\r\n", (unsigned)on);
}

/* 清除 DTC：只提交请求（0xFF=全部），裁决在 bodyTask；
 * 活动/待确认故障由状态机拒绝（ack5），界面不本地伪造清除成功 */
static void dtc_clear_cb(lv_event_t *e)
{
    (void)e;
    VehAck_t ack;
    uint16_t seq = Veh_Submit(VEH_REQ_DTC_CLEAR, VEH_SRC_LCD,
                              (uint8_t)DTC_ID_ALL, 0U, &ack);
    (void)seq;
    BSP_UART_Printf("[UI] dtc clear ALL (req)\r\n");
}

/* ---------------- 权威状态回显（lv_timer，仅 uiTask 调用 LVGL API） ---------------- */
static const char *ACK_TEXT[] = {
    "-", "OK", "QFULL", "REJ:PARAM", "REJ:CONFLICT", "REJ:ACTIVE"
};

/* DTC 状态短字（ASCII，显示用） */
static const char *DTC_ST_TEXT[] = {
    "-", "PEND", "ACT", "PRCV", "RECOV", "CLR"
};
static const char *DTC_NAME[DTC_ID_NUM] = {
    "SIM", "CANCOM", "RXOVF", "FLASH", "OTA"
};

static void refresh_cb(lv_timer_t *t)
{
    (void)t;
    VehState_t st;
    int i;

    Veh_GetSnapshot(&st);

    /* 四门：权威状态写回按钮选中态与文字 */
    for (i = 0; i < 4; i++)
    {
        bool open = (st.door[i] != 0U);
        lv_label_set_text_fmt(s_lbl_door[i], "%s:%s", DOOR_NAME[i],
                              open ? "OPEN" : "CLOSE");
        if (open)
        {
            lv_obj_add_state(s_btn_door[i], LV_STATE_CHECKED);
        }
        else
        {
            lv_obj_clear_state(s_btn_door[i], LV_STATE_CHECKED);
        }
    }

    /* 转向灯 + 双闪：双闪活动时转向按钮禁用（L9 拒绝原因见 ACK 行） */
    for (i = 0; i < 2; i++)
    {
        bool on = (st.hazard != 0U) ? false : (st.turn[i] != 0U);
        lv_label_set_text_fmt(s_lbl_turn[i], "%s:%s",
                              (i == 0) ? "L" : "R", on ? "ON" : "OFF");
        if (on)
        {
            lv_obj_add_state(s_btn_turn[i], LV_STATE_CHECKED);
        }
        else
        {
            lv_obj_clear_state(s_btn_turn[i], LV_STATE_CHECKED);
        }
        lv_obj_clear_state(s_btn_turn[i], LV_STATE_DISABLED);
        if (st.hazard != 0U)
        {
            lv_obj_add_state(s_btn_turn[i], LV_STATE_DISABLED);
        }
    }

    if (st.hazard != 0U)
    {
        lv_obj_add_state(s_btn_hazard, LV_STATE_CHECKED);
        lv_label_set_text(s_lbl_hazard, "HAZ:ON");
    }
    else
    {
        lv_obj_clear_state(s_btn_hazard, LV_STATE_CHECKED);
        lv_label_set_text(s_lbl_hazard, "HAZ:OFF");
    }

    /* ACK 回显：最近一次请求的裁决结果 */
    if (st.last_ack_seq != 0U)
    {
        lv_label_set_text_fmt(s_lbl_ack, "ACK #%u %s (src%u)",
                              (unsigned)st.last_ack_seq,
                              ACK_TEXT[st.last_ack],
                              (unsigned)st.last_ack_src);
    }
    else
    {
        lv_label_set_text(s_lbl_ack, "ACK -");
    }

    /* 状态页故障注入显示 */
    lv_label_set_text(s_lbl_fault, (st.fault != 0U) ? "FAULT: ON" : "FAULT: OFF");

    /* DTC 页回显：每行 = 名称 状态 累计次数（权威数据来自 Dtc_GetInfo） */
    for (i = 0; i < (int)DTC_ID_NUM; i++)
    {
        DtcInfo_t info;
        Dtc_GetInfo((uint8_t)i, &info);
        lv_label_set_text_fmt(s_lbl_dtc[i], "D%u %s %s #%u",
                              (unsigned)i, DTC_NAME[i],
                              DTC_ST_TEXT[info.state],
                              (unsigned)info.occur_cnt);
    }

    /* DTC 页 ACK 回显：与控制页共用最近请求裁决结果 */
    if (st.last_ack_seq != 0U)
    {
        lv_label_set_text_fmt(s_lbl_dtc_ack, "ACK #%u %s (src%u)",
                              (unsigned)st.last_ack_seq,
                              ACK_TEXT[st.last_ack],
                              (unsigned)st.last_ack_src);
    }
    else
    {
        lv_label_set_text(s_lbl_dtc_ack, "ACK -");
    }
}

/* ---------------- 辅助：做一个按钮 ---------------- */
static lv_obj_t *make_btn(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                          lv_coord_t w, lv_coord_t h, lv_event_cb_t cb)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, w, h);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CHECKABLE);
    if (cb != NULL)
    {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_VALUE_CHANGED, NULL);
    }
    return btn;
}

/* ---------------- 状态页 ---------------- */
static void page_status_create(void)
{
    lv_obj_t *lbl;

    s_page_status = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_page_status, lv_color_hex(0x102030), 0);
    lv_obj_set_style_text_color(s_page_status, lv_color_hex(0xFFFFFF), 0);

    lbl = lv_label_create(s_page_status);
    lv_label_set_text(lbl, "=== BodyCtrl ECU ===");
    lv_obj_set_pos(lbl, 20, 16);

    lbl = lv_label_create(s_page_status);
    /* O11 2026-11-24：原为硬编码 "v0.3"，OTA 升级后 LCD 版本不变误导判断；
     * 改为动态取 CAN_PROTO_FW_MINOR（与 0x180 byte5 / DID 0xF100 同源） */
    lv_label_set_text_fmt(lbl, "FW  : v0.%u (DTC demo)", (unsigned)CAN_PROTO_FW_MINOR);
    lv_obj_set_pos(lbl, 20, 60);

    lbl = lv_label_create(s_page_status);
    lv_label_set_text(lbl, "DATA: SIM (local)");
    lv_obj_set_pos(lbl, 20, 90);

    lbl = lv_label_create(s_page_status);
    lv_label_set_text(lbl, "MODE: LOCAL");
    lv_obj_set_pos(lbl, 20, 120);

    /* 故障注入显示（KEY3/PE2 或后续 CAN 注入，权威状态来自状态机） */
    s_lbl_fault = lv_label_create(s_page_status);
    lv_label_set_text(s_lbl_fault, "FAULT: OFF");
    lv_obj_set_pos(s_lbl_fault, 20, 150);

    lbl = lv_label_create(s_page_status);
    lv_label_set_text(lbl, "KEY: SW1 door FL / SW2 haz / SW3 fault");
    lv_obj_set_pos(lbl, 20, 180);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(lbl, 200);

    lv_obj_t *btn = make_btn(s_page_status, 8, 250, 105, 50, btn_to_ctrl_cb);
    lbl = lv_label_create(btn);
    lv_label_set_text(lbl, "CONTROL");
    lv_obj_center(lbl);

    btn = make_btn(s_page_status, 125, 250, 105, 50, btn_to_dtc_cb);
    lbl = lv_label_create(btn);
    lv_label_set_text(lbl, "GO DTC");
    lv_obj_center(lbl);
}

/* ---------------- DTC 页 ---------------- */
static void page_dtc_create(void)
{
    int i;
    lv_coord_t y;
    lv_obj_t *lbl;

    s_page_dtc = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_page_dtc, lv_color_hex(0x102030), 0);
    lv_obj_set_style_text_color(s_page_dtc, lv_color_hex(0xFFFFFF), 0);

    lbl = lv_label_create(s_page_dtc);
    lv_label_set_text(lbl, "== DTC (0x181) ==");
    lv_obj_set_pos(lbl, 8, 12);

    for (i = 0; i < (int)DTC_ID_NUM; i++)
    {
        y = (lv_coord_t)(40 + i * 28);
        s_lbl_dtc[i] = lv_label_create(s_page_dtc);
        lv_label_set_text_fmt(s_lbl_dtc[i], "D%u %s - #0", (unsigned)i, DTC_NAME[i]);
        lv_obj_set_pos(s_lbl_dtc[i], 16, y);
    }

    s_lbl_dtc_ack = lv_label_create(s_page_dtc);
    lv_label_set_text(s_lbl_dtc_ack, "ACK -");
    lv_obj_set_pos(s_lbl_dtc_ack, 8, 188);

    /* 清除规则提示（ASCII） */
    lbl = lv_label_create(s_page_dtc);
    lv_label_set_text(lbl, "clr: reject while ACT/PEND");
    lv_obj_set_pos(lbl, 8, 208);

    lbl = lv_label_create(make_btn(s_page_dtc, 8, 234, 105, 44, dtc_clear_cb));
    lv_label_set_text(lbl, "CLR ALL");
    lv_obj_center(lbl);

    lbl = lv_label_create(make_btn(s_page_dtc, 125, 234, 105, 44, btn_to_status_cb));
    lv_label_set_text(lbl, "BACK");
    lv_obj_center(lbl);
}

/* ---------------- 控制页 ---------------- */
static void page_ctrl_create(void)
{
    int r, c, i;

    s_page_ctrl = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_page_ctrl, lv_color_hex(0x102030), 0);
    lv_obj_set_style_text_color(s_page_ctrl, lv_color_hex(0xFFFFFF), 0);

    lv_obj_t *lbl = lv_label_create(s_page_ctrl);
    lv_label_set_text(lbl, "== BODY CONTROL (SM) ==");
    lv_obj_set_pos(lbl, 8, 12);

    /* 四门 2x2 */
    for (r = 0; r < 2; r++)
    {
        for (c = 0; c < 2; c++)
        {
            i = r * 2 + c;
            s_btn_door[i] = make_btn(s_page_ctrl, (lv_coord_t)(16 + c * 110),
                                     (lv_coord_t)(44 + r * 62), 100, 54, door_cb);
            s_lbl_door[i] = lv_label_create(s_btn_door[i]);
            lv_label_set_text_fmt(s_lbl_door[i], "%s:CLOSE", DOOR_NAME[i]);
            lv_obj_center(s_lbl_door[i]);
        }
    }

    /* 转向灯 L/R + 双闪：一行三键 */
    for (i = 0; i < 2; i++)
    {
        s_btn_turn[i] = make_btn(s_page_ctrl, (lv_coord_t)(8 + i * 77),
                                 172, 70, 40, turn_cb);
        s_lbl_turn[i] = lv_label_create(s_btn_turn[i]);
        lv_label_set_text_fmt(s_lbl_turn[i], "%s:OFF", (i == 0) ? "L" : "R");
        lv_obj_center(s_lbl_turn[i]);
    }
    s_btn_hazard = make_btn(s_page_ctrl, 162, 172, 70, 40, hazard_cb);
    s_lbl_hazard = lv_label_create(s_btn_hazard);
    lv_label_set_text(s_lbl_hazard, "HAZ:OFF");
    lv_obj_center(s_lbl_hazard);

    /* ACK 回显行：最近请求的裁决结果 */
    s_lbl_ack = lv_label_create(s_page_ctrl);
    lv_label_set_text(s_lbl_ack, "ACK -");
    lv_obj_set_pos(s_lbl_ack, 8, 222);

    lv_obj_t *btn = make_btn(s_page_ctrl, 40, 262, 160, 44, btn_to_status_cb);
    lbl = lv_label_create(btn);
    lv_label_set_text(lbl, "BACK");
    lv_obj_center(lbl);
}

void UI_Main_Create(void)
{
    page_status_create();
    page_ctrl_create();
    page_dtc_create();
    lv_scr_load(s_page_status);   /* 默认显示状态页 */

    /* 权威状态回显定时器：在 uiTask 上下文运行，可安全调用 LVGL API */
    lv_timer_create(refresh_cb, 100U, NULL);
}
