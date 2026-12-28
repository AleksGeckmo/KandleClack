#include "app_config.h"

#ifdef CONFIG_BOARD_AC6323A_J6

#include "system/includes.h"
#include "app_power_manage.h"
#include "btcontroller_modules.h"
#include "user_cfg_id.h"
#include "device/key_driver.h"
#include "j6_cfw.h"

extern struct key_driver_para iokey_scan_para;

typedef char j6_cfg_v2_size_check[(sizeof(j6_cfg_v2_t) == 303) ? 1 : -1];

/* ========================================================================== */
/* External SDK hooks (verified against KandleClack v1.0.7 / fw-AC63_BT_SDK)  */
/* ========================================================================== */
extern int  ble_hid_data_send(u8 report_id, u8 *data, u16 len);
extern int  ble_hid_is_connected(void);
extern int  ble_hid_transfer_channel_send(u8 *packet, u16 size);
extern void hidkey_power_event_to_user(u8 event);
extern u8   j6_get_boot_wake_key(void);
extern void j6_clear_boot_wake_key(void);
extern void j6_ble_enter_config_mode(u8 enable);
extern u8   j6_ble_is_config_mode(void);
extern u8   j6_ble_is_bonded(void);
extern void j6_ble_set_ota_fast_mode(u8 enable);
extern void j6_ble_clear_bond(void);
extern void ble_module_enable(u8 en);
extern void ble_comm_set_config_name(const char *name, u8 name_type);
extern const char *bt_get_local_name(void);
extern void le_hogp_regiest_get_battery(u8 (*get_battery_cbk)(void));
extern u8   get_charge_online_flag(void);
extern u8   get_ldo5v_online_hw(void);

#if TCFG_PC_ENABLE
extern void usb_start(void);
extern void usb_stop(void);
extern void usb_hid_register_state_callback(void *callback);
extern void usb_hid_set_repport_map(const u8 *map, int size);
extern u32  hid_send_data(const void *p, u32 len);
extern void custom_hid_set_rx_hook(void *priv, void (*rx_hook)(void *priv, u8 *buf, u32 len));
extern u32  custom_hid_tx_data(const int usb_id, const u8 *buffer, u32 len);
#endif

extern int  norflash_erase(u32 cmd, u32 addr);
extern int  norflash_write(void *device, void *buf, u32 len, u32 offset);
extern int  norflash_origin_read(u8 *buf, u32 offset, u32 len);

#define J6_NORFLASH_ERASE_SECTOR_CMD   200

/* Status codes */
#define STATUS_OK           0x00
#define STATUS_ERR_LEN      0x01
#define STATUS_ERR_PARAM    0x02
#define STATUS_ERR_STATE    0x03
#define STATUS_ERR_VBAT     0x04
#define STATUS_ERR_FLASH    0x05
#define STATUS_ERR_CRC      0x06

/* HID Keyboard defaults */
#define HID_KEY_RIGHT   0x4F
#define HID_KEY_LEFT    0x50
#define HID_KEY_DOWN    0x51
#define HID_KEY_UP      0x52
#define HID_KEY_ENTER   0x28
#define HID_KEY_SPACE   0x2C

/* Complete 12-pin AC6323A QFN20 hardware mapping table */
static const u32 g_pin_hw[J6_PIN_COUNT] = {
    IO_PORTB_07, /*  0: K0 / Up        (Pin 16, HV) */
    IO_PORTA_07, /*  1: K1 / Down      (Pin 10, Std) */
    IO_PORTA_08, /*  2: K2 / Left      (Pin  9, Std) */
    IO_PORTA_00, /*  3: K3 / Right     (Pin 15, HV) */
    IO_PORTA_01, /*  4: K4 / Center    (Pin 14, Std, QDEC0_0) */
    IO_PORTA_02, /*  5: K5 / Btn 2     (Pin 13, Std, QDEC0_1) */
    IO_PORTA_09, /*  6: K6 / Side Pwr  (Pin  5, HV, 8s Reset) */
    IO_PORTB_05, /*  7: Blue LED       (Pin 18, HV) */
    IO_PORTB_06, /*  8: Red LED        (Pin 17, Std) */
    IO_PORT_DM,  /*  9: USB0DM / D-    (Pin 11, USB) */
    IO_PORT_DP,  /* 10: USB0DP / D+    (Pin 12, USB) */
    IO_PORTB_04, /* 11: PB4 (QFN leg)  (Pin 19, Std, QDEC2_0) */
};

/* ========================================================================== */
/* Runtime State                                                              */
/* ========================================================================== */
static j6_cfg_v2_t g_cfg;
static j6_cfg_v2_t g_stage_cfg; /* Chunked SET_CFG_V2 staging buffer */

static volatile u8 g_power_key_armed = 0;
static u8  g_active_layer = 0;
static u8  g_charging = 0;
static u8  g_charge_only_mode = 0;
static u8  g_bt_ready = 0;
static const u8 *g_usb_report_map = NULL;
static int g_usb_report_map_size = 0;
static volatile u8 g_usb_started = 0;
static volatile u8 g_usb_connected = 0;
static u16 g_usb_probe_timer = 0;
static u16 g_usb_conn_defer_timer = 0;
static u16 g_usb_disable_timer = 0;
static j6_input_tuning_t g_tuning;
static u8  g_usb_rx_q[8][64];
static u8  g_usb_rx_q_len[8];
static volatile u8 g_usb_rx_head = 0;
static volatile u8 g_usb_rx_tail = 0;
static volatile u8 g_usb_rx_notified = 0;
static u16 g_usb_rx_timer = 0;
static u8  g_proto_via_usb = 0;
static void j6_proto_handle(u8 *packet, u16 size, u8 via_usb);
static char g_dev_name[J6_DEV_NAME_MAX + 1] = {0};
static u8  g_dev_name_loaded = 0;
static u8  g_pending_wake_key = 0xFF;
static u8  g_last_boot_wake_key = 0xFF;
static u8  g_long_fired[J6_KEY_COUNT] = {0};
static u8  g_instant_down_mask = 0;
static j6_action_t g_instant_down_act[J6_KEY_COUNT];

/* Timers */
static u16 g_arm_timer = 0;
static u16 g_sleep_timer = 0;
static u16 g_charge_sleep_timer = 0;
static u16 g_cfg_mode_timer = 0;
static u16 g_wake_expire_timer = 0;
static u16 g_wake_send_timer = 0;
static u16 g_ota_apply_timer = 0;
static u16 g_manual_sleep_timer = 0;
static u16 g_combo_timer = 0;
static u16 g_qdec_timer = 0;
static u16 g_led_probe_timer = 0;

/* Side-power quick-click fallback tracker */
static u8  g_pwr_click_cnt = 0;
static u16 g_pwr_click_timer = 0;

/* Combo engine state (zero CPU when no combos are enabled) */
static u16 g_combo_ticks[J6_MAX_COMBOS];
static u8  g_combo_fired[J6_MAX_COMBOS];
static u8  g_combo_miss[J6_MAX_COMBOS];
static u16 g_combo_swallow_mask = 0;
static u8  g_sleep_wait_ticks = 0;

/* Generic Hold + Tap modifier state (J6_CFLAG_MOD_TAP slots in g_cfg.combos[]) */
static u16 g_pin_solo_ms[J6_PIN_COUNT];
static u8  g_mod_pin = 0xFF;
static u8  g_mod_used = 0;
static u16 g_mod_tap_down = 0;
static u16 g_mod_swallow_mask = 0;
static u8  g_mod_swallow_hold = 0;

/* Rotary encoder (Gray-code software quadrature decoder, zero CPU when off) */
static u8  g_qdec_last_state = 0;
static s8  g_qdec_accum = 0;
static const s8 g_qdec_lut[16] = {
    0, -1,  1,  0,
    1,  0,  0, -1,
   -1,  0,  0,  1,
    0,  1, -1,  0
};

/* Dual LED state */
static u8  g_blue_pin_idx = J6_PIN_LED_BLUE_PB5;
static u8  g_red_pin_idx  = J6_PIN_LED_RED_PB6;
static u16 g_led_timer = 0;
static u16 g_led_idle_timer = 0;
static u8  g_led_blinks_left = 0;
static u8  g_led_state = 0;
static u16 g_led_on_ms = 70;
static u16 g_led_off_ms = 80;
static u16 g_red_timer = 0;
static u8  g_red_blinks_left = 0;
static u8  g_red_state = 0;
static u16 g_red_on_ms = 120;
static u16 g_red_off_ms = 120;

/* OTA staging state */
static u8  g_ota_active = 0;
static u8  g_ota_verified = 0;
static u8  g_ota_busy = 0;
static u32 g_ota_total_len = 0;
static u32 g_ota_expected_crc = 0;
static u32 g_ota_next_off = 0;
static u32 g_ota_page_base = 0;
static u32 g_ota_page_fill = 0;
static u8  g_ota_flush_cmd = 0;
static u8  g_ota_flush_seq = 0;
static u16 g_ota_flush_timer = 0;
static u16 g_ota_verify_timer = 0;

/* Static buffers (keeps btstack ATT callback stack frame tiny) */
static u8  g_ota_page_buf[256];
static u8  g_verify_buf[256];
static u8  g_proto_rsp[60];

/* ========================================================================== */
/* Helpers & Checksums                                                        */
/* ========================================================================== */
static u16 j6_crc16(const u8 *data, u32 len)
{
    u16 crc = 0xFFFF;
    for (u32 i = 0; i < len; i++) {
        crc ^= ((u16)data[i]) << 8;
        for (u8 b = 0; b < 8; b++) {
            crc = (crc & 0x8000) ? ((crc << 1) ^ 0x1021) : (crc << 1);
        }
    }
    return crc;
}

static u32 j6_crc32_update(u32 crc, const u8 *data, u32 len)
{
    for (u32 i = 0; i < len; i++) {
        crc ^= data[i];
        for (u8 b = 0; b < 8; b++) {
            crc = (crc & 1) ? ((crc >> 1) ^ 0xEDB88320UL) : (crc >> 1);
        }
    }
    return crc;
}

static u16 rd_u16(const u8 *p) { return (u16)p[0] | ((u16)p[1] << 8); }
static u32 rd_u32(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }
static void wr_u16(u8 *p, u16 v) { p[0] = (u8)(v & 0xFF); p[1] = (u8)((v >> 8) & 0xFF); }
static void wr_u32(u8 *p, u32 v) { p[0] = (u8)(v & 0xFF); p[1] = (u8)((v >> 8) & 0xFF); p[2] = (u8)((v >> 16) & 0xFF); p[3] = (u8)((v >> 24) & 0xFF); }

static j6_action_t j6_act_key(u8 code, u8 mod)      { j6_action_t a = { J6_ACT_KEY, mod, code }; return a; }
static j6_action_t j6_act_cons(u16 usage)           { j6_action_t a = { J6_ACT_CONSUMER, (u8)(usage >> 8), (u8)(usage & 0xFF) }; return a; }
static j6_action_t j6_act_sys(u8 sys_code)          { j6_action_t a = { J6_ACT_SYS, 0, sys_code }; return a; }

/* ========================================================================== */
/* Low-power LED control (Hi-Z when off = 0 uA idle)                          */
/* ========================================================================== */
static void j6_led_drive_idx(u8 pin_idx, u8 on)
{
    if (pin_idx >= J6_PIN_COUNT) {
        return;
    }
    u32 hw = g_pin_hw[pin_idx];
    gpio_set_pull_up(hw, 0);
    gpio_set_pull_down(hw, 0);
    if (on) {
        gpio_set_hd0(hw, (g_cfg.pwr.led_flags & J6_LFLAG_HIGH_DRIVE) ? 1 : 0);
        gpio_direction_output(hw, 1);
    } else {
        gpio_set_hd0(hw, 0);
        gpio_set_direction(hw, 1);
        gpio_set_die(hw, 0);
        gpio_set_dieh(hw, 0);
    }
}

static void j6_led_drive(u8 on)     { g_led_state = on ? 1 : 0; j6_led_drive_idx(g_blue_pin_idx, g_led_state); }
static void j6_red_led_drive(u8 on) { g_red_state = on ? 1 : 0; j6_led_drive_idx(g_red_pin_idx,  g_red_state); }

