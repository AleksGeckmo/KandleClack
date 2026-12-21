#include "app_config.h"

#ifdef CONFIG_BOARD_AC6323A_J6

#include "system/includes.h"
#include "app_power_manage.h"
#include "btcontroller_modules.h"
#include "user_cfg_id.h"
#include "j6_cfw.h"

/* External hooks from SDK / ble_hogp.c / app_keyboard.c / board_ac6323a_j6.c */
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
extern void le_hogp_regiest_get_battery(u8 (*get_battery_cbk)(void));
extern u8   get_charge_online_flag(void);
extern u8   get_ldo5v_online_hw(void);

/* Flash routines (verified in sdk.elf) */
extern int  norflash_erase(u32 cmd, u32 addr);
extern int  norflash_write(void *device, void *buf, u32 len, u32 offset);
extern int  norflash_origin_read(u8 *buf, u32 offset, u32 len);

#define J6_NORFLASH_ERASE_SECTOR_CMD   200

/* HID Keyboard usages */
#define HID_KEY_RIGHT   0x4F
#define HID_KEY_LEFT    0x50
#define HID_KEY_DOWN    0x51
#define HID_KEY_UP      0x52
#define HID_KEY_ENTER   0x28
#define HID_KEY_SPACE   0x2C

/* AE41/AE42 Binary Protocol Commands */
#define CMD_GET_INFO    0x01
#define CMD_GET_CFG     0x02
#define CMD_SET_CFG     0x03
#define CMD_RESET_CFG   0x04
#define CMD_CTRL        0x05

#define CMD_OTA_BEGIN   0x10
#define CMD_OTA_DATA    0x11
#define CMD_OTA_VERIFY  0x12
#define CMD_OTA_APPLY   0x13

#define STATUS_OK           0x00
#define STATUS_ERR_LEN      0x01
#define STATUS_ERR_PARAM    0x02
#define STATUS_ERR_STATE    0x03
#define STATUS_ERR_VBAT     0x04
#define STATUS_ERR_FLASH    0x05
#define STATUS_ERR_CRC      0x06

/* Config Mode timeout (3 minutes) */
#define J6_CFG_MODE_TIMEOUT_MS  (180 * 1000)

/* -------------------------------------------------------------------------- */
/* State                                                                      */
/* -------------------------------------------------------------------------- */
static j6_cfg_t g_cfg;

static volatile u8 g_power_key_armed = 0;
static u16 g_arm_timer = 0;
static u16 g_sleep_timer = 0;
static u16 g_cfg_mode_timer = 0;
static u16 g_wake_expire_timer = 0;
static u16 g_wake_send_timer = 0;
static u16 g_ota_apply_timer = 0;
static u16 g_manual_sleep_timer = 0;
static u8  g_charging = 0;
static u16 g_red_timer = 0;
static u8  g_red_blinks_left = 0;
static u8  g_red_state = 0;
static u16 g_red_on_ms = 120;
static u16 g_red_off_ms = 120;

static u8  g_pending_wake_key = 0xFF;
static u8  g_last_boot_wake_key = 0xFF;
static u8  g_long_fired[6] = {0};

/* Side power triple-click tracker */
static u8  g_pwr_click_cnt = 0;
static u16 g_pwr_click_timer = 0;

/* Dual-button (Left + Right) hold-to-sleep tracker */
#define J6_DUAL_PWR_POLL_MS     50
#define J6_DUAL_PWR_HOLD_TICKS  30  /* 30 * 50 ms = 1.5 s hold */
static u16 g_dual_pwr_timer = 0;
static u8  g_dual_pwr_ticks = 0;
static u8  g_dual_pwr_active = 0;
static u8  g_dual_pwr_fired = 0;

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

/* Static buffers (keeps btstack ATT callback stack frame tiny!) */
static u8  g_ota_page_buf[256];
static u8  g_proto_rsp[60];
static u8  g_verify_buf[256];
static j6_cfg_t g_tmp_cfg;

/* -------------------------------------------------------------------------- */
/* Low-power LED feedback (hi-Z when off so idle draw is 0 uA)                */
/* Uses stock-verified PB5 (active-HIGH with high-drive); never touches PB4.  */
/* -------------------------------------------------------------------------- */
#define J6_LED_PIN  IO_PORTB_05
#define J6_LED2_PIN IO_PORTB_06
static u16 g_led_timer = 0;
static u16 g_led_idle_timer = 0;
static u8  g_led_blinks_left = 0;
static u8  g_led_state = 0;
static u16 g_led_on_ms = 70;
static u16 g_led_off_ms = 80;
static u16 g_led_probe_timer = 0;