static void j6_led_step_cb(void *priv)
{
    g_led_timer = 0;
    if (g_led_state) {
        j6_led_drive(0);
        if (g_led_blinks_left > 0) {
            g_led_timer = sys_timeout_add(NULL, j6_led_step_cb, g_led_off_ms);
        }
    } else if (g_led_blinks_left > 0) {
        g_led_blinks_left--;
        j6_led_drive(1);
        g_led_timer = sys_timeout_add(NULL, j6_led_step_cb, g_led_on_ms);
    }
}

static void j6_led_blink(u8 count, u16 on_ms, u16 off_ms, u8 lflag_mask)
{
    if (count == 0 || (lflag_mask && !(g_cfg.pwr.led_flags & lflag_mask))) {
        return;
    }
    if (g_led_timer) {
        sys_timeout_del(g_led_timer);
        g_led_timer = 0;
    }
    g_led_on_ms = on_ms;
    g_led_off_ms = off_ms;
    g_led_blinks_left = count - 1;
    j6_led_drive(1);
    g_led_timer = sys_timeout_add(NULL, j6_led_step_cb, g_led_on_ms);
}

static void j6_led_stop_periodic(void)
{
    if (g_led_idle_timer) {
        sys_timer_del(g_led_idle_timer);
        g_led_idle_timer = 0;
    }
}

static void j6_led_sync_layer(void)
{
    if (!(g_cfg.pwr.global_flags & J6_GFLAG_LAYER_LEDS)) {
        return;
    }
    if (!g_usb_connected || j6_ble_is_config_mode() || g_ota_active) {
        return;
    }
    j6_led_stop_periodic();
    if (g_led_timer) { sys_timeout_del(g_led_timer); g_led_timer = 0; }
    if (g_red_timer) { sys_timeout_del(g_red_timer); g_red_timer = 0; }
    j6_led_drive(g_active_layer == 0 ? 1 : 0);
    j6_red_led_drive(g_active_layer == 1 ? 1 : 0);
}

static void j6_red_led_step_cb(void *priv)
{
    g_red_timer = 0;
    if (g_charging && (g_cfg.pwr.led_flags & J6_LFLAG_CHARGE)) {
        j6_red_led_drive(1);
        return;
    }
    if (g_red_state) {
        j6_red_led_drive(0);
        if (g_red_blinks_left > 0) {
            g_red_timer = sys_timeout_add(NULL, j6_red_led_step_cb, g_red_off_ms);
        }
    } else if (g_red_blinks_left > 0) {
        g_red_blinks_left--;
        j6_red_led_drive(1);
        g_red_timer = sys_timeout_add(NULL, j6_red_led_step_cb, g_red_on_ms);
    }
}

static void j6_red_led_blink(u8 count, u16 on_ms, u16 off_ms, u8 lflag_mask)
{
    if (count == 0 || g_charging || (lflag_mask && !(g_cfg.pwr.led_flags & lflag_mask))) {
        return;
    }
    if (g_red_timer) {
        sys_timeout_del(g_red_timer);
        g_red_timer = 0;
    }
    g_red_on_ms = on_ms;
    g_red_off_ms = off_ms;
    g_red_blinks_left = count - 1;
    j6_red_led_drive(1);
    g_red_timer = sys_timeout_add(NULL, j6_red_led_step_cb, g_red_on_ms);
}

static void j6_led_periodic_cb(void *priv)
{
    if (g_ota_active || g_charge_only_mode || (g_usb_connected && !j6_ble_is_config_mode())) {
        j6_led_stop_periodic();
        return;
    }
    if (j6_ble_is_config_mode()) {
        j6_led_blink(2, 70, 100, J6_LFLAG_CFG_MODE);
    } else if (!ble_hid_is_connected()) {
        j6_led_blink(1, 70, 80, J6_LFLAG_SEARCH);
    } else {
        j6_led_stop_periodic();
    }
}

static void j6_led_update_mode(void)
{
    j6_led_stop_periodic();
    if (g_charge_only_mode) {
        j6_led_drive(0);
        return;
    }
    if (g_usb_connected && !j6_ble_is_config_mode()) {
        if (g_cfg.pwr.global_flags & J6_GFLAG_LAYER_LEDS) {
            j6_led_sync_layer();
        } else {
            j6_led_drive(0);
            j6_red_led_drive((g_charging && (g_cfg.pwr.led_flags & J6_LFLAG_CHARGE)) ? 1 : 0);
        }
        return;
    }
    if (j6_ble_is_config_mode() && (g_cfg.pwr.led_flags & J6_LFLAG_CFG_MODE)) {
        u16 p = g_cfg.pwr.led_cfg_ms ? g_cfg.pwr.led_cfg_ms : 2500;
        g_led_idle_timer = sys_timer_add(NULL, j6_led_periodic_cb, p);
    } else if (!ble_hid_is_connected() && (g_cfg.pwr.led_flags & J6_LFLAG_SEARCH)) {
        u16 p = g_cfg.pwr.led_search_ms ? g_cfg.pwr.led_search_ms : 2000;
        g_led_idle_timer = sys_timer_add(NULL, j6_led_periodic_cb, p);
    }
}

static void j6_led_probe_off_cb(void *priv)
{
    g_led_probe_timer = 0;
    j6_led_drive(0);
    j6_red_led_drive(0);
}

static void j6_led_probe_pin(u8 pin_idx, u8 level)
{
    if (g_led_timer)       { sys_timeout_del(g_led_timer); g_led_timer = 0; }
    if (g_led_probe_timer) { sys_timeout_del(g_led_probe_timer); g_led_probe_timer = 0; }
    j6_led_drive(0);
    j6_red_led_drive(0);
    if (pin_idx < J6_PIN_COUNT) {
        u32 hw = g_pin_hw[pin_idx];
        gpio_set_hd0(hw, 1);
        gpio_direction_output(hw, level ? 1 : 0);
    }
    g_led_probe_timer = sys_timeout_add(NULL, j6_led_probe_off_cb, 300);
}

/* ========================================================================== */
/* Default Low-Power Config & Live Hardware Application                       */
/* ========================================================================== */
static void j6_cfg_set_defaults(j6_cfg_v2_t *c)
{
    memset(c, 0, sizeof(*c));
    c->magic   = J6_CFG_V2_MAGIC;
    c->version = J6_CFG_V2_VERSION;

    /* 12-GPIO defaults: exact KandleClack v1.0.7 ultra-low-power layout */
    for (u8 i = 0; i < J6_KEY_COUNT; i++) {
        c->pins[i].mode  = J6_MODE_BTN_ACTIVE_LOW;
        c->pins[i].pull  = J6_PULL_UP;
        c->pins[i].flags = J6_PFLAG_WAKE_EN;
    }
    c->pins[J6_PIN_LED_BLUE_PB5].mode  = J6_MODE_LED_STATUS;
    c->pins[J6_PIN_LED_BLUE_PB5].flags = J6_PFLAG_HIGH_DRIVE;
    c->pins[J6_PIN_LED_RED_PB6].mode   = J6_MODE_LED_CHARGE;
    c->pins[J6_PIN_LED_RED_PB6].flags  = J6_PFLAG_HIGH_DRIVE;
    /* Unused pads stay Hi-Z (0 uA leakage) */
    c->pins[J6_PIN_USB_DM].mode = J6_MODE_HI_Z;
    c->pins[J6_PIN_USB_DP].mode = J6_MODE_HI_Z;
    c->pins[J6_PIN_PB4].mode    = J6_MODE_HI_Z;

    /* Layer 0 default keymap (USB-C UP verified on hardware) */
    c->keys[0][0].short_act  = j6_act_key(HID_KEY_DOWN, 0);   /* K0: Down */
    c->keys[0][1].short_act  = j6_act_key(HID_KEY_UP, 0);     /* K1: Up */
    c->keys[0][2].short_act  = j6_act_key(HID_KEY_RIGHT, 0);  /* K2: Right */
    c->keys[0][3].short_act  = j6_act_key(HID_KEY_LEFT, 0);   /* K3: Left */
    c->keys[0][4].short_act  = j6_act_key(HID_KEY_ENTER, 0);  /* K4: Center */
    c->keys[0][5].triple_act = j6_act_sys(J6_SYS_CFG_MODE);   /* K5: Power / Btn 1 */
    c->keys[0][6].short_act  = j6_act_key(HID_KEY_SPACE, 0);  /* K6: Btn 2 */
    c->keys[0][6].triple_act = j6_act_sys(J6_SYS_CFG_MODE);   /* K6: 3x fallback (wired PA9 case) */

    /* Layer 1 starter media bindings (Windows audio puck ready) */
    c->keys[1][0].short_act  = j6_act_cons(0x00EA); /* K0: Volume Down */
    c->keys[1][1].short_act  = j6_act_cons(0x00E9); /* K1: Volume Up */
    c->keys[1][2].short_act  = j6_act_key(0x3A, 0); /* K2: F1 */
    c->keys[1][3].short_act  = j6_act_key(0x3B, 0); /* K3: F2 */
    c->keys[1][4].short_act  = j6_act_cons(0x00CD); /* K4: Play / Pause */
    c->keys[1][5].triple_act = j6_act_sys(J6_SYS_CFG_MODE); /* K5: Power */
    c->keys[1][6].short_act  = j6_act_cons(0x00E2); /* K6: Mute */
    c->keys[1][6].triple_act = j6_act_sys(J6_SYS_CFG_MODE);

    /* Combo slot 0: Left (K3/PA0) + Right (K2/PA8) hold 1.5 s -> Deep Sleep */
    c->combos[0].pin_mask = (u16)(BIT(J6_PIN_K2_PA8) | BIT(J6_PIN_K3_PA0));
    c->combos[0].hold_ms  = 1500;
    c->combos[0].flags    = J6_CFLAG_ENABLE | J6_CFLAG_SWALLOW_SINGLE | J6_CFLAG_REQUIRE_ARMED;
    c->combos[0].act      = j6_act_sys(J6_SYS_SLEEP);

    /* Combo slot 1: Power / Btn 1 (K5/PA2) hold 1.5 s -> Deep Sleep (raw-GPIO, bounce-tolerant) */
    c->combos[1].pin_mask = (u16)BIT(J6_PIN_K5_PA2);
    c->combos[1].hold_ms  = 1500;
    c->combos[1].flags    = J6_CFLAG_ENABLE | J6_CFLAG_SWALLOW_SINGLE | J6_CFLAG_REQUIRE_ARMED;
    c->combos[1].act      = j6_act_sys(J6_SYS_SLEEP);

    /* Combo slot 2: Hold Left (K3/PA0) >=250 ms + Tap Right (K2/PA8) -> F1 (Brightness Up) */
    c->combos[2].pin_mask = (u16)(J6_PIN_K3_PA0 | (J6_PIN_K2_PA8 << 8));
    c->combos[2].hold_ms  = 250;
    c->combos[2].flags    = J6_CFLAG_ENABLE | J6_CFLAG_SWALLOW_SINGLE | J6_CFLAG_MOD_TAP;
    c->combos[2].act      = j6_act_key(0x3A, 0); /* F1 */

    /* Combo slot 3: Hold Right (K2/PA8) >=250 ms + Tap Left (K3/PA0) -> F2 (Brightness Down) */
    c->combos[3].pin_mask = (u16)(J6_PIN_K2_PA8 | (J6_PIN_K3_PA0 << 8));
    c->combos[3].hold_ms  = 250;
    c->combos[3].flags    = J6_CFLAG_ENABLE | J6_CFLAG_SWALLOW_SINGLE | J6_CFLAG_MOD_TAP;
    c->combos[3].act      = j6_act_key(0x3B, 0); /* F2 */

    /* Rotary encoder defaults (disabled until toggled ON -> 0 timer overhead) */
    c->qdec.enable           = 0;
    c->qdec.pin_a            = J6_PIN_K4_PA1;
    c->qdec.pin_b            = J6_PIN_K5_PA2;
    c->qdec.steps_per_detent = 4;
    c->qdec.invert_dir       = 0;
    c->qdec.cw_act           = j6_act_cons(0x00E9); /* Volume Up */
    c->qdec.ccw_act          = j6_act_cons(0x00EA); /* Volume Down */

    /* Power-efficient defaults */
    c->pwr.idle_sleep_sec       = 900;  /* 15 min connected idle */
    c->pwr.disconn_sleep_sec    = 120;  /* 2 min disconnected */
    c->pwr.cfg_mode_timeout_sec = 180;  /* 3 min PC config mode */
    c->pwr.low_bat_mv           = 3500;
    c->pwr.led_search_ms        = 2000;
    c->pwr.led_cfg_ms           = 2500;
    c->pwr.combo_poll_ms        = 50;
    c->pwr.wake_and_send        = 1;
    c->pwr.tx_power             = 3;
    c->pwr.led_flags            = 0xFF; /* All LED hints enabled */
    c->pwr.global_flags         = J6_GFLAG_USB_PROTECT;

    c->crc16 = j6_crc16((const u8 *)c, sizeof(*c) - 2);
}

static void j6_apply_gpio_matrix(void)
{
    g_blue_pin_idx = J6_PIN_LED_BLUE_PB5;
    g_red_pin_idx  = J6_PIN_LED_RED_PB6;

    for (u8 i = 0; i < J6_PIN_COUNT; i++) {
        /* Never disturb USB0DM/USB0DP while USB recovery protection is set or USB HID is active */
        if (i == J6_PIN_USB_DM || i == J6_PIN_USB_DP) {
            if (g_usb_started || (g_cfg.pwr.global_flags & J6_GFLAG_USB_PROTECT)) {
                continue;
            }
            usb_iomode(1);
        }
        const j6_gpio_cfg_t *p = &g_cfg.pins[i];
        u32 hw = g_pin_hw[i];

        if (p->mode == J6_MODE_LED_STATUS) {
            g_blue_pin_idx = i;
            j6_led_drive_idx(i, 0);
        } else if (p->mode == J6_MODE_LED_CHARGE) {
            g_red_pin_idx = i;
            j6_led_drive_idx(i, g_charging ? 1 : 0);
        } else if (p->mode == J6_MODE_OUT_LOW || p->mode == J6_MODE_OUT_HIGH) {
            gpio_set_pull_up(hw, 0);
            gpio_set_pull_down(hw, 0);
            gpio_set_hd0(hw, (p->flags & J6_PFLAG_HIGH_DRIVE) ? 1 : 0);
            gpio_direction_output(hw, (p->mode == J6_MODE_OUT_HIGH) ? 1 : 0);
        } else if (p->mode == J6_MODE_BTN_ACTIVE_LOW || p->mode == J6_MODE_BTN_ACTIVE_HIGH ||
                   p->mode == J6_MODE_QDEC_A || p->mode == J6_MODE_QDEC_B) {
            gpio_set_direction(hw, 1);
            gpio_set_die(hw, 1);
            gpio_set_pull_up(hw,   p->pull == J6_PULL_UP   ? 1 : 0);
            gpio_set_pull_down(hw, p->pull == J6_PULL_DOWN ? 1 : 0);
        } else {
            /* J6_MODE_HI_Z / unused: 0 uA leakage */
            gpio_set_pull_up(hw, 0);
            gpio_set_pull_down(hw, 0);
            gpio_set_direction(hw, 1);
            gpio_set_die(hw, 0);
            gpio_set_dieh(hw, 0);
        }
    }
}

static void j6_cfg_apply_tx_power(void)
{
    u8 p = g_cfg.pwr.tx_power;
    if (p > 10) {
        p = 10;
    }
    bt_max_pwr_set(p, p, p, p);
}

static void j6_name_load(void)
{
    if (g_dev_name_loaded) {
        return;
    }
    char buf[J6_DEV_NAME_MAX + 1];
    memset(buf, 0, sizeof(buf));
    int ret = syscfg_read(CFG_J6_CFW_NAME, (u8 *)buf, J6_DEV_NAME_MAX);
    u8 valid = 0;
    if (ret > 0 && ret <= J6_DEV_NAME_MAX) {
        u8 len = 0;
        valid = 1;
        while (len < ret && buf[len] != '\0') {
            u8 ch = (u8)buf[len];
            if (ch < 0x20 || ch > 0x7E) {
                valid = 0;
                break;
            }
            len++;
        }
        if (len == 0) {
            valid = 0;
        } else {
            buf[len] = '\0';
        }
    }
    if (valid) {
        memcpy(g_dev_name, buf, sizeof(g_dev_name));
    } else {
        const char *def = bt_get_local_name();
        if (!def || def[0] == '\0') {
            def = "KandleClack";
        }
        u8 dlen = (u8)strlen(def);
        if (dlen > J6_DEV_NAME_MAX) {
            dlen = J6_DEV_NAME_MAX;
        }
        memcpy(g_dev_name, def, dlen);
        g_dev_name[dlen] = '\0';
    }
    g_dev_name_loaded = 1;
}

const char *j6_get_device_name(void)
{
    j6_name_load();
    return g_dev_name;
}

static void j6_cfg_load(void)
{
    int ret = syscfg_read(CFG_J6_CFW_CONFIG, (u8 *)&g_stage_cfg, sizeof(g_stage_cfg));
    if (ret == sizeof(g_stage_cfg) &&
        g_stage_cfg.magic == J6_CFG_V2_MAGIC &&
        g_stage_cfg.version == J6_CFG_V2_VERSION &&
        g_stage_cfg.crc16 == j6_crc16((const u8 *)&g_stage_cfg, sizeof(g_stage_cfg) - 2)) {
        memcpy(&g_cfg, &g_stage_cfg, sizeof(g_cfg));
    } else {
        j6_cfg_set_defaults(&g_cfg);
        syscfg_write(CFG_J6_CFW_CONFIG, (u8 *)&g_cfg, sizeof(g_cfg));
    }
}

static void j6_cfg_save(void)
{
    g_cfg.magic   = J6_CFG_V2_MAGIC;
    g_cfg.version = J6_CFG_V2_VERSION;
    g_cfg.crc16   = j6_crc16((const u8 *)&g_cfg, sizeof(g_cfg) - 2);
    syscfg_write(CFG_J6_CFW_CONFIG, (u8 *)&g_cfg, sizeof(g_cfg));
}

static u16 j6_read_pin_mask(void)
{
    u16 mask = 0;
    for (u8 i = 0; i < J6_PIN_COUNT; i++) {
        u8 mode = g_cfg.pins[i].mode;
        if (mode == J6_MODE_HI_Z) {
            continue;
        }
        int val = gpio_read(g_pin_hw[i]);
        u8 active = (mode == J6_MODE_BTN_ACTIVE_LOW) ? (val == 0) : (val != 0);
        if (g_cfg.pins[i].flags & J6_PFLAG_INVERT) {
            active = !active;
        }
        if (active) {
            mask |= (u16)BIT(i);
        }
    }
    return mask;
}

/* ========================================================================== */
/* Sleep, Config Mode & Action Execution                                      */
/* ========================================================================== */
static void j6_sleep_timer_cb(void *priv)
{
    g_sleep_timer = 0;
    if (j6_ble_is_config_mode() || g_ota_active || g_charge_only_mode || g_usb_connected) {
        return;
    }
    if (get_charge_online_flag() || get_ldo5v_online_hw()) {
        /* Never call softoff while USB-C 5V is present — enter quiet charge-only mode */
        g_charge_only_mode = 1;
        if (g_bt_ready) {
            ble_module_enable(0);
        }
        j6_led_stop_periodic();
        j6_led_drive(0);
        return;
    }
    hidkey_power_event_to_user(POWER_EVENT_POWER_SOFTOFF);
}

static void j6_sleep_timer_restart(void)
{
    if (g_sleep_timer) {
        sys_timeout_del(g_sleep_timer);
        g_sleep_timer = 0;
    }
    if (j6_ble_is_config_mode() || g_ota_active || g_charge_only_mode || g_usb_connected) {
        return;
    }
    u32 sec = ble_hid_is_connected() ? g_cfg.pwr.idle_sleep_sec : g_cfg.pwr.disconn_sleep_sec;
    if (sec > 0) {
        g_sleep_timer = sys_timeout_add(NULL, j6_sleep_timer_cb, sec * 1000UL);
    }
}

static void j6_manual_sleep_cb(void *priv)
{
    g_manual_sleep_timer = 0;
    u16 held = j6_read_pin_mask() & 0x007FU; /* buttons K0..K6 */
    if (held != 0 && g_sleep_wait_ticks < 100) {
        g_sleep_wait_ticks++;
        g_manual_sleep_timer = sys_timeout_add(NULL, j6_manual_sleep_cb, 50);
        return;
    }
    if (g_sleep_wait_ticks != 0xFF) {
        /* 100 ms settle after all buttons are released so bounce cannot wake chip back up */
        g_sleep_wait_ticks = 0xFF;
        g_manual_sleep_timer = sys_timeout_add(NULL, j6_manual_sleep_cb, 100);
        return;
    }
    g_sleep_wait_ticks = 0;
    hidkey_power_event_to_user(POWER_EVENT_POWER_SOFTOFF);
}

static void j6_trigger_manual_sleep(void)
{
    if (!g_manual_sleep_timer) {
        g_sleep_wait_ticks = 0;
        j6_led_stop_periodic();
        j6_led_blink(1, 450, 50, J6_LFLAG_SLEEP);
        g_manual_sleep_timer = sys_timeout_add(NULL, j6_manual_sleep_cb, 500);
    }
}

static void j6_cfg_mode_timeout_cb(void *priv)
{
    g_cfg_mode_timer = 0;
    if (g_ota_active) {
        g_cfg_mode_timer = sys_timeout_add(NULL, j6_cfg_mode_timeout_cb, 60 * 1000UL);
        return;
    }
    j6_ble_enter_config_mode(0);
    j6_sleep_timer_restart();
    j6_led_update_mode();
}

static void j6_enter_cfg_mode_timed(void)
{
    if (g_cfg_mode_timer) {
        sys_timeout_del(g_cfg_mode_timer);
    }
    g_pending_wake_key = 0xFF;
    j6_ble_enter_config_mode(1);
    if (g_sleep_timer) {
        sys_timeout_del(g_sleep_timer);
        g_sleep_timer = 0;
    }
    u32 ms = (u32)(g_cfg.pwr.cfg_mode_timeout_sec ? g_cfg.pwr.cfg_mode_timeout_sec : 180) * 1000UL;
    g_cfg_mode_timer = sys_timeout_add(NULL, j6_cfg_mode_timeout_cb, ms);
    j6_led_blink(3, 70, 80, J6_LFLAG_CFG_MODE);
    j6_led_update_mode();
}

static void j6_exit_cfg_mode(void)
{
    if (g_cfg_mode_timer) {
        sys_timeout_del(g_cfg_mode_timer);
        g_cfg_mode_timer = 0;
    }
    g_ota_active = 0;
    g_ota_verified = 0;
    g_ota_busy = 0;
    j6_ble_set_ota_fast_mode(0);
    j6_ble_enter_config_mode(0);
    j6_sleep_timer_restart();
    j6_led_update_mode();
}

static void j6_hid_send_down(j6_action_t act)
{
#if TCFG_PC_ENABLE
    if (g_usb_connected && !j6_ble_is_config_mode()) {
        if (act.type == J6_ACT_KEY) {
            u8 press[9] = {1, act.mod, 0, act.code, 0, 0, 0, 0, 0};
            hid_send_data(press, sizeof(press));
        } else if (act.type == J6_ACT_CONSUMER) {
            u8 press[3] = {2, act.code, act.mod};
            hid_send_data(press, sizeof(press));
        }
        return;
    }
#endif
    if (!ble_hid_is_connected() || j6_ble_is_config_mode()) {
        return;
    }
    if (act.type == J6_ACT_KEY) {
        u8 press[8] = {act.mod, 0, act.code, 0, 0, 0, 0, 0};
        ble_hid_data_send(1, press, sizeof(press));
    } else if (act.type == J6_ACT_CONSUMER) {
        u8 press[2] = {act.code, act.mod};
        ble_hid_data_send(2, press, sizeof(press));
    }
}

static void j6_hid_send_up(j6_action_t act)
{
#if TCFG_PC_ENABLE
    if (g_usb_connected && !j6_ble_is_config_mode()) {
        if (act.type == J6_ACT_KEY) {
            u8 release[9] = {1, 0, 0, 0, 0, 0, 0, 0, 0};
            hid_send_data(release, sizeof(release));
        } else if (act.type == J6_ACT_CONSUMER) {
            u8 release[3] = {2, 0, 0};
            hid_send_data(release, sizeof(release));
        }
        return;
    }
#endif
    if (!ble_hid_is_connected() || j6_ble_is_config_mode()) {
        return;
    }
    if (act.type == J6_ACT_KEY) {
        u8 release[8] = {0};
        ble_hid_data_send(1, release, sizeof(release));
    } else if (act.type == J6_ACT_CONSUMER) {
        u8 release[2] = {0, 0};
        ble_hid_data_send(2, release, sizeof(release));
    }
}