static void j6_led_drive(u8 on)
{
    gpio_set_pull_up(J6_LED_PIN, 0);
    gpio_set_pull_down(J6_LED_PIN, 0);
    if (on) {
        gpio_set_hd0(J6_LED_PIN, 1);
        gpio_direction_output(J6_LED_PIN, 1);
    } else {
        gpio_direction_output(J6_LED_PIN, 0);
        gpio_set_hd0(J6_LED_PIN, 0);
    }
    g_led_state = on ? 1 : 0;
}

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

static void j6_led_blink(u8 count, u16 on_ms, u16 off_ms)
{
    if (count == 0) {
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

static void j6_red_led_drive(u8 on)
{
    gpio_set_pull_up(J6_LED2_PIN, 0);
    gpio_set_pull_down(J6_LED2_PIN, 0);
    if (on) {
        gpio_set_hd0(J6_LED2_PIN, 1);
        gpio_direction_output(J6_LED2_PIN, 1);
    } else {
        gpio_direction_output(J6_LED2_PIN, 0);
        gpio_set_hd0(J6_LED2_PIN, 0);
    }
    g_red_state = on ? 1 : 0;
}

static void j6_red_led_step_cb(void *priv)
{
    g_red_timer = 0;
    if (g_charging) {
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

static void j6_red_led_blink(u8 count, u16 on_ms, u16 off_ms)
{
    if (count == 0 || g_charging) {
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
    if (g_ota_active) {
        return;
    }
    if (j6_ble_is_config_mode()) {
        j6_led_blink(2, 70, 100);
    } else if (!ble_hid_is_connected()) {
        j6_led_blink(1, 70, 80);
    } else {
        j6_led_stop_periodic();
    }
}

static void j6_led_update_mode(void)
{
    j6_led_stop_periodic();
    if (j6_ble_is_config_mode()) {
        g_led_idle_timer = sys_timer_add(NULL, j6_led_periodic_cb, 2500);
    } else if (!ble_hid_is_connected()) {
        g_led_idle_timer = sys_timer_add(NULL, j6_led_periodic_cb, 2000);
    }
}

static void j6_led_probe_off_cb(void *priv)
{
    g_led_probe_timer = 0;
    j6_led_drive(0);
    gpio_set_pull_up(J6_LED2_PIN, 0);
    gpio_set_pull_down(J6_LED2_PIN, 0);
    gpio_direction_output(J6_LED2_PIN, 0);
    gpio_set_hd0(J6_LED2_PIN, 0);
    gpio_set_direction(J6_LED2_PIN, 1);
}

static void j6_led_probe_pin(u8 pin, u8 level)
{
    if (pin != J6_LED_PIN && pin != J6_LED2_PIN) {
        return;
    }
    if (g_led_timer) {
        sys_timeout_del(g_led_timer);
        g_led_timer = 0;
    }
    if (g_led_probe_timer) {
        sys_timeout_del(g_led_probe_timer);
        g_led_probe_timer = 0;
    }
    j6_led_drive(0);
    gpio_set_pull_up(J6_LED2_PIN, 0);
    gpio_set_pull_down(J6_LED2_PIN, 0);
    gpio_direction_output(J6_LED2_PIN, 0);
    gpio_set_hd0(J6_LED2_PIN, 0);
    gpio_set_direction(J6_LED2_PIN, 1);
    gpio_set_hd0(pin, 1);
    gpio_direction_output(pin, level ? 1 : 0);
    g_led_probe_timer = sys_timeout_add(NULL, j6_led_probe_off_cb, 300);
}

/* -------------------------------------------------------------------------- */
/* Checksums                                                                  */
/* -------------------------------------------------------------------------- */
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

/* -------------------------------------------------------------------------- */
/* Little-endian helpers                                                      */
/* -------------------------------------------------------------------------- */
static u16 rd_u16(const u8 *p)
{
    return (u16)p[0] | ((u16)p[1] << 8);
}

static u32 rd_u32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static void wr_u16(u8 *p, u16 v)
{
    p[0] = (u8)(v & 0xFF);
    p[1] = (u8)((v >> 8) & 0xFF);
}

static void wr_u32(u8 *p, u32 v)
{
    p[0] = (u8)(v & 0xFF);
    p[1] = (u8)((v >> 8) & 0xFF);
    p[2] = (u8)((v >> 16) & 0xFF);
    p[3] = (u8)((v >> 24) & 0xFF);
}

/* -------------------------------------------------------------------------- */
/* Configuration load/save/apply                                              */
/* -------------------------------------------------------------------------- */
static void j6_cfg_set_defaults(j6_cfg_t *c)
{
    memset(c, 0, sizeof(*c));
    c->magic             = J6_CFG_MAGIC;
    c->version           = J6_CFG_VERSION;
    c->short_key[0]      = HID_KEY_UP;     /* K0: PB7 */
    c->short_key[1]      = HID_KEY_DOWN;   /* K1: PA7 */
    c->short_key[2]      = HID_KEY_LEFT;   /* K2: PA8 */
    c->short_key[3]      = HID_KEY_RIGHT;  /* K3: PA0 */
    c->short_key[4]      = HID_KEY_ENTER;  /* K4: PA1 */
    c->short_key[5]      = HID_KEY_SPACE;  /* K5: PA2 */
    c->idle_sleep_sec    = 900;            /* 15 min connected idle */
    c->disconn_sleep_sec = 120;            /* 120 s (2 min) disconnected */
    c->wake_and_send     = 1;              /* send waking button press after reconnect */
    c->tx_power          = 3;              /* low-med TX power for close-range Kindle case */
    c->flags             = 0;
    c->crc16             = j6_crc16((const u8 *)c, sizeof(*c) - 2);
}

static void j6_cfg_apply_tx_power(void)
{
    u8 p = g_cfg.tx_power;
    if (p > 10) {
        p = 10;
    }
    bt_max_pwr_set(p, p, p, p);
}

static void j6_cfg_load(void)
{
    j6_cfg_t tmp;
    int ret = syscfg_read(CFG_J6_CFW_CONFIG, (u8 *)&tmp, sizeof(tmp));
    if (ret == sizeof(tmp) &&
        tmp.magic == J6_CFG_MAGIC &&
        tmp.version == J6_CFG_VERSION &&
        tmp.crc16 == j6_crc16((const u8 *)&tmp, sizeof(tmp) - 2)) {
        memcpy(&g_cfg, &tmp, sizeof(g_cfg));
    } else {
        j6_cfg_set_defaults(&g_cfg);
        syscfg_write(CFG_J6_CFW_CONFIG, (u8 *)&g_cfg, sizeof(g_cfg));
    }
}

static void j6_cfg_save(void)
{
    g_cfg.magic   = J6_CFG_MAGIC;
    g_cfg.version = J6_CFG_VERSION;
    g_cfg.crc16   = j6_crc16((const u8 *)&g_cfg, sizeof(g_cfg) - 2);
    syscfg_write(CFG_J6_CFW_CONFIG, (u8 *)&g_cfg, sizeof(g_cfg));
}

/* -------------------------------------------------------------------------- */
/* Sleep & Config-mode timers                                                 */
/* -------------------------------------------------------------------------- */
static void j6_sleep_timer_cb(void *priv)
{
    g_sleep_timer = 0;
    if (j6_ble_is_config_mode() || g_ota_active || g_charging) {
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
    if (j6_ble_is_config_mode() || g_ota_active || g_charging) {
        return;
    }
    u32 sec = ble_hid_is_connected() ? g_cfg.idle_sleep_sec : g_cfg.disconn_sleep_sec;
    if (sec > 0) {
        g_sleep_timer = sys_timeout_add(NULL, j6_sleep_timer_cb, sec * 1000UL);
    }
}

void j6_on_charge_state(u8 charging)
{
    g_charging = charging ? 1 : 0;
    if (g_red_timer) {
        sys_timeout_del(g_red_timer);
        g_red_timer = 0;
    }
    j6_red_led_drive(g_charging);
    if (g_charging) {
        if (g_sleep_timer) {
            sys_timeout_del(g_sleep_timer);
            g_sleep_timer = 0;
        }
    } else {
        j6_sleep_timer_restart();
    }
}

static void j6_cfg_mode_timeout_cb(void *priv)
{
    g_cfg_mode_timer = 0;
    if (g_ota_active) {
        /* Extend while OTA is actively transferring */
        g_cfg_mode_timer = sys_timeout_add(NULL, j6_cfg_mode_timeout_cb, 60 * 1000UL);
        return;
    }
    j6_ble_enter_config_mode(0);
    j6_sleep_timer_restart();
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
    g_cfg_mode_timer = sys_timeout_add(NULL, j6_cfg_mode_timeout_cb, J6_CFG_MODE_TIMEOUT_MS);
    j6_led_blink(3, 70, 80);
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

/* -------------------------------------------------------------------------- */
/* HID key sending & Wake-and-Send                                            */
/* -------------------------------------------------------------------------- */
static void j6_send_hid_key(u8 usage, u8 mod)
{
    if (usage == 0 && mod == 0) {
        return;
    }
    if (!ble_hid_is_connected() || j6_ble_is_config_mode()) {
        return;
    }
    u8 press[8]   = {mod, 0, usage, 0, 0, 0, 0, 0};
    u8 release[8] = {0};
    ble_hid_data_send(1, press, sizeof(press));
    ble_hid_data_send(1, release, sizeof(release));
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
    if (k < 6) {
        j6_send_hid_key(g_cfg.short_key[k], g_cfg.short_mod[k]);
    }
}

void j6_on_ble_connected(void)
{
    j6_sleep_timer_restart();
    j6_led_update_mode();
    if (!j6_ble_is_config_mode()) {
        j6_led_blink(1, 150, 60);
    }
}

void j6_on_ble_disconnected(void)
{
    if (g_ota_active) {
        g_ota_active = 0;
    }
    j6_sleep_timer_restart();
    j6_led_update_mode();
}

void j6_on_hid_ready(void)
{
    if (g_pending_wake_key < 6 && g_cfg.wake_and_send && !j6_ble_is_config_mode()) {
        if (g_wake_send_timer) {
            sys_timeout_del(g_wake_send_timer);
        }
        /* Brief settle delay so Kindle HID driver is listening before sending the wake key */
        g_wake_send_timer = sys_timeout_add(NULL, j6_wake_send_cb, 150);
    }
}

/* -------------------------------------------------------------------------- */
/* Button handling                                                            */
/* -------------------------------------------------------------------------- */
static void j6_arm_power_key_cb(void *priv)
{
    g_arm_timer = 0;
    g_power_key_armed = 1;
}

static void j6_pwr_click_reset_cb(void *priv)
{
    g_pwr_click_timer = 0;
    g_pwr_click_cnt = 0;
}

static void j6_manual_sleep_cb(void *priv)
{
    g_manual_sleep_timer = 0;
    hidkey_power_event_to_user(POWER_EVENT_POWER_SOFTOFF);
}

static void j6_trigger_manual_sleep(void)
{
    if (!g_manual_sleep_timer) {
        j6_led_stop_periodic();
        j6_led_blink(1, 450, 50);
        g_manual_sleep_timer = sys_timeout_add(NULL, j6_manual_sleep_cb, 500);
    }
}

/* Poll raw Left (PA8) + Right (PA0) GPIOs so holding both acts as the power button.
 * Independent of iokey's single-key state machine and works even with MULT_KEY_ENABLE disabled.
 */
static void j6_dual_pwr_poll_cb(void *priv)
{
    u8 left_down  = (gpio_read(TCFG_IOKEY_K2_PORT) == 0);
    u8 right_down = (gpio_read(TCFG_IOKEY_K3_PORT) == 0);

    if (left_down && right_down) {
        g_dual_pwr_active = 1;
        if (g_pending_wake_key < 6) {
            g_pending_wake_key = 0xFF;
            if (g_wake_expire_timer) {
                sys_timeout_del(g_wake_expire_timer);
                g_wake_expire_timer = 0;
            }
            if (g_wake_send_timer) {
                sys_timeout_del(g_wake_send_timer);
                g_wake_send_timer = 0;
            }
        }
        if (!g_power_key_armed || g_ota_active || g_manual_sleep_timer) {
            return;
        }
        if (g_dual_pwr_ticks < 255) {
            g_dual_pwr_ticks++;
        }
        if (g_dual_pwr_ticks >= J6_DUAL_PWR_HOLD_TICKS && !g_dual_pwr_fired) {
            g_dual_pwr_fired = 1;
            j6_trigger_manual_sleep();
        }
    } else {
        g_dual_pwr_ticks = 0;
        if (!left_down && !right_down) {
            g_dual_pwr_active = 0;
            g_dual_pwr_fired = 0;
        }
    }
}

void j6_cfw_handle_key(u8 key_type, u8 key_value)
{
    key_value &= 0x7F;
    j6_sleep_timer_restart();

    /* Swallow Left/Right events while both buttons are held or releasing from a dual-hold */
    if ((key_value == 2 || key_value == 3) && (g_dual_pwr_active || g_dual_pwr_fired)) {
        return;
    }

    if (key_value == 6) {
        /* Side Power (PA9):
         *  - Ignore the initial hold that woke/powered on the remote until released once (or 3 s).
         *  - Long press (armed): deep soft-off.
         *  - Triple click (or 3 quick clicks): toggle 3-min PC Config / OTA Mode.
         */
        if (!g_power_key_armed) {
            if (key_type == KEY_EVENT_UP || key_type == KEY_EVENT_CLICK) {
                g_power_key_armed = 1;
            }
            return;
        }
        if (key_type == KEY_EVENT_LONG) {
            j6_trigger_manual_sleep();
            return;
        }
        if (key_type == KEY_EVENT_TRIPLE_CLICK) {
            g_pwr_click_cnt = 0;
            if (g_pwr_click_timer) {
                sys_timeout_del(g_pwr_click_timer);
                g_pwr_click_timer = 0;
            }
            if (j6_ble_is_config_mode()) {
                j6_exit_cfg_mode();
            } else {
                j6_enter_cfg_mode_timed();
            }
            return;
        }
        if (key_type == KEY_EVENT_CLICK) {
            g_pwr_click_cnt++;
            if (g_pwr_click_timer) {
                sys_timeout_del(g_pwr_click_timer);
            }
            if (g_pwr_click_cnt >= 3) {
                g_pwr_click_cnt = 0;
                g_pwr_click_timer = 0;
                if (j6_ble_is_config_mode()) {
                    j6_exit_cfg_mode();
                } else {
                    j6_enter_cfg_mode_timed();
                }
            } else {
                g_pwr_click_timer = sys_timeout_add(NULL, j6_pwr_click_reset_cb, 1200);
            }
        }
        return;
    }

    if (key_value >= 6) {
        return;
    }

    /* User pressed another button; cancel stale wake key if any */
    if (g_pending_wake_key < 6) {
        g_pending_wake_key = 0xFF;
        if (g_wake_expire_timer) {
            sys_timeout_del(g_wake_expire_timer);
            g_wake_expire_timer = 0;
        }
        if (g_wake_send_timer) {
            sys_timeout_del(g_wake_send_timer);
            g_wake_send_timer = 0;
        }
    }

    if (g_cfg.long_key[key_value] == 0) {
        /* No long-press mapped on this button: fire immediately on click/double/triple */
        if (key_type == KEY_EVENT_CLICK ||
            key_type == KEY_EVENT_DOUBLE_CLICK ||
            key_type == KEY_EVENT_TRIPLE_CLICK) {
            j6_send_hid_key(g_cfg.short_key[key_value], g_cfg.short_mod[key_value]);
        }
        return;
    }

    /* Long-press IS mapped on this button */
    if (key_type == KEY_EVENT_LONG) {
        g_long_fired[key_value] = 1;
        j6_send_hid_key(g_cfg.long_key[key_value], g_cfg.long_mod[key_value]);
    } else if (key_type == KEY_EVENT_HOLD && (g_cfg.flags & J6_FLAG_LONG_REPEAT)) {
        j6_send_hid_key(g_cfg.long_key[key_value], g_cfg.long_mod[key_value]);
    } else if (key_type == KEY_EVENT_UP) {
        if (g_long_fired[key_value]) {
            g_long_fired[key_value] = 0;
        }
    } else if (key_type == KEY_EVENT_CLICK ||
               key_type == KEY_EVENT_DOUBLE_CLICK ||
               key_type == KEY_EVENT_TRIPLE_CLICK) {
        j6_send_hid_key(g_cfg.short_key[key_value], g_cfg.short_mod[key_value]);
    }
}

/* -------------------------------------------------------------------------- */
/* 100% RAM-RESIDENT SPI0 FLASH COPIER (ZERO XIP FLASH CALLS!)                */
/* Verified register addresses from cpu/bd19/tools/sdk.elf disassembly.       */
/* -------------------------------------------------------------------------- */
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
#define BD19_WDT_CLR_ADDR   0x106F3CUL /* MaskROM wdt_clr */

static RAM_CODE void j6_ram_cs_low(void)
{
    REG32(BD19_PORTD_OUT) &= ~8UL;
    REG32(BD19_PORTD_DIR) &= ~8UL;
}

static RAM_CODE void j6_ram_cs_high(void)
{
    REG32(BD19_PORTD_OUT) |= 8UL;
    REG32(BD19_PORTD_DIR) &= ~8UL;
}

static RAM_CODE void j6_ram_spi_tx(u8 b)
{
    REG32(BD19_SPI0_CON) |= 8UL;
    REG32(BD19_SPI0_CON) &= ~4096UL;
    REG32(BD19_SPI0_BUF) = b;
    asm volatile("csync");
    while ((short)REG32(BD19_SPI0_CON) >= 0) {
    }
    REG32(BD19_SPI0_CON) |= 16384UL;
}

static RAM_CODE u8 j6_ram_spi_rx(void)
{
    REG32(BD19_SPI0_CON) |= 8UL;
    REG32(BD19_SPI0_CON) |= 4096UL;
    REG32(BD19_SPI0_BUF) = 0xFF;
    asm volatile("csync");
    while ((short)REG32(BD19_SPI0_CON) >= 0) {
    }
    REG32(BD19_SPI0_CON) |= 16384UL;
    return (u8)REG32(BD19_SPI0_BUF);
}

static RAM_CODE void j6_ram_send_addr(u32 addr)
{
    j6_ram_spi_tx((u8)((addr >> 16) & 0xFF));
    j6_ram_spi_tx((u8)((addr >> 8) & 0xFF));
    j6_ram_spi_tx((u8)(addr & 0xFF));
}

static RAM_CODE void j6_ram_wdt_kick(void)
{
    ((void (*)(void))BD19_WDT_CLR_ADDR)();
}

static RAM_CODE void j6_ram_wait_wip(void)
{
    while (1) {
        j6_ram_wdt_kick();
        j6_ram_cs_low();
        j6_ram_spi_tx(0x05); /* RDSR */
        u8 sr = j6_ram_spi_rx();
        j6_ram_cs_high();
        if ((sr & 0x01) == 0) {
            break;
        }
    }
}

static RAM_CODE void j6_ram_wren(void)
{
    j6_ram_cs_low();
    j6_ram_spi_tx(0x06); /* WREN */
    j6_ram_cs_high();
}

RAM_CODE void j6_ota_apply_ram(u32 copy_len)
{
    /* Hard safety clamp: never touch VM (0x30000+) or key_mac (0x3F000+) */
    if (copy_len == 0 || copy_len > J6_OTA_MAX_SIZE) {
        REG8(BD19_P33_RESET_REG) |= 0x30;
        while (1) {
        }
    }
    u32 aligned = (copy_len + 4095UL) & ~4095UL;
    if (aligned > J6_OTA_MAX_SIZE) {
        aligned = J6_OTA_MAX_SIZE;
    }

    /* Disable all interrupts permanently until hardware reset */
    asm volatile("cli; csync");
    j6_ram_wdt_kick();

    /* Suspend SFC cleanly (exact sequence from enter_spi_code / sfc_suspend) */
    while ((int)REG32(BD19_ICACHE_BUSY) >= 0) {
    }
    asm volatile("csync");
    while ((int)REG32(BD19_DCACHE_BUSY) >= 0) {
    }
    while ((int)REG32(BD19_SFC_CON) < 0) {
    }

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

    /* Exit flash continuous read mode */
    j6_ram_cs_low();
    j6_ram_spi_tx(0xFF);
    j6_ram_spi_tx(0xFF);
    j6_ram_spi_tx(0xFF);
    j6_ram_spi_tx(0xFF);
    j6_ram_cs_high();

    /* Clear any status-register write-protect bits */
    j6_ram_wren();
    j6_ram_cs_low();
    j6_ram_spi_tx(0x01); /* WRSR */
    j6_ram_spi_tx(0x00);
    j6_ram_cs_high();
    j6_ram_wait_wip();

    /* Copy staged image from 0x42000+ to 0x02000+, erasing 4 KB sectors and copying 256 B pages */
    for (u32 off = 0; off < aligned; off += 4096UL) {
        j6_ram_wdt_kick();

        /* Erase target 4 KB sector */
        j6_ram_wren();
        j6_ram_cs_low();
        j6_ram_spi_tx(0x20); /* SE (4 KB) */
        j6_ram_send_addr(J6_APP_FLASH_BASE + off);
        j6_ram_cs_high();
        j6_ram_wait_wip();

        /* Read & program 16 x 256-byte pages (staging and target never overlap) */
        for (u32 p = 0; p < 4096UL; p += 256UL) {
            j6_ram_cs_low();
            j6_ram_spi_tx(0x03); /* READ */
            j6_ram_send_addr(J6_OTA_STAGE_BASE + off + p);
            for (u32 i = 0; i < 256UL; i++) {
                g_ota_page_buf[i] = j6_ram_spi_rx();
            }
            j6_ram_cs_high();

            j6_ram_wren();
            j6_ram_cs_low();
            j6_ram_spi_tx(0x02); /* PP */
            j6_ram_send_addr(J6_APP_FLASH_BASE + off + p);
            for (u32 i = 0; i < 256UL; i++) {
                j6_ram_spi_tx(g_ota_page_buf[i]);
            }
            j6_ram_cs_high();
            j6_ram_wait_wip();
        }
    }

    /* Hardware soft reset into the newly installed firmware */
    REG8(BD19_P33_RESET_REG) |= 0x30;
    while (1) {
    }
}

static void j6_ota_apply_timer_cb(void *priv)
{
    g_ota_apply_timer = 0;
    j6_ota_apply_ram(g_ota_total_len);
}

/* -------------------------------------------------------------------------- */
/* AE41/AE42 Wireless Config & OTA Protocol Handler                           */
/* -------------------------------------------------------------------------- */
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
    ble_hid_transfer_channel_send(g_proto_rsp, (u16)(3 + plen));
}

/* Deferred 256 B page write (+ 4 KB sector erase on 4 KB boundary), NEVER inside btstack callback! */
static void j6_ota_flush_page_cb(void *priv)
{
    g_ota_flush_timer = 0;
    u8 cmd = g_ota_flush_cmd;
    u8 seq = g_ota_flush_seq;
    if (!g_ota_active) {
        g_ota_busy = 0;
        return;
    }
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

/* Deferred full-image CRC32 readback verify (runs on timer context, kicks WDT) */
static void j6_ota_verify_cb(void *priv)
{
    g_ota_verify_timer = 0;
    u8 cmd = g_ota_flush_cmd;
    u8 seq = g_ota_flush_seq;
    if (!g_ota_active || g_ota_next_off != g_ota_total_len) {
        g_ota_busy = 0;
        j6_proto_reply(cmd, seq, STATUS_ERR_STATE, NULL, 0);
        return;
    }
    u32 crc = 0xFFFFFFFFUL;
    for (u32 off = 0; off < g_ota_total_len; off += sizeof(g_verify_buf)) {
        if ((off & 0xFFFUL) == 0) {
            wdt_clear();
        }
        u32 chunk = g_ota_total_len - off;
        if (chunk > sizeof(g_verify_buf)) {
            chunk = sizeof(g_verify_buf);
        }
        norflash_origin_read(g_verify_buf, J6_OTA_STAGE_BASE + off, chunk);
        crc = j6_crc32_update(crc, g_verify_buf, chunk);
    }
    crc ^= 0xFFFFFFFFUL;
    g_ota_busy = 0;
    u8 rsp[4];
    wr_u32(rsp, crc);
    if (crc == g_ota_expected_crc) {
        g_ota_verified = 1;
        j6_proto_reply(cmd, seq, STATUS_OK, rsp, sizeof(rsp));
    } else {
        g_ota_verified = 0;
        j6_proto_reply(cmd, seq, STATUS_ERR_CRC, rsp, sizeof(rsp));
    }
}

__attribute__((noinline))
void ble_hid_transfer_channel_recieve(u8 *packet, u16 size)
{
    if (!packet || size < 2) {
        return;
    }
    u8 cmd = packet[0];
    u8 seq = packet[1];
    const u8 *pl = &packet[2];
    u16 plen = size - 2;

    switch (cmd) {
    case CMD_GET_INFO: {
        u8 rsp[14];
        rsp[0] = J6_CFW_VER_MAJOR;
        rsp[1] = J6_CFW_VER_MINOR;
        rsp[2] = J6_CFW_VER_PATCH;
        wr_u16(&rsp[3], get_vbat_value() * 10); /* mV */
        rsp[5] = get_vbat_percent();
        rsp[6] = g_last_boot_wake_key;
        rsp[7] = j6_ble_is_config_mode();
        wr_u32(&rsp[8], J6_OTA_MAX_SIZE);
        rsp[12] = g_ota_active;
        rsp[13] = g_ota_verified;
        j6_proto_reply(cmd, seq, STATUS_OK, rsp, sizeof(rsp));
        break;
    }

    case CMD_GET_CFG:
        j6_proto_reply(cmd, seq, STATUS_OK, (const u8 *)&g_cfg, sizeof(g_cfg));
        break;

    case CMD_SET_CFG: {
        if (plen != sizeof(j6_cfg_t)) {
            j6_proto_reply(cmd, seq, STATUS_ERR_LEN, NULL, 0);
            break;
        }
        memcpy(&g_tmp_cfg, pl, sizeof(g_tmp_cfg));
        if (g_tmp_cfg.magic != J6_CFG_MAGIC || g_tmp_cfg.version != J6_CFG_VERSION || g_tmp_cfg.tx_power > 10) {
            j6_proto_reply(cmd, seq, STATUS_ERR_PARAM, NULL, 0);
            break;
        }
        memcpy(&g_cfg, &g_tmp_cfg, sizeof(g_cfg));
        j6_cfg_save();
        j6_cfg_apply_tx_power();
        j6_sleep_timer_restart();
        j6_proto_reply(cmd, seq, STATUS_OK, NULL, 0);
        break;
    }

    case CMD_RESET_CFG:
        j6_cfg_set_defaults(&g_cfg);
        j6_cfg_save();
        j6_cfg_apply_tx_power();
        j6_sleep_timer_restart();
        j6_proto_reply(cmd, seq, STATUS_OK, (const u8 *)&g_cfg, sizeof(g_cfg));
        break;

    case CMD_CTRL: {
        if (plen < 1) {
            j6_proto_reply(cmd, seq, STATUS_ERR_LEN, NULL, 0);
            break;
        }
        u8 sub = pl[0];
        j6_proto_reply(cmd, seq, STATUS_OK, NULL, 0);
        if (sub == 1) {
            cpu_reset();
        } else if (sub == 2) {
            hidkey_power_event_to_user(POWER_EVENT_POWER_SOFTOFF);
        } else if (sub == 3) {
            j6_exit_cfg_mode();
        } else if (sub == 4) {
            j6_ble_clear_bond();
            j6_led_update_mode();
        } else if (sub == 12 || sub == 13) {
            /* LED pin probe: 12/13=PB5 H/L */
            j6_led_probe_pin(J6_LED_PIN, (u8)(sub == 12));
        } else if (sub == 14 || sub == 15) {
            /* LED pin probe: 14/15=PB6 H/L */
            j6_led_probe_pin(J6_LED2_PIN, (u8)(sub == 14));
        }
        break;
    }

    case CMD_OTA_BEGIN: {
        if (plen < 12 || memcmp(pl, "J6OT", 4) != 0) {
            j6_proto_reply(cmd, seq, STATUS_ERR_PARAM, NULL, 0);
            break;
        }
        u32 total = rd_u32(&pl[4]);
        u32 crc32 = rd_u32(&pl[8]);
        if (total == 0 || total > J6_OTA_MAX_SIZE) {
            j6_proto_reply(cmd, seq, STATUS_ERR_PARAM, NULL, 0);
            break;
        }
        if (get_vbat_value() < J6_OTA_MIN_VBAT_10MV) {
            j6_proto_reply(cmd, seq, STATUS_ERR_VBAT, NULL, 0);
            break;
        }
        g_ota_total_len    = total;
        g_ota_expected_crc = crc32;
        g_ota_next_off     = 0;
        g_ota_page_base    = 0;
        g_ota_page_fill    = 0;
        g_ota_busy         = 0;
        g_ota_verified     = 0;
        g_ota_active       = 1;
        j6_ble_set_ota_fast_mode(1);
        if (g_sleep_timer) {
            sys_timeout_del(g_sleep_timer);
            g_sleep_timer = 0;
        }
        u8 rsp[4];
        wr_u32(rsp, 0);
        j6_proto_reply(cmd, seq, STATUS_OK, rsp, sizeof(rsp));
        break;
    }

    case CMD_OTA_DATA: {
        if (!g_ota_active || g_ota_busy || plen < 5) {
            j6_proto_reply(cmd, seq, STATUS_ERR_STATE, NULL, 0);
            break;
        }
        u32 off = rd_u32(&pl[0]);
        u32 dlen = plen - 4;
        if (off != g_ota_next_off || dlen > 48 || (off + dlen) > g_ota_total_len ||
            off < g_ota_page_base || (off - g_ota_page_base + dlen) > 256UL) {
            u8 rsp[4];
            wr_u32(rsp, g_ota_next_off);
            j6_proto_reply(cmd, seq, STATUS_ERR_PARAM, rsp, sizeof(rsp));
            break;
        }
        memcpy(&g_ota_page_buf[off - g_ota_page_base], &pl[4], dlen);
        g_ota_next_off += dlen;
        g_ota_page_fill += dlen;
        if (g_ota_page_fill == 256UL || g_ota_next_off == g_ota_total_len) {
            /* Flush complete 256 B page (or final partial page) outside btstack! */
            g_ota_busy = 1;
            g_ota_flush_cmd = cmd;
            g_ota_flush_seq = seq;
            if (!g_ota_flush_timer) {
                g_ota_flush_timer = sys_timeout_add(NULL, j6_ota_flush_page_cb, 10);
            }
        } else if (seq & 0x80) {
            u8 rsp[4];
            wr_u32(rsp, g_ota_next_off);
            j6_proto_reply(cmd, seq, STATUS_OK, rsp, sizeof(rsp));
        }
        break;
    }

    case CMD_OTA_VERIFY: {
        if (!g_ota_active || g_ota_busy || g_ota_next_off != g_ota_total_len) {
            j6_proto_reply(cmd, seq, STATUS_ERR_STATE, NULL, 0);
            break;
        }
        g_ota_busy = 1;
        g_ota_flush_cmd = cmd;
        g_ota_flush_seq = seq;
        if (!g_ota_verify_timer) {
            g_ota_verify_timer = sys_timeout_add(NULL, j6_ota_verify_cb, 10);
        }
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
        if (g_red_timer) {
            sys_timeout_del(g_red_timer);
            g_red_timer = 0;
        }
        j6_red_led_drive(0);
        if (!g_ota_apply_timer) {
            g_ota_apply_timer = sys_timeout_add(NULL, j6_ota_apply_timer_cb, 300);
        }
        break;
    }

    default:
        j6_proto_reply(cmd, seq, STATUS_ERR_PARAM, NULL, 0);
        break;
    }
}

/* -------------------------------------------------------------------------- */
/* Init                                                                       */
/* -------------------------------------------------------------------------- */
void j6_cfw_init(void)
{
    j6_cfg_load();
    j6_cfg_apply_tx_power();
    le_hogp_regiest_get_battery(get_vbat_percent);

    g_last_boot_wake_key = j6_get_boot_wake_key();
    j6_clear_boot_wake_key();
    if (g_last_boot_wake_key < 6 && g_cfg.wake_and_send) {
        g_pending_wake_key = g_last_boot_wake_key;
        g_wake_expire_timer = sys_timeout_add(NULL, j6_wake_expire_cb, 5000);
    }

    g_arm_timer = sys_timeout_add(NULL, j6_arm_power_key_cb, 3000);
    if (!g_dual_pwr_timer) {
        g_dual_pwr_timer = sys_timer_add(NULL, j6_dual_pwr_poll_cb, J6_DUAL_PWR_POLL_MS);
    }
    j6_sleep_timer_restart();
    j6_led_blink(1, 300, 80);
    j6_led_update_mode();
    if (get_charge_online_flag() || get_ldo5v_online_hw()) {
        j6_on_charge_state(1);
    } else if (get_vbat_percent() <= 20) {
        j6_red_led_blink(2, 120, 120);
    }
}

#endif /* CONFIG_BOARD_AC6323A_J6 */