static void j6_tuning_set_defaults(j6_input_tuning_t *t)
{
    t->debounce_ms    = 10;
    t->reserved       = 0;
    t->multiclick_ms  = 200;
    t->long_press_ms  = 750;
    t->hold_repeat_ms = 150;
}

static void j6_tuning_clamp(j6_input_tuning_t *t)
{
    if (t->debounce_ms < 5)       t->debounce_ms = 5;
    if (t->debounce_ms > 60)      t->debounce_ms = 60;
    t->reserved = 0;
    if (t->multiclick_ms < 100)   t->multiclick_ms = 100;
    if (t->multiclick_ms > 600)   t->multiclick_ms = 600;
    if (t->long_press_ms < 300)   t->long_press_ms = 300;
    if (t->long_press_ms > 1200)  t->long_press_ms = 1200;
    if (t->hold_repeat_ms < 50)   t->hold_repeat_ms = 50;
    if (t->hold_repeat_ms > 1000) t->hold_repeat_ms = 1000;
}

static void j6_tuning_apply(void)
{
    u8 filt = (u8)((g_tuning.debounce_ms + 2) / 5);
    if (filt < 1) filt = 1;
    u16 mc = (u16)((g_tuning.multiclick_ms + 2) / 5);
    if (mc < 10) mc = 10;
    u16 lt = (u16)((g_tuning.long_press_ms + 2) / 5);
    if (lt < 20) lt = 20;
    u16 ht = (u16)((g_tuning.hold_repeat_ms + 2) / 5);
    if (ht < 5) ht = 5;

    if (lt > 240) lt = 240;
    if (lt + ht > 255) ht = 255 - lt;

    *(u8 *)&iokey_scan_para.filter_time      = filt;
    *(u8 *)&iokey_scan_para.click_delay_time = (u8)(mc > 255 ? 255 : mc);
    *(u8 *)&iokey_scan_para.long_time        = (u8)lt;
    *(u8 *)&iokey_scan_para.hold_time        = (u8)(lt + ht);
}

static void j6_tuning_load(void)
{
    j6_input_tuning_t tmp;
    int r = syscfg_read(CFG_J6_CFW_TUNING, (u8 *)&tmp, sizeof(tmp));
    if (r == (int)sizeof(tmp) && tmp.debounce_ms >= 5 && tmp.debounce_ms <= 60) {
        g_tuning = tmp;
        j6_tuning_clamp(&g_tuning);
    } else {
        j6_tuning_set_defaults(&g_tuning);
    }
    j6_tuning_apply();
}

u8 j6_key_wants_multiclick(u8 key_idx)
{
    if (key_idx >= J6_KEY_COUNT) {
        return 0;
    }
    if (g_cfg.pwr.global_flags & J6_GFLAG_NO_FAST_CLICK) {
        return 1;
    }
    const j6_key_entry_t *e = &g_cfg.keys[g_active_layer][key_idx];
    return (e->double_act.type != J6_ACT_NONE || e->triple_act.type != J6_ACT_NONE) ? 1 : 0;
}

u8 j6_key_is_instant(u8 key_idx)
{
    if (key_idx >= J6_KEY_COUNT) {
        return 0;
    }
    if (g_cfg.pwr.global_flags & J6_GFLAG_NO_INSTANT_KEY) {
        return 0;
    }
    if (g_charge_only_mode || g_ota_active) {
        return 0;
    }
    if (key_idx == J6_PIN_K5_PA2 && !g_power_key_armed) {
        return 0;
    }
    u8 pmode = g_cfg.pins[key_idx].mode;
    if (pmode != J6_MODE_BTN_ACTIVE_LOW && pmode != J6_MODE_BTN_ACTIVE_HIGH) {
        return 0;
    }
    const j6_key_entry_t *e = &g_cfg.keys[g_active_layer][key_idx];
    if (e->short_act.type != J6_ACT_KEY && e->short_act.type != J6_ACT_CONSUMER) {
        return 0;
    }
    if (e->long_act.type != J6_ACT_NONE || e->double_act.type != J6_ACT_NONE || e->triple_act.type != J6_ACT_NONE) {
        return 0;
    }
    u16 bit = (u16)BIT(key_idx);
    for (u8 i = 0; i < J6_MAX_COMBOS; i++) {
        const j6_combo_t *cb = &g_cfg.combos[i];
        if (!(cb->flags & J6_CFLAG_ENABLE)) {
            continue;
        }
        if (cb->flags & J6_CFLAG_MOD_TAP) {
            u8 p_hold = (u8)(cb->pin_mask & 0xFF);
            u8 p_tap  = (u8)((cb->pin_mask >> 8) & 0xFF);
            if (p_hold == key_idx || p_tap == key_idx) {
                return 0;
            }
        } else if ((cb->pin_mask & bit) && (cb->flags & J6_CFLAG_SWALLOW_SINGLE)) {
            return 0;
        }
    }
    return 1;
}

u8 j6_key_is_instant_held(u8 key_idx)
{
    return (key_idx < J6_KEY_COUNT && (g_instant_down_mask & BIT(key_idx))) ? 1 : 0;
}

static void j6_exec_action(j6_action_t act)
{
    if (act.type == J6_ACT_NONE) {
        return;
    }
    if (act.type == J6_ACT_SYS) {
        switch (act.code) {
        case J6_SYS_SLEEP:
            j6_trigger_manual_sleep();
            break;
        case J6_SYS_REBOOT:
            cpu_reset();
            break;
        case J6_SYS_CFG_MODE:
            if (j6_ble_is_config_mode()) {
                j6_exit_cfg_mode();
            } else {
                j6_enter_cfg_mode_timed();
            }
            break;
        case J6_SYS_CLEAR_BOND:
            j6_ble_clear_bond();
            j6_led_update_mode();
            break;
        case J6_SYS_LED_FLASH:
            j6_led_blink(2, 60, 60, 0);
            break;
        case J6_SYS_BATT_BLINK: {
            u8 pct = get_vbat_percent();
            if (pct > 66)      j6_led_blink(3, 90, 90, 0);
            else if (pct > 33) j6_led_blink(2, 90, 90, 0);
            else               j6_red_led_blink(2, 120, 120, 0);
            break;
        }
        case J6_SYS_TOGGLE_LAYER:
            g_active_layer = g_active_layer ? 0 : 1;
            if (g_cfg.pwr.global_flags & J6_GFLAG_LAYER_LEDS) {
                if (g_usb_connected && !j6_ble_is_config_mode()) {
                    j6_led_sync_layer();
                } else if (g_active_layer == 0) {
                    j6_led_blink(2, 65, 65, 0);
                } else {
                    j6_red_led_blink(2, 65, 65, 0);
                }
            } else {
                j6_led_blink(g_active_layer ? 2 : 1, 55, 55, 0);
            }
            break;
        default:
            break;
        }
        return;
    }

#if TCFG_PC_ENABLE
    if (g_usb_connected && !j6_ble_is_config_mode()) {
        if (act.type == J6_ACT_KEY) {
            u8 press[9]   = {1, act.mod, 0, act.code, 0, 0, 0, 0, 0};
            u8 release[9] = {1, 0, 0, 0, 0, 0, 0, 0, 0};
            hid_send_data(press, sizeof(press));
            os_time_dly(2);
            hid_send_data(release, sizeof(release));
        } else if (act.type == J6_ACT_CONSUMER) {
            u8 press[3]   = {2, act.code, act.mod};
            u8 release[3] = {2, 0, 0};
            hid_send_data(press, sizeof(press));
            os_time_dly(2);
            hid_send_data(release, sizeof(release));
        }
        return;
    }
#endif

    if (!ble_hid_is_connected() || j6_ble_is_config_mode()) {
        return;
    }
    if (act.type == J6_ACT_KEY) {
        u8 press[8]   = {act.mod, 0, act.code, 0, 0, 0, 0, 0};
        u8 release[8] = {0};
        ble_hid_data_send(1, press, sizeof(press));
        ble_hid_data_send(1, release, sizeof(release));
    } else if (act.type == J6_ACT_CONSUMER) {
        /* Report ID 2: 16-bit LE Consumer Control usage (Vol Up 0x00E9, Mute 0x00E2, etc.) */
        u8 press[2]   = {act.code, act.mod};
        u8 release[2] = {0, 0};
        ble_hid_data_send(2, press, sizeof(press));
        ble_hid_data_send(2, release, sizeof(release));
    }
}

/* ========================================================================== */
/* Programmable Combo Engine (only runs when >= 1 combo enabled)              */
/* ========================================================================== */
static void j6_combo_poll_cb(void *priv)
{
    u16 active_mask = j6_read_pin_mask();
    u16 swallow = 0;
    u16 poll_ms = (g_cfg.pwr.combo_poll_ms >= 20 && g_cfg.pwr.combo_poll_ms <= 200)
                  ? g_cfg.pwr.combo_poll_ms : 50;

    /* Track how long each pin has been held alone before any second pin is tapped */
    for (u8 p = 0; p < J6_PIN_COUNT; p++) {
        u16 bit = (u16)BIT(p);
        if (active_mask == bit) {
            if (g_pin_solo_ms[p] < 60000) {
                g_pin_solo_ms[p] += poll_ms;
            }
        } else if (!(active_mask & bit)) {
            g_pin_solo_ms[p] = 0;
        }
    }

    /* Generic Hold + Tap modifier engine (J6_CFLAG_MOD_TAP) */
    if (!g_ota_active && !g_manual_sleep_timer) {
        if (g_mod_pin < J6_PIN_COUNT && !(active_mask & (u16)BIT(g_mod_pin))) {
            if (g_mod_used) {
                g_mod_swallow_hold = 6;
            }
            g_mod_pin = 0xFF;
            g_mod_used = 0;
            g_mod_tap_down = 0;
        }

        for (u8 i = 0; i < J6_MAX_COMBOS; i++) {
            const j6_combo_t *cb = &g_cfg.combos[i];
            if (!(cb->flags & J6_CFLAG_ENABLE) || !(cb->flags & J6_CFLAG_MOD_TAP)) {
                continue;
            }
            u8 mod_p = (u8)(cb->pin_mask & 0xFF);
            u8 tap_p = (u8)((cb->pin_mask >> 8) & 0xFF);
            if (mod_p >= J6_PIN_COUNT || tap_p >= J6_PIN_COUNT || mod_p == tap_p) {
                continue;
            }
            u16 mod_bit = (u16)BIT(mod_p);
            u16 tap_bit = (u16)BIT(tap_p);
            if ((active_mask & mod_bit) && !(active_mask & tap_bit)) {
                if (g_mod_pin == mod_p) {
                    g_mod_tap_down &= (u16)~tap_bit;
                }
                continue;
            }
            if ((active_mask & (mod_bit | tap_bit)) == (mod_bit | tap_bit)) {
                if ((cb->flags & J6_CFLAG_REQUIRE_ARMED) && !g_power_key_armed) {
                    continue;
                }
                if (g_pin_solo_ms[mod_p] >= cb->hold_ms &&
                    (g_mod_pin == 0xFF || g_mod_pin == mod_p)) {
                    g_mod_pin = mod_p;
                    g_mod_used = 1;
                    g_mod_swallow_hold = 6;
                    if (cb->flags & J6_CFLAG_SWALLOW_SINGLE) {
                        g_mod_swallow_mask |= (u16)(mod_bit | tap_bit);
                        if (g_pending_wake_key < J6_KEY_COUNT) {
                            g_pending_wake_key = 0xFF;
                            if (g_wake_expire_timer) { sys_timeout_del(g_wake_expire_timer); g_wake_expire_timer = 0; }
                            if (g_wake_send_timer)   { sys_timeout_del(g_wake_send_timer);   g_wake_send_timer = 0; }
                        }
                    }
                    if (!(g_mod_tap_down & tap_bit)) {
                        g_mod_tap_down |= tap_bit;
                        j6_sleep_timer_restart();
                        j6_exec_action(cb->act);
                    }
                }
            }
        }
    } else if (g_mod_used) {
        g_mod_pin = 0xFF;
        g_mod_used = 0;
        g_mod_tap_down = 0;
        g_mod_swallow_mask = 0;
        g_mod_swallow_hold = 0;
    }

    if (g_mod_used || g_mod_swallow_hold > 0) {
        swallow |= g_mod_swallow_mask;
        if (!g_mod_used && (active_mask & g_mod_swallow_mask) == 0 && g_mod_swallow_hold > 0) {
            g_mod_swallow_hold--;
            if (g_mod_swallow_hold == 0) {
                g_mod_swallow_mask = 0;
            }
        }
    }

    for (u8 i = 0; i < J6_MAX_COMBOS; i++) {
        const j6_combo_t *cb = &g_cfg.combos[i];
        if (!(cb->flags & J6_CFLAG_ENABLE) || (cb->flags & J6_CFLAG_MOD_TAP) || cb->pin_mask == 0) {
            g_combo_ticks[i] = 0;
            g_combo_fired[i] = 0;
            continue;
        }
        if (g_mod_used && (cb->pin_mask & g_mod_swallow_mask) != 0) {
            g_combo_ticks[i] = 0;
            g_combo_miss[i] = 0;
            continue;
        }
        if ((active_mask & cb->pin_mask) == cb->pin_mask) {
            g_combo_miss[i] = 0;
            if (cb->flags & J6_CFLAG_SWALLOW_SINGLE) {
                swallow |= cb->pin_mask;
                if (g_pending_wake_key < J6_KEY_COUNT) {
                    g_pending_wake_key = 0xFF;
                    if (g_wake_expire_timer) { sys_timeout_del(g_wake_expire_timer); g_wake_expire_timer = 0; }
                    if (g_wake_send_timer)   { sys_timeout_del(g_wake_send_timer);   g_wake_send_timer = 0; }
                }
            }
            if ((cb->flags & J6_CFLAG_REQUIRE_ARMED) && !g_power_key_armed) {
                continue;
            }
            if (g_ota_active || g_manual_sleep_timer) {
                continue;
            }
            if (g_combo_ticks[i] < 60000) {
                g_combo_ticks[i] += poll_ms;
            }
            if (g_combo_ticks[i] >= cb->hold_ms && (!g_combo_fired[i] || (cb->flags & J6_CFLAG_REPEAT))) {
                g_combo_fired[i] = 1;
                j6_exec_action(cb->act);
            }
        } else {
            if (!g_combo_fired[i] && g_combo_ticks[i] > 0 && g_combo_miss[i] == 0) {
                /* Tolerate a single 50 ms contact-bounce glitch without resetting the hold timer */
                g_combo_miss[i] = 1;
                continue;
            }
            g_combo_miss[i] = 0;
            if (g_combo_fired[i] && (active_mask & cb->pin_mask) && (cb->flags & J6_CFLAG_SWALLOW_SINGLE)) {
                swallow |= cb->pin_mask;
            } else {
                g_combo_fired[i] = 0;
            }
            g_combo_ticks[i] = 0;
        }
    }
    g_combo_swallow_mask = swallow;
}

static void j6_combo_sync_timer(void)
{
    if (g_combo_timer) {
        usr_timer_del(g_combo_timer);
        g_combo_timer = 0;
    }
    u8 any = 0;
    for (u8 i = 0; i < J6_MAX_COMBOS; i++) {
        if ((g_cfg.combos[i].flags & J6_CFLAG_ENABLE) && g_cfg.combos[i].pin_mask) {
            any = 1;
            break;
        }
    }
    if (any) {
        u16 poll_ms = (g_cfg.pwr.combo_poll_ms >= 20 && g_cfg.pwr.combo_poll_ms <= 200)
                      ? g_cfg.pwr.combo_poll_ms : 50;
        g_combo_timer = sys_s_hi_timer_add(NULL, j6_combo_poll_cb, poll_ms);
    }
    memset(g_combo_ticks, 0, sizeof(g_combo_ticks));
    memset(g_combo_fired, 0, sizeof(g_combo_fired));
    memset(g_combo_miss, 0, sizeof(g_combo_miss));
    memset(g_pin_solo_ms, 0, sizeof(g_pin_solo_ms));
    g_combo_swallow_mask = 0;
    g_mod_pin = 0xFF;
    g_mod_used = 0;
    g_mod_tap_down = 0;
    g_mod_swallow_mask = 0;
    g_mod_swallow_hold = 0;
}

/* ========================================================================== */
/* Rotary Encoder Engine (only runs when qdec.enable == 1)                    */
/* ========================================================================== */
static void j6_qdec_poll_cb(void *priv)
{
    if (g_ota_active || g_cfg.qdec.pin_a >= J6_PIN_COUNT || g_cfg.qdec.pin_b >= J6_PIN_COUNT) {
        return;
    }
    u8 a = gpio_read(g_pin_hw[g_cfg.qdec.pin_a]) ? 1 : 0;
    u8 b = gpio_read(g_pin_hw[g_cfg.qdec.pin_b]) ? 1 : 0;
    u8 cur = (u8)((a << 1) | b);
    if (cur == g_qdec_last_state) {
        return;
    }
    s8 delta = g_qdec_lut[(g_qdec_last_state << 2) | cur];
    g_qdec_last_state = cur;
    if (delta == 0) {
        return;
    }
    if (g_cfg.qdec.invert_dir) {
        delta = -delta;
    }
    g_qdec_accum += delta;
    s8 thresh = (g_cfg.qdec.steps_per_detent >= 1 && g_cfg.qdec.steps_per_detent <= 16)
                ? (s8)g_cfg.qdec.steps_per_detent : 4;
    if (g_qdec_accum >= thresh) {
        g_qdec_accum -= thresh;
        j6_sleep_timer_restart();
        j6_exec_action(g_cfg.qdec.cw_act);
    } else if (g_qdec_accum <= -thresh) {
        g_qdec_accum += thresh;
        j6_sleep_timer_restart();
        j6_exec_action(g_cfg.qdec.ccw_act);
    }
}

static void j6_qdec_sync_timer(void)
{
    if (g_qdec_timer) {
        usr_timer_del(g_qdec_timer);
        g_qdec_timer = 0;
    }
    if (g_cfg.qdec.enable &&
        g_cfg.qdec.pin_a < J6_PIN_COUNT &&
        g_cfg.qdec.pin_b < J6_PIN_COUNT) {
        u8 a = gpio_read(g_pin_hw[g_cfg.qdec.pin_a]) ? 1 : 0;
        u8 b = gpio_read(g_pin_hw[g_cfg.qdec.pin_b]) ? 1 : 0;
        g_qdec_last_state = (u8)((a << 1) | b);
        g_qdec_accum = 0;
        g_qdec_timer = sys_s_hi_timer_add(NULL, j6_qdec_poll_cb, 2);
    }
}

/* ========================================================================== */
/* Lifecycle & Key Event Dispatch                                             */
/* ========================================================================== */
u8 j6_is_charge_only_mode(void)
{
    return g_charge_only_mode;
}

void j6_on_bt_ready(void)
{
    g_bt_ready = 1;
}

u8 j6_led_is_blue_on(void)
{
    return g_led_state;
}

u8 j6_led_is_red_on(void)
{
    return g_red_state;
}

void j6_leds_force_off(void)
{
    j6_led_stop_periodic();
    if (g_led_timer) { sys_timeout_del(g_led_timer); g_led_timer = 0; }
    if (g_red_timer) { sys_timeout_del(g_red_timer); g_red_timer = 0; }
    j6_led_drive(0);
    j6_red_led_drive(0);
}

static void j6_charge_sleep_cb(void *priv)
{
    g_charge_sleep_timer = 0;
    if (g_charge_only_mode && !g_charging && !get_charge_online_flag() && !get_ldo5v_online_hw()) {
        hidkey_power_event_to_user(POWER_EVENT_POWER_SOFTOFF);
    }
}

/* ========================================================================== */
/* Dual-Mode USB Device HID (battery-first: never started off-USB)            */
/* ========================================================================== */
void j6_usb_set_report_map(const u8 *map, int size)
{
    g_usb_report_map = map;
    g_usb_report_map_size = size;
}

u8 j6_usb_is_active(void)
{
    return g_usb_started;
}

u8 j6_usb_is_connected(void)
{
    return g_usb_connected;
}

#if TCFG_PC_ENABLE
static void j6_usb_connected_cb(void *priv)
{
    g_usb_conn_defer_timer = 0;
    if (!g_usb_connected) {
        return;
    }
    if (g_usb_probe_timer) {
        sys_timeout_del(g_usb_probe_timer);
        g_usb_probe_timer = 0;
    }
    if (g_charge_sleep_timer) {
        sys_timeout_del(g_charge_sleep_timer);
        g_charge_sleep_timer = 0;
    }
    if (g_sleep_timer) {
        sys_timeout_del(g_sleep_timer);
        g_sleep_timer = 0;
    }
    g_charge_only_mode = 0;
    if (g_bt_ready && !j6_ble_is_config_mode() && !g_ota_active) {
        ble_module_enable(0);
    }
    j6_led_stop_periodic();
    if (g_cfg.pwr.global_flags & J6_GFLAG_LAYER_LEDS) {
        j6_led_sync_layer();
    } else {
        j6_led_blink(1, 150, 60, J6_LFLAG_CONNECT);
    }
}

static void j6_usb_state_cb(u8 state)
{
    if (state == 1) {
        g_usb_connected = 1;
        if (!g_usb_conn_defer_timer) {
            g_usb_conn_defer_timer = sys_timeout_add(NULL, j6_usb_connected_cb, 10);
        }
    }
}

static void j6_usb_rx_kick_cb(void *priv)
{
    g_usb_rx_timer = 0;
    if (g_usb_rx_tail != g_usb_rx_head && !g_usb_rx_notified) {
        g_usb_rx_notified = 1;
        struct sys_event e;
        e.type = SYS_DEVICE_EVENT;
        e.arg  = (void *)DEVICE_EVENT_FROM_CUSTOM;
        e.u.dev.event = 0;
        e.u.dev.value = 0;
        sys_event_notify(&e);
    }
}

void j6_usb_proto_process(void)
{
    g_usb_rx_notified = 0;
    while (g_usb_rx_tail != g_usb_rx_head && !g_ota_busy) {
        u8 idx = g_usb_rx_tail & 7;
        u8 flen = g_usb_rx_q_len[idx];
        j6_proto_handle(g_usb_rx_q[idx], flen, 1);
        g_usb_rx_tail++;
    }
    if (g_usb_rx_tail != g_usb_rx_head && !g_usb_rx_timer) {
        g_usb_rx_timer = sys_timeout_add(NULL, j6_usb_rx_kick_cb, 10);
    }
}

static void j6_usb_custom_hid_rx(void *priv, u8 *buf, u32 len)
{
    if (!buf || len < 3) {
        return;
    }
    u8 flen = buf[0];
    if (flen < 2 || flen > 63 || (u32)(1 + flen) > len) {
        return;
    }
    if ((u8)(g_usb_rx_head - g_usb_rx_tail) >= 8) {
        return;
    }
    u8 idx = g_usb_rx_head & 7;
    memcpy(g_usb_rx_q[idx], &buf[1], flen);
    g_usb_rx_q_len[idx] = flen;
    g_usb_rx_head++;
    if (!g_usb_rx_notified) {
        g_usb_rx_notified = 1;
        struct sys_event e;
        e.type = SYS_DEVICE_EVENT;
        e.arg  = (void *)DEVICE_EVENT_FROM_CUSTOM;
        e.u.dev.event = 0;
        e.u.dev.value = 0;
        sys_event_notify(&e);
    }
}

static void j6_usb_stop_clean(void)
{
    if (g_usb_probe_timer) {
        sys_timeout_del(g_usb_probe_timer);
        g_usb_probe_timer = 0;
    }
    if (g_usb_conn_defer_timer) {
        sys_timeout_del(g_usb_conn_defer_timer);
        g_usb_conn_defer_timer = 0;
    }
    if (g_usb_rx_timer) {
        sys_timeout_del(g_usb_rx_timer);
        g_usb_rx_timer = 0;
    }
    if (g_usb_disable_timer) {
        sys_timeout_del(g_usb_disable_timer);
        g_usb_disable_timer = 0;
    }
    g_usb_rx_head = 0;
    g_usb_rx_tail = 0;
    g_usb_rx_notified = 0;
    g_proto_via_usb = 0;
    g_usb_connected = 0;
    g_instant_down_mask = 0;
    if (g_usb_started) {
        g_usb_started = 0;
        usb_stop();
    }
}

static void j6_usb_probe_timeout_cb(void *priv)
{
    g_usb_probe_timer = 0;
    if (!g_usb_connected && g_usb_started) {
        /* Wall charger / no USB host after 2.5 s -> stop USB SIE & return to lean charge-only */
        g_usb_started = 0;
        usb_stop();
    }
}

static void j6_usb_disable_defer_cb(void *priv)
{
    g_usb_disable_timer = 0;
    if ((g_cfg.pwr.global_flags & J6_GFLAG_USB_HID_DISABLE) && g_usb_started) {
        j6_usb_stop_clean();
        if (get_charge_online_flag() || get_ldo5v_online_hw()) {
            if (!ble_hid_is_connected() && !j6_ble_is_config_mode() && !g_ota_active) {
                g_charge_only_mode = 1;
                if (g_bt_ready) ble_module_enable(0);
                j6_led_stop_periodic();
                j6_led_drive(0);
            }
        } else {
            if (g_bt_ready) ble_module_enable(1);
            j6_led_update_mode();
            j6_sleep_timer_restart();
        }
    }
}

static void j6_usb_try_start(void)
{
    if (g_cfg.pwr.global_flags & J6_GFLAG_USB_HID_DISABLE) {
        return;
    }
    if (g_usb_started || !g_usb_report_map || g_usb_report_map_size <= 0) {
        return;
    }
    g_usb_connected = 0;
    g_usb_started = 1;
    usb_iomode(0);
    usb_hid_register_state_callback(j6_usb_state_cb);
    usb_hid_set_repport_map(g_usb_report_map, g_usb_report_map_size);
    usb_start();
#if TCFG_USB_CUSTOM_HID_ENABLE
    custom_hid_set_rx_hook(NULL, j6_usb_custom_hid_rx);
#endif
    if (g_usb_probe_timer) {
        sys_timeout_del(g_usb_probe_timer);
    }
    g_usb_probe_timer = sys_timeout_add(NULL, j6_usb_probe_timeout_cb, 2500);
}
#else
static void j6_usb_stop_clean(void) {}
static void j6_usb_try_start(void) {}
#endif

void j6_on_charge_state(u8 state)
{
    if (g_red_timer) {
        sys_timeout_del(g_red_timer);
        g_red_timer = 0;
    }
    if (g_charge_sleep_timer) {
        sys_timeout_del(g_charge_sleep_timer);
        g_charge_sleep_timer = 0;
    }
    if (state == 1) {
        /* Charging started / USB-C plugged in */
        g_charging = 1;
        if (g_usb_connected && (g_cfg.pwr.global_flags & J6_GFLAG_LAYER_LEDS)) {
            j6_led_sync_layer();
        } else {
            j6_red_led_drive((g_cfg.pwr.led_flags & J6_LFLAG_CHARGE) ? 1 : 0);
        }
        j6_usb_try_start();
        if (!g_usb_connected && !ble_hid_is_connected() && !j6_ble_is_config_mode() && !g_ota_active) {
            g_charge_only_mode = 1;
            if (g_bt_ready) {
                ble_module_enable(0);
            }
            j6_led_stop_periodic();
            j6_led_drive(0);
            if (g_sleep_timer) {
                sys_timeout_del(g_sleep_timer);
                g_sleep_timer = 0;
            }
        }
    } else if (state == 2) {
        /* Charge full while USB-C is STILL plugged in: turn red LED off, do NOT softoff */
        g_charging = 0;
        if (g_usb_connected && (g_cfg.pwr.global_flags & J6_GFLAG_LAYER_LEDS)) {
            j6_led_sync_layer();
        } else {
            j6_red_led_drive(0);
        }
    } else {
        /* USB-C unplugged (LDO5V_OFF) */
        u8 was_usb = g_usb_connected;
        j6_usb_stop_clean();
        g_charging = 0;
        j6_led_drive(0);
        j6_red_led_drive(0);
        if (was_usb) {
            if (g_bt_ready) {
                ble_module_enable(1);
            }
            j6_led_update_mode();
            j6_sleep_timer_restart();
        } else if (g_charge_only_mode) {
            g_charge_sleep_timer = sys_timeout_add(NULL, j6_charge_sleep_cb, 200);
        } else {
            j6_sleep_timer_restart();
        }
    }
}

static void j6_wake_expire_cb(void *priv)
{
    g_wake_expire_timer = 0;
    g_pending_wake_key = 0xFF;
}

static void j6_wake_send_cb(void *priv)
{
    g_wake_send_timer = 0;
    u8 k = g_pending_wake_key;
    g_pending_wake_key = 0xFF;
    if (g_wake_expire_timer) {
        sys_timeout_del(g_wake_expire_timer);
        g_wake_expire_timer = 0;
    }
    if (k < J6_KEY_COUNT) {
        j6_exec_action(g_cfg.keys[g_active_layer][k].short_act);
    }
}

void j6_on_ble_connected(void)
{
    if (g_cfg.pwr.global_flags & J6_GFLAG_AUTO_LAYER_RESET) {
        g_active_layer = 0;
    }
    j6_sleep_timer_restart();
    j6_led_update_mode();
    if (!j6_ble_is_config_mode()) {
        j6_led_blink(1, 150, 60, J6_LFLAG_CONNECT);
    }
}

void j6_on_ble_disconnected(void)
{
    g_instant_down_mask = 0;
    if (g_ota_active) {
        g_ota_active = 0;
    }
    j6_sleep_timer_restart();
    j6_led_update_mode();
}

void j6_on_hid_ready(void)
{
    if (g_pending_wake_key < J6_KEY_COUNT && g_cfg.pwr.wake_and_send && !j6_ble_is_config_mode()) {
        if (g_wake_send_timer) {
            sys_timeout_del(g_wake_send_timer);
        }
        g_wake_send_timer = sys_timeout_add(NULL, j6_wake_send_cb, 150);
    }
}

static void j6_arm_power_key_cb(void *priv) { g_arm_timer = 0; g_power_key_armed = 1; }
static void j6_pwr_click_reset_cb(void *priv) { g_pwr_click_timer = 0; g_pwr_click_cnt = 0; }

void j6_cfw_handle_key(u8 key_type, u8 key_value)
{
    key_value &= 0x7F;
    if (g_charge_only_mode) {
        g_charge_only_mode = 0;
        if (g_charge_sleep_timer) {
            sys_timeout_del(g_charge_sleep_timer);
            g_charge_sleep_timer = 0;
        }
        if (g_bt_ready && !g_usb_connected) {
            ble_module_enable(1);
        }
        if (!g_usb_connected) {
            j6_led_update_mode();
        }
    }
    if (!g_usb_connected) {
        j6_sleep_timer_restart();
    }

    if (key_value >= J6_KEY_COUNT) {
        return;
    }
    u8 pmode = g_cfg.pins[key_value].mode;
    if (pmode != J6_MODE_BTN_ACTIVE_LOW && pmode != J6_MODE_BTN_ACTIVE_HIGH) {
        return;
    }
    if (g_combo_swallow_mask & BIT(key_value)) {
        return;
    }

    if (key_value == J6_PIN_K5_PA2 && !g_power_key_armed) {
        if (key_type == KEY_EVENT_UP || key_type == KEY_EVENT_CLICK) {
            g_power_key_armed = 1;
        }
        return;
    }

    /* Cancel stale wake key if another button is pressed */
    if (g_pending_wake_key < J6_KEY_COUNT) {
        g_pending_wake_key = 0xFF;
        if (g_wake_expire_timer) { sys_timeout_del(g_wake_expire_timer); g_wake_expire_timer = 0; }
        if (g_wake_send_timer)   { sys_timeout_del(g_wake_send_timer);   g_wake_send_timer = 0; }
    }

    const j6_key_entry_t *e = &g_cfg.keys[g_active_layer][key_value];

    if (key_type == KEY_EVENT_TRIPLE_CLICK) {
        if (e->triple_act.type != J6_ACT_NONE) {
            g_pwr_click_cnt = 0;
            if (g_pwr_click_timer) { sys_timeout_del(g_pwr_click_timer); g_pwr_click_timer = 0; }
            j6_exec_action(e->triple_act);
        } else {
            j6_exec_action(e->short_act);
        }
        return;
    }
    if (key_type == KEY_EVENT_DOUBLE_CLICK) {
        if (e->double_act.type != J6_ACT_NONE) {
            j6_exec_action(e->double_act);
        } else {
            j6_exec_action(e->short_act);
        }
        return;
    }
    if (key_type == KEY_EVENT_LONG && e->long_act.type != J6_ACT_NONE) {
        g_long_fired[key_value] = 1;
        j6_exec_action(e->long_act);
        return;
    }
    if (key_type == KEY_EVENT_HOLD && e->long_act.type != J6_ACT_NONE &&
        (g_cfg.pwr.global_flags & J6_GFLAG_LONG_REPEAT)) {
        j6_exec_action(e->long_act);
        return;
    }
    if (key_type == KEY_EVENT_USER) {
        g_instant_down_mask |= (u8)BIT(key_value);
        g_instant_down_act[key_value] = e->short_act;
        j6_hid_send_down(e->short_act);
        return;
    }
    if (key_type == KEY_EVENT_UP) {
        g_long_fired[key_value] = 0;
        if (g_instant_down_mask & (u8)BIT(key_value)) {
            g_instant_down_mask &= (u8)~BIT(key_value);
            j6_hid_send_up(g_instant_down_act[key_value]);
        }
        return;
    }
    if (key_type == KEY_EVENT_CLICK) {
        if ((key_value == J6_PIN_K5_PA2 || key_value == J6_PIN_K6_PA9) && e->triple_act.type != J6_ACT_NONE) {
            g_pwr_click_cnt++;
            if (g_pwr_click_timer) {
                sys_timeout_del(g_pwr_click_timer);
            }
            if (g_pwr_click_cnt >= 3) {
                g_pwr_click_cnt = 0;
                g_pwr_click_timer = 0;
                j6_exec_action(e->triple_act);
                return;
            }
            g_pwr_click_timer = sys_timeout_add(NULL, j6_pwr_click_reset_cb, 1200);
        }
        j6_exec_action(e->short_act);
    }
}

/* ========================================================================== */
/* 100% RAM-RESIDENT SPI0 FLASH COPIER (VERIFIED UNCHANGED FROM v1.0.7!)      */
/* ========================================================================== */
#define RAM_CODE __attribute__((section(".volatile_ram_code"), noinline))
#define REG32(a) (*(volatile u32 *)(a))
#define REG8(a)  (*(volatile u8  *)(a))

#define BD19_PORTD_OUT      0x1E5300UL
#define BD19_PORTD_DIR      0x1E5308UL
#define BD19_PORTD_PU       0x1E5310UL
#define BD19_SPI0_CON       0x1E1C00UL
#define BD19_SPI0_BUF       0x1E1C08UL
#define BD19_SFC_CON        0x1F0200UL
#define BD19_ICACHE_BUSY    0x1BE400UL
#define BD19_DCACHE_BUSY    0x1B0500UL
#define BD19_P33_RESET_REG  0x1A18A0UL
#define BD19_WDT_CLR_ADDR   0x106F3CUL

static RAM_CODE void j6_ram_cs_low(void)  { REG32(BD19_PORTD_OUT) &= ~8UL; REG32(BD19_PORTD_DIR) &= ~8UL; }
static RAM_CODE void j6_ram_cs_high(void) { REG32(BD19_PORTD_OUT) |= 8UL;  REG32(BD19_PORTD_DIR) &= ~8UL; }
static RAM_CODE void j6_ram_wdt_kick(void){ ((void (*)(void))BD19_WDT_CLR_ADDR)(); }

static RAM_CODE void j6_ram_spi_tx(u8 b)
{
    REG32(BD19_SPI0_CON) |= 8UL;
    REG32(BD19_SPI0_CON) &= ~4096UL;
    REG32(BD19_SPI0_BUF) = b;
    asm volatile("csync");
    while ((short)REG32(BD19_SPI0_CON) >= 0) {}
    REG32(BD19_SPI0_CON) |= 16384UL;
}

static RAM_CODE u8 j6_ram_spi_rx(void)
{
    REG32(BD19_SPI0_CON) |= 8UL;
    REG32(BD19_SPI0_CON) |= 4096UL;
    REG32(BD19_SPI0_BUF) = 0xFF;
    asm volatile("csync");
    while ((short)REG32(BD19_SPI0_CON) >= 0) {}
    REG32(BD19_SPI0_CON) |= 16384UL;
    return (u8)REG32(BD19_SPI0_BUF);
}

static RAM_CODE void j6_ram_send_addr(u32 addr)
{
    j6_ram_spi_tx((u8)((addr >> 16) & 0xFF));
    j6_ram_spi_tx((u8)((addr >> 8) & 0xFF));
    j6_ram_spi_tx((u8)(addr & 0xFF));
}

static RAM_CODE void j6_ram_wait_wip(void)
{
    while (1) {
        j6_ram_wdt_kick();
        j6_ram_cs_low();
        j6_ram_spi_tx(0x05);
        u8 sr = j6_ram_spi_rx();
        j6_ram_cs_high();
        if ((sr & 0x01) == 0) break;
    }
}

static RAM_CODE void j6_ram_wren(void) { j6_ram_cs_low(); j6_ram_spi_tx(0x06); j6_ram_cs_high(); }

RAM_CODE void j6_ota_apply_ram(u32 copy_len)
{
    if (copy_len == 0 || copy_len > J6_OTA_MAX_SIZE) {
        REG8(BD19_P33_RESET_REG) |= 0x30;
        while (1) {}
    }
    u32 aligned = (copy_len + 4095UL) & ~4095UL;
    if (aligned > J6_OTA_MAX_SIZE) aligned = J6_OTA_MAX_SIZE;

    asm volatile("cli; csync");
    j6_ram_wdt_kick();
    while ((int)REG32(BD19_ICACHE_BUSY) >= 0) {}
    asm volatile("csync");
    while ((int)REG32(BD19_DCACHE_BUSY) >= 0) {}
    while ((int)REG32(BD19_SFC_CON) < 0) {}

    REG32(BD19_PORTD_PU)  |= 8UL;
    REG32(BD19_PORTD_DIR) |= 8UL;
    REG32(BD19_SFC_CON)   &= ~1UL;
    REG32(BD19_PORTD_OUT) |= 8UL;
    REG32(BD19_PORTD_DIR) &= ~8UL;
    REG32(BD19_PORTD_PU)  &= ~8UL;

    REG32(0x1E5650UL) = 67;
    REG32(0x1E5654UL) = 71;
    REG32(0x1E5658UL) = 75;
    REG32(0x1E5744UL) = 22;
    REG32(0x1E5748UL) = 23;
    REG32(BD19_SPI0_CON) |= 1UL;

    j6_ram_cs_low();
    j6_ram_spi_tx(0xFF); j6_ram_spi_tx(0xFF); j6_ram_spi_tx(0xFF); j6_ram_spi_tx(0xFF);
    j6_ram_cs_high();

    j6_ram_wren();
    j6_ram_cs_low();
    j6_ram_spi_tx(0x01); j6_ram_spi_tx(0x00);
    j6_ram_cs_high();
    j6_ram_wait_wip();

    for (u32 off = 0; off < aligned; off += 4096UL) {
        j6_ram_wdt_kick();
        j6_ram_wren();
        j6_ram_cs_low();
        j6_ram_spi_tx(0x20);
        j6_ram_send_addr(J6_APP_FLASH_BASE + off);
        j6_ram_cs_high();
        j6_ram_wait_wip();

        for (u32 p = 0; p < 4096UL; p += 256UL) {
            j6_ram_cs_low();
            j6_ram_spi_tx(0x03);
            j6_ram_send_addr(J6_OTA_STAGE_BASE + off + p);
            for (u32 i = 0; i < 256UL; i++) g_ota_page_buf[i] = j6_ram_spi_rx();
            j6_ram_cs_high();

            j6_ram_wren();
            j6_ram_cs_low();
            j6_ram_spi_tx(0x02);
            j6_ram_send_addr(J6_APP_FLASH_BASE + off + p);
            for (u32 i = 0; i < 256UL; i++) j6_ram_spi_tx(g_ota_page_buf[i]);
            j6_ram_cs_high();
            j6_ram_wait_wip();
        }
    }

    REG8(BD19_P33_RESET_REG) |= 0x30;
    while (1) {}
}

static void j6_ota_apply_timer_cb(void *priv)
{
    g_ota_apply_timer = 0;
    j6_usb_stop_clean();
    j6_ota_apply_ram(g_ota_total_len);
}

/* ========================================================================== */
/* AE41/AE42 Protocol v2 Handler                                              */
/* ========================================================================== */
static void j6_proto_reply(u8 cmd, u8 seq, u8 status, const u8 *payload, u16 plen)
{
    if (plen > sizeof(g_proto_rsp) - 3) {
        plen = sizeof(g_proto_rsp) - 3;
    }
    g_proto_rsp[0] = cmd | 0x80;
    g_proto_rsp[1] = seq;
    g_proto_rsp[2] = status;
    if (plen && payload) {
        memcpy(&g_proto_rsp[3], payload, plen);
    }
#if TCFG_PC_ENABLE && TCFG_USB_CUSTOM_HID_ENABLE
    if (g_proto_via_usb) {
        static u8 pkt[64];
        memset(pkt, 0, sizeof(pkt));
        u16 total = (u16)(3 + plen);
        if (total > 63) total = 63;
        pkt[0] = (u8)total;
        memcpy(&pkt[1], g_proto_rsp, total);
        custom_hid_tx_data(0, pkt, 64);
        return;
    }
#endif
    ble_hid_transfer_channel_send(g_proto_rsp, (u16)(3 + plen));
}

static void j6_ota_flush_page_cb(void *priv)
{
    g_ota_flush_timer = 0;
    u8 cmd = g_ota_flush_cmd, seq = g_ota_flush_seq;
    if (!g_ota_active) { g_ota_busy = 0; return; }
    u32 addr = J6_OTA_STAGE_BASE + g_ota_page_base;
    u32 len  = g_ota_page_fill;
    if ((g_ota_page_base & 0xFFFUL) == 0) {
        wdt_clear();
        if (norflash_erase(J6_NORFLASH_ERASE_SECTOR_CMD, addr) != 0) {
            g_ota_busy = 0;
            j6_proto_reply(cmd, seq, STATUS_ERR_FLASH, NULL, 0);
            return;
        }
    }
    int wr = norflash_write(NULL, g_ota_page_buf, len, addr);
    g_ota_busy = 0;
    if (wr != (int)len) {
        j6_proto_reply(cmd, seq, STATUS_ERR_FLASH, NULL, 0);
        return;
    }
    g_ota_page_base += 256UL;
    g_ota_page_fill  = 0;
    u8 rsp[4];
    wr_u32(rsp, g_ota_next_off);
    j6_proto_reply(cmd, seq, STATUS_OK, rsp, sizeof(rsp));
}

static void j6_ota_verify_cb(void *priv)
{
    g_ota_verify_timer = 0;
    u8 cmd = g_ota_flush_cmd, seq = g_ota_flush_seq;
    if (!g_ota_active || g_ota_next_off != g_ota_total_len) {
        g_ota_busy = 0;
        j6_proto_reply(cmd, seq, STATUS_ERR_STATE, NULL, 0);
        return;
    }
    u32 crc = 0xFFFFFFFFUL;
    for (u32 off = 0; off < g_ota_total_len; off += sizeof(g_verify_buf)) {
        if ((off & 0xFFFUL) == 0) wdt_clear();
        u32 chunk = g_ota_total_len - off;
        if (chunk > sizeof(g_verify_buf)) chunk = sizeof(g_verify_buf);
        norflash_origin_read(g_verify_buf, J6_OTA_STAGE_BASE + off, chunk);
        crc = j6_crc32_update(crc, g_verify_buf, chunk);
    }
    crc ^= 0xFFFFFFFFUL;
    g_ota_busy = 0;
    u8 rsp[4];
    wr_u32(rsp, crc);
    g_ota_verified = (crc == g_ota_expected_crc) ? 1 : 0;
    j6_proto_reply(cmd, seq, g_ota_verified ? STATUS_OK : STATUS_ERR_CRC, rsp, sizeof(rsp));
}

static void j6_proto_handle(u8 *packet, u16 size, u8 via_usb)
{
    if (!packet || size < 2) return;
    g_proto_via_usb = via_usb;
    u8 cmd = packet[0], seq = packet[1];
    const u8 *pl = &packet[2];
    u16 plen = size - 2;

    switch (cmd) {
    case CMD_GET_INFO: {
        u8 rsp[14];
        rsp[0] = J6_CFW_VER_MAJOR;
        rsp[1] = J6_CFW_VER_MINOR;
        rsp[2] = J6_CFW_VER_PATCH;
        wr_u16(&rsp[3], get_vbat_value() * 10);
        rsp[5] = get_vbat_percent();
        rsp[6] = g_last_boot_wake_key;
        rsp[7] = j6_ble_is_config_mode();
        wr_u32(&rsp[8], J6_OTA_MAX_SIZE);
        rsp[12] = g_ota_active;
        rsp[13] = g_ota_verified;
        j6_proto_reply(cmd, seq, STATUS_OK, rsp, sizeof(rsp));
        break;
    }

    case CMD_GET_CAPS: {
        u8 rsp[10];
        u32 caps = J6_CAP_GPIO_MATRIX | J6_CAP_COMBOS | J6_CAP_QDEC |
                   J6_CAP_CONSUMER_HID | J6_CAP_LAYERS | J6_CAP_LIVE_GPIO |
                   J6_CAP_POWER_TUNING | J6_CAP_OTA_V1 |
                   (TCFG_PC_ENABLE ? J6_CAP_USB_HID : 0) |
                   ((TCFG_PC_ENABLE && TCFG_USB_CUSTOM_HID_ENABLE) ? J6_CAP_USB_CFG : 0);
        wr_u32(&rsp[0], caps);
        wr_u16(&rsp[4], (u16)sizeof(j6_cfg_v2_t));
        rsp[6] = J6_PIN_COUNT;
        rsp[7] = J6_KEY_COUNT;
        rsp[8] = J6_LAYER_COUNT;
        rsp[9] = J6_MAX_COMBOS;
        j6_proto_reply(cmd, seq, STATUS_OK, rsp, sizeof(rsp));
        break;
    }

    case CMD_GET_CFG_V2: {
        if (plen < 3) { j6_proto_reply(cmd, seq, STATUS_ERR_LEN, NULL, 0); break; }
        u16 off = rd_u16(&pl[0]);
        u8  len = pl[2];
        if (len > 40 || off + len > sizeof(j6_cfg_v2_t)) {
            j6_proto_reply(cmd, seq, STATUS_ERR_PARAM, NULL, 0);
            break;
        }
        u8 rsp[42];
        wr_u16(&rsp[0], off);
        memcpy(&rsp[2], ((const u8 *)&g_cfg) + off, len);
        j6_proto_reply(cmd, seq, STATUS_OK, rsp, (u16)(2 + len));
        break;
    }

    case CMD_SET_CFG_V2: {
        if (plen < 3) { j6_proto_reply(cmd, seq, STATUS_ERR_LEN, NULL, 0); break; }
        u16 off = rd_u16(&pl[0]);
        u16 dlen = plen - 2;
        if (off + dlen > sizeof(j6_cfg_v2_t)) {
            j6_proto_reply(cmd, seq, STATUS_ERR_PARAM, NULL, 0);
            break;
        }
        memcpy(((u8 *)&g_stage_cfg) + off, &pl[2], dlen);
        j6_proto_reply(cmd, seq, STATUS_OK, NULL, 0);
        break;
    }

    case CMD_COMMIT_CFG_V2: {
        if (g_stage_cfg.magic != J6_CFG_V2_MAGIC ||
            g_stage_cfg.version != J6_CFG_V2_VERSION ||
            g_stage_cfg.pwr.tx_power > 10 ||
            g_stage_cfg.qdec.pin_a >= J6_PIN_COUNT ||
            g_stage_cfg.qdec.pin_b >= J6_PIN_COUNT) {
            j6_proto_reply(cmd, seq, STATUS_ERR_PARAM, NULL, 0);
            break;
        }
        u16 calc = j6_crc16((const u8 *)&g_stage_cfg, sizeof(g_stage_cfg) - 2);
        if (g_stage_cfg.crc16 != calc) {
            j6_proto_reply(cmd, seq, STATUS_ERR_CRC, NULL, 0);
            break;
        }
        memcpy(&g_cfg, &g_stage_cfg, sizeof(g_cfg));
        j6_cfg_save();
        j6_apply_gpio_matrix();
        j6_cfg_apply_tx_power();
        j6_combo_sync_timer();
        j6_qdec_sync_timer();
        j6_sleep_timer_restart();
        j6_led_update_mode();
        j6_proto_reply(cmd, seq, STATUS_OK, NULL, 0);
#if TCFG_PC_ENABLE
        if (g_cfg.pwr.global_flags & J6_GFLAG_USB_HID_DISABLE) {
            if (g_usb_started && !g_usb_disable_timer) {
                g_usb_disable_timer = sys_timeout_add(NULL, j6_usb_disable_defer_cb, 300);
            }
        } else if ((get_charge_online_flag() || get_ldo5v_online_hw()) && !g_usb_started) {
            j6_usb_try_start();
        }
#endif
        break;
    }

    case CMD_RESET_CFG:
    case CMD_RESET_CFG_V2:
        j6_cfg_set_defaults(&g_cfg);
        j6_cfg_save();
        j6_apply_gpio_matrix();
        j6_cfg_apply_tx_power();
        j6_combo_sync_timer();
        j6_qdec_sync_timer();
        j6_sleep_timer_restart();
        j6_led_update_mode();
        j6_proto_reply(cmd, seq, STATUS_OK, NULL, 0);
        break;

    case CMD_GET_TUNING: {
        j6_proto_reply(cmd, seq, STATUS_OK, (const u8 *)&g_tuning, sizeof(g_tuning));
        break;
    }

    case CMD_SET_TUNING: {
        if (plen == 0) {
            j6_tuning_set_defaults(&g_tuning);
        } else if (plen == sizeof(j6_input_tuning_t)) {
            memcpy(&g_tuning, pl, sizeof(g_tuning));
            j6_tuning_clamp(&g_tuning);
        } else {
            j6_proto_reply(cmd, seq, STATUS_ERR_LEN, NULL, 0);
            break;
        }
        syscfg_write(CFG_J6_CFW_TUNING, (u8 *)&g_tuning, sizeof(g_tuning));
        j6_tuning_apply();
        j6_proto_reply(cmd, seq, STATUS_OK, (const u8 *)&g_tuning, sizeof(g_tuning));
        break;
    }

    case CMD_GET_NAME: {
        j6_name_load();
        u8 nlen = (u8)strlen(g_dev_name);
        j6_proto_reply(cmd, seq, STATUS_OK, (const u8 *)g_dev_name, nlen);
        break;
    }

    case CMD_SET_NAME: {
        if (plen > J6_DEV_NAME_MAX) {
            j6_proto_reply(cmd, seq, STATUS_ERR_PARAM, NULL, 0);
            break;
        }
        char nbuf[J6_DEV_NAME_MAX + 1];
        if (plen == 0) {
            const char *def = bt_get_local_name();
            if (!def || def[0] == '\0') {
                def = "KandleClack";
            }
            u8 dlen = (u8)strlen(def);
            if (dlen > J6_DEV_NAME_MAX) dlen = J6_DEV_NAME_MAX;
            memcpy(nbuf, def, dlen);
            nbuf[dlen] = '\0';
        } else {
            u8 ok = 1;
            for (u16 i = 0; i < plen; i++) {
                if (pl[i] < 0x20 || pl[i] > 0x7E) {
                    ok = 0;
                    break;
                }
                nbuf[i] = (char)pl[i];
            }
            if (!ok) {
                j6_proto_reply(cmd, seq, STATUS_ERR_PARAM, NULL, 0);
                break;
            }
            nbuf[plen] = '\0';
        }
        memcpy(g_dev_name, nbuf, sizeof(g_dev_name));
        g_dev_name_loaded = 1;
        syscfg_write(CFG_J6_CFW_NAME, (u8 *)g_dev_name, (u16)(strlen(g_dev_name) + 1));
        ble_comm_set_config_name(g_dev_name, 0);
        j6_proto_reply(cmd, seq, STATUS_OK, (const u8 *)g_dev_name, (u16)strlen(g_dev_name));
        break;
    }

    case CMD_GET_GPIO_LIVE: {
        u8 rsp[4];
        wr_u16(&rsp[0], j6_read_pin_mask());
        rsp[2] = g_active_layer;
        u8 cf = 0;
        for (u8 i = 0; i < J6_MAX_COMBOS; i++) if (g_combo_fired[i]) cf |= (u8)BIT(i);
        rsp[3] = cf;
        j6_proto_reply(cmd, seq, STATUS_OK, rsp, sizeof(rsp));
        break;
    }

    case CMD_SET_GPIO_OUT: {
        if (plen < 2 || pl[0] >= J6_PIN_COUNT) {
            j6_proto_reply(cmd, seq, STATUS_ERR_PARAM, NULL, 0);
            break;
        }
        if (pl[0] == J6_PIN_USB_DM || pl[0] == J6_PIN_USB_DP) {
            if (g_cfg.pwr.global_flags & J6_GFLAG_USB_PROTECT) {
                j6_proto_reply(cmd, seq, STATUS_ERR_STATE, NULL, 0);
                break;
            }
            usb_iomode(1);
        }
        u32 hw = g_pin_hw[pl[0]];
        gpio_set_hd0(hw, (g_cfg.pins[pl[0]].flags & J6_PFLAG_HIGH_DRIVE) ? 1 : 0);
        gpio_direction_output(hw, pl[1] ? 1 : 0);
        j6_proto_reply(cmd, seq, STATUS_OK, NULL, 0);
        break;
    }

    case CMD_CTRL: {
        if (plen < 1) { j6_proto_reply(cmd, seq, STATUS_ERR_LEN, NULL, 0); break; }
        u8 sub = pl[0];
        j6_proto_reply(cmd, seq, STATUS_OK, NULL, 0);
        if (sub == 1)      cpu_reset();
        else if (sub == 2) hidkey_power_event_to_user(POWER_EVENT_POWER_SOFTOFF);
        else if (sub == 3) j6_exit_cfg_mode();
        else if (sub == 4) { j6_ble_clear_bond(); j6_led_update_mode(); }
        else if (sub == 12 || sub == 13) j6_led_probe_pin(g_blue_pin_idx, (u8)(sub == 12));
        else if (sub == 14 || sub == 15) j6_led_probe_pin(g_red_pin_idx,  (u8)(sub == 14));
        break;
    }

    case CMD_OTA_BEGIN: {
        if (plen < 12 || memcmp(pl, "J6OT", 4) != 0) {
            j6_proto_reply(cmd, seq, STATUS_ERR_PARAM, NULL, 0);
            break;
        }
        u32 total = rd_u32(&pl[4]), crc32 = rd_u32(&pl[8]);
        if (total == 0 || total > J6_OTA_MAX_SIZE) {
            j6_proto_reply(cmd, seq, STATUS_ERR_PARAM, NULL, 0);
            break;
        }
        if (get_vbat_value() < J6_OTA_MIN_VBAT_10MV) {
            j6_proto_reply(cmd, seq, STATUS_ERR_VBAT, NULL, 0);
            break;
        }
        g_ota_total_len = total; g_ota_expected_crc = crc32;
        g_ota_next_off = 0; g_ota_page_base = 0; g_ota_page_fill = 0;
        g_ota_busy = 0; g_ota_verified = 0; g_ota_active = 1;
        j6_ble_set_ota_fast_mode(1);
        if (g_sleep_timer) { sys_timeout_del(g_sleep_timer); g_sleep_timer = 0; }
        u8 rsp[4]; wr_u32(rsp, 0);
        j6_proto_reply(cmd, seq, STATUS_OK, rsp, sizeof(rsp));
        break;
    }

    case CMD_OTA_DATA: {
        if (!g_ota_active || g_ota_busy || plen < 5) {
            j6_proto_reply(cmd, seq, STATUS_ERR_STATE, NULL, 0);
            break;
        }
        u32 off = rd_u32(&pl[0]), dlen = plen - 4;
        if (off != g_ota_next_off || dlen > 48 || (off + dlen) > g_ota_total_len ||
            off < g_ota_page_base || (off - g_ota_page_base + dlen) > 256UL) {
            u8 rsp[4]; wr_u32(rsp, g_ota_next_off);
            j6_proto_reply(cmd, seq, STATUS_ERR_PARAM, rsp, sizeof(rsp));
            break;
        }
        memcpy(&g_ota_page_buf[off - g_ota_page_base], &pl[4], dlen);
        g_ota_next_off += dlen;
        g_ota_page_fill += dlen;
        if (g_ota_page_fill == 256UL || g_ota_next_off == g_ota_total_len) {
            g_ota_busy = 1; g_ota_flush_cmd = cmd; g_ota_flush_seq = seq;
            if (!g_ota_flush_timer) g_ota_flush_timer = sys_timeout_add(NULL, j6_ota_flush_page_cb, 10);
        } else if (seq & 0x80) {
            u8 rsp[4]; wr_u32(rsp, g_ota_next_off);
            j6_proto_reply(cmd, seq, STATUS_OK, rsp, sizeof(rsp));
        }
        break;
    }

    case CMD_OTA_VERIFY: {
        if (!g_ota_active || g_ota_busy || g_ota_next_off != g_ota_total_len) {
            j6_proto_reply(cmd, seq, STATUS_ERR_STATE, NULL, 0);
            break;
        }
        g_ota_busy = 1; g_ota_flush_cmd = cmd; g_ota_flush_seq = seq;
        if (!g_ota_verify_timer) g_ota_verify_timer = sys_timeout_add(NULL, j6_ota_verify_cb, 10);
        break;
    }

    case CMD_OTA_APPLY: {
        if (!g_ota_active || !g_ota_verified || plen < 4 || rd_u32(pl) != 0xA55A1234UL) {
            j6_proto_reply(cmd, seq, STATUS_ERR_STATE, NULL, 0);
            break;
        }
        if (get_vbat_value() < J6_OTA_MIN_VBAT_10MV) {
            j6_proto_reply(cmd, seq, STATUS_ERR_VBAT, NULL, 0);
            break;
        }
        j6_proto_reply(cmd, seq, STATUS_OK, NULL, 0);
        j6_led_stop_periodic();
        j6_led_drive(0);
        if (g_red_timer) { sys_timeout_del(g_red_timer); g_red_timer = 0; }
        j6_red_led_drive(0);
        if (!g_ota_apply_timer) g_ota_apply_timer = sys_timeout_add(NULL, j6_ota_apply_timer_cb, 300);
        break;
    }

    default:
        j6_proto_reply(cmd, seq, STATUS_ERR_STATE, NULL, 0);
        break;
    }
}

__attribute__((noinline))
void ble_hid_transfer_channel_recieve(u8 *packet, u16 size)
{
    j6_proto_handle(packet, size, 0);
}

/* ========================================================================== */
/* Init                                                                       */
/* ========================================================================== */
void j6_cfw_init(void)
{
    j6_name_load();
    j6_cfg_load();
    j6_tuning_load();
    j6_apply_gpio_matrix();
    j6_cfg_apply_tx_power();
    le_hogp_regiest_get_battery(get_vbat_percent);

    g_last_boot_wake_key = j6_get_boot_wake_key();
    j6_clear_boot_wake_key();
    if (g_last_boot_wake_key < J6_KEY_COUNT && g_cfg.pwr.wake_and_send) {
        g_pending_wake_key = g_last_boot_wake_key;
        g_wake_expire_timer = sys_timeout_add(NULL, j6_wake_expire_cb, 5000);
    }

    g_arm_timer = sys_timeout_add(NULL, j6_arm_power_key_cb, 3000);
    j6_combo_sync_timer();
    j6_qdec_sync_timer();

    if ((get_charge_online_flag() || get_ldo5v_online_hw()) && g_last_boot_wake_key == 0xFF) {
        g_charge_only_mode = 1;
        g_charging = 1;
        j6_led_drive(0);
        j6_red_led_drive((g_cfg.pwr.led_flags & J6_LFLAG_CHARGE) ? 1 : 0);
        j6_usb_try_start();
    } else {
        j6_sleep_timer_restart();
        j6_led_blink(1, 300, 80, J6_LFLAG_WAKE);
        j6_led_update_mode();

        if (get_charge_online_flag() || get_ldo5v_online_hw()) {
            g_charging = 1;
            j6_red_led_drive((g_cfg.pwr.led_flags & J6_LFLAG_CHARGE) ? 1 : 0);
            j6_usb_try_start();
        } else if ((get_vbat_value() * 10) <= g_cfg.pwr.low_bat_mv) {
            j6_red_led_blink(2, 120, 120, J6_LFLAG_LOW_BAT);
        }
    }
}

#endif /* CONFIG_BOARD_AC6323A_J6 */
