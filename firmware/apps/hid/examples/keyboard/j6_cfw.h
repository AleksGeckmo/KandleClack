#ifndef _J6_CFW_H_
#define _J6_CFW_H_

#include "typedef.h"

/* ========================================================================== */
/* KandleClack v2.0 — Universal Yiser-J6 (AC6323A QFN20) Platform Firmware    */
/* ========================================================================== */
#define J6_CFW_VER_MAJOR        2
#define J6_CFW_VER_MINOR        2
#define J6_CFW_VER_PATCH        6

#define J6_DEV_NAME_MAX         24

#define J6_CFG_V2_MAGIC         0x4A364332UL /* "J6C2" */
#define J6_CFG_V2_VERSION       2

/* Fixed flash geometry (identical to v1.0.7 — never touch bootloader/VM/key_mac/BTIF):
 *   0x00000 - 0x01FFF : stock flash header, uboot.boot, isd_config.ini (UNTOUCHED)
 *   0x02000 - 0x2EFFF : app area + cfg_tool.bin + p11_code.bin (max 0x2D000 = 180 KB)
 *   0x30000 - 0x3EFFF : VM settings & BLE bond (preserved across OTA!)
 *   0x3F000 - 0x3FFFF : key_mac / RF calibration (UNTOUCHED)
 *   0x40000 - 0x40FFF : BTIF reserved area (UNTOUCHED)
 *   0x42000 - 0x7FFFF : empty upper 248 KB used as OTA staging buffer
 */
#define J6_APP_FLASH_BASE       0x02000UL
#define J6_OTA_STAGE_BASE       0x42000UL
#define J6_OTA_MAX_SIZE         0x2D000UL /* 180 KB */
#define J6_OTA_MIN_VBAT_10MV    350       /* require >= 3.50 V to apply OTA */

/* Platform limits */
#define J6_PIN_COUNT            12  /* All 12 real AC6323A QFN20 GPIOs */
#define J6_KEY_COUNT            7   /* Stock keys K0..K6 (K6 = PA9 Side Power) */
#define J6_LAYER_COUNT          2   /* Layer 0 (default) + Layer 1 (toggle/momentary) */
#define J6_MAX_COMBOS           8   /* Up to 8 programmable multi-button chords */

/* -------------------------------------------------------------------------- */
/* Pin Index Map (All 12 AC6323A QFN20 GPIOs)                                 */
/*   0 : K0 / Down      (PB7, Pin 16, HV I/O)                                 */
/*   1 : K1 / Up        (PA7, Pin 10, Std I/O, ADC3, PWMCH1H, IIC_SCL_C)      */
/*   2 : K2 / Right     (PA8, Pin  9, Std I/O, ADC4, PWMCH1L, IIC_SDA_C)      */
/*   3 : K3 / Left      (PA0, Pin 15, HV I/O, PWMCH0H)                        */
/*   4 : K4 / Center    (PA1, Pin 14, Std I/O, Q-decoder0_0, ADC0, PWM0)      */
/*   5 : K5 / Power     (PA2, Pin 13, Std I/O, Q-decoder0_1, CAP3)            */
/*   6 : K6 / Btn 2     (PA9, Pin  5, HV I/O, 8s HW Reset, ADC8)              */
/*   7 : Blue LED       (PB5, Pin 18, HV I/O, PWMCH3L)                        */
/*   8 : Red LED        (PB6, Pin 17, Std I/O, ADC12)                         */
/*   9 : USB0DM / D-    (DM,  Pin 11, USB I/O, IIC_SDA_A, ADC11)              */
/*  10 : USB0DP / D+    (DP,  Pin 12, USB I/O, IIC_SCL_A, ADC10)              */
/*  11 : PB4 (QFN leg)  (PB4, Pin 19, Std I/O, Q-decoder2_0, ADC9, PWMCH3H)   */
/* -------------------------------------------------------------------------- */
enum {
    J6_PIN_K0_PB7 = 0,
    J6_PIN_K1_PA7 = 1,
    J6_PIN_K2_PA8 = 2,
    J6_PIN_K3_PA0 = 3,
    J6_PIN_K4_PA1 = 4,
    J6_PIN_K5_PA2 = 5,
    J6_PIN_K6_PA9 = 6,
    J6_PIN_LED_BLUE_PB5 = 7,
    J6_PIN_LED_RED_PB6  = 8,
    J6_PIN_USB_DM = 9,
    J6_PIN_USB_DP = 10,
    J6_PIN_PB4    = 11,
};

/* Per-pin mode */
enum {
    J6_MODE_HI_Z            = 0,  /* Disabled / high-impedance (0 uA idle) */
    J6_MODE_BTN_ACTIVE_LOW  = 1,  /* Digital input, active when pulled to GND */
    J6_MODE_BTN_ACTIVE_HIGH = 2,  /* Digital input, active when pulled to VDD */
    J6_MODE_LED_STATUS      = 3,  /* Status LED output (active-high, Hi-Z when off) */
    J6_MODE_LED_CHARGE      = 4,  /* Charging / low-bat LED output */
    J6_MODE_QDEC_A          = 5,  /* Rotary encoder channel A */
    J6_MODE_QDEC_B          = 6,  /* Rotary encoder channel B */
    J6_MODE_OUT_LOW         = 7,  /* Static digital output driven LOW */
    J6_MODE_OUT_HIGH        = 8,  /* Static digital output driven HIGH */
    J6_MODE_PWM_OUT         = 9,  /* Reserved for PWM output */
    J6_MODE_ADC_IN          = 10, /* Reserved for analog input */
};

/* Per-pin pull resistor */
enum {
    J6_PULL_NONE = 0,
    J6_PULL_UP   = 1,
    J6_PULL_DOWN = 2,
};

/* Per-pin flags */
#define J6_PFLAG_HIGH_DRIVE     BIT(0)
#define J6_PFLAG_WAKE_EN        BIT(1)
#define J6_PFLAG_INVERT         BIT(2)

typedef struct __attribute__((packed)) {
    u8 mode;   /* J6_MODE_* */
    u8 pull;   /* J6_PULL_* */
    u8 flags;  /* J6_PFLAG_* */
} j6_gpio_cfg_t; /* 3 bytes x 12 = 36 bytes */

/* -------------------------------------------------------------------------- */
/* Universal Action Descriptor (3 bytes packed)                               */
/* -------------------------------------------------------------------------- */
enum {
    J6_ACT_NONE     = 0, /* Disabled */
    J6_ACT_KEY      = 1, /* HID Keyboard (Report ID 1: mod + code) */
    J6_ACT_CONSUMER = 2, /* HID Consumer Control media key (Report ID 2: 16-bit LE usage = mod<<8 | code) */
    J6_ACT_SYS      = 3, /* Internal system action (code = J6_SYS_*) */
};

/* Internal system actions (J6_ACT_SYS) */
enum {
    J6_SYS_NONE         = 0,
    J6_SYS_SLEEP        = 1, /* Deep sleep (softoff) with optional blue flash */
    J6_SYS_REBOOT       = 2, /* CPU soft reset */
    J6_SYS_CFG_MODE     = 3, /* Toggle 3-min PC Config / OTA Mode */
    J6_SYS_CLEAR_BOND   = 4, /* Clear BLE pairing bond */
    J6_SYS_LED_FLASH    = 5, /* Quick blue blink feedback */
    J6_SYS_BATT_BLINK   = 6, /* Blink battery status on LEDs */
    J6_SYS_TOGGLE_LAYER = 7, /* Toggle active keymap layer (0 <-> 1) */
};

typedef struct __attribute__((packed)) {
    u8 type; /* J6_ACT_* */
    u8 mod;  /* Keyboard modifier byte OR Consumer usage high byte */
    u8 code; /* Keyboard usage OR Consumer usage low byte OR J6_SYS_* */
} j6_action_t; /* 3 bytes */

typedef struct __attribute__((packed)) {
    j6_action_t short_act;
    j6_action_t long_act;
    j6_action_t double_act;
    j6_action_t triple_act;
} j6_key_entry_t; /* 12 bytes */

/* -------------------------------------------------------------------------- */
/* Programmable Multi-Button Combo Slot (8 bytes packed)                      */
/* -------------------------------------------------------------------------- */
#define J6_CFLAG_ENABLE         BIT(0)
#define J6_CFLAG_SWALLOW_SINGLE BIT(1) /* Suppress individual key events while chord is active */
#define J6_CFLAG_REQUIRE_ARMED  BIT(2) /* Ignore until 3 s post-boot arm guard clears */
#define J6_CFLAG_REPEAT         BIT(3) /* Repeat action while chord stays held */
#define J6_CFLAG_MOD_TAP        BIT(4) /* Ordered Hold+Tap: pin_mask lo=mod_pin, hi=tap_pin, hold_ms=min mod hold */

typedef struct __attribute__((packed)) {
    u16 pin_mask;  /* Normal: 12-bit mask of pins. MOD_TAP: (tap_pin << 8) | mod_pin */
    u16 hold_ms;   /* Hold duration in ms before firing (MOD_TAP: min hold on mod_pin) */
    u8  flags;     /* J6_CFLAG_* */
    j6_action_t act;
} j6_combo_t; /* 8 bytes x 8 = 64 bytes */

/* -------------------------------------------------------------------------- */
/* Rotary Encoder Configuration (11 bytes packed)                             */
/* -------------------------------------------------------------------------- */
typedef struct __attribute__((packed)) {
    u8 enable;           /* 0 = disabled (0 timer overhead), 1 = active */
    u8 pin_a;            /* Default: J6_PIN_K4_PA1 (Q-decoder0_0) */
    u8 pin_b;            /* Default: J6_PIN_K5_PA2 (Q-decoder0_1) */
    u8 steps_per_detent; /* 1, 2, or 4 quadrature edges per click */
    u8 invert_dir;       /* 0 = normal, 1 = swap CW / CCW */
    j6_action_t cw_act;  /* Default: Consumer Vol Up (0x00E9) */
    j6_action_t ccw_act; /* Default: Consumer Vol Down (0x00EA) */
} j6_qdec_cfg_t; /* 11 bytes */

/* -------------------------------------------------------------------------- */
/* Power, Radio, LED & Global Tuning Block (17 bytes packed)                  */
/* -------------------------------------------------------------------------- */
#define J6_GFLAG_LONG_REPEAT        BIT(0)
#define J6_GFLAG_SWALLOW_COMBO_WAKE BIT(1)
#define J6_GFLAG_AUTO_LAYER_RESET   BIT(2)
#define J6_GFLAG_USB_PROTECT        BIT(3)
#define J6_GFLAG_LAYER_LEDS         BIT(4) /* 1 = Blue=Layer 1 / Red=Layer 2 (solid on USB, flash on BT switch) */
#define J6_GFLAG_NO_INSTANT_KEY     BIT(5) /* 1 = disable press-down instant keys (use click-on-release) */
#define J6_GFLAG_NO_FAST_CLICK      BIT(6) /* 1 = keep multi-click wait on all keys */
#define J6_GFLAG_USB_HID_DISABLE    BIT(7) /* 1 = disable USB HID mode (charge-only when plugged in) */

#define J6_LFLAG_WAKE               BIT(0)
#define J6_LFLAG_SEARCH             BIT(1)
#define J6_LFLAG_CONNECT            BIT(2)
#define J6_LFLAG_CFG_MODE           BIT(3)
#define J6_LFLAG_SLEEP              BIT(4)
#define J6_LFLAG_CHARGE             BIT(5)
#define J6_LFLAG_LOW_BAT            BIT(6)
#define J6_LFLAG_HIGH_DRIVE         BIT(7)

typedef struct __attribute__((packed)) {
    u16 idle_sleep_sec;       /* Connected idle auto-sleep (0 = disabled) */
    u16 disconn_sleep_sec;    /* Disconnected auto-sleep (0 = disabled) */
    u16 cfg_mode_timeout_sec; /* PC Config / OTA Mode timeout (default 180 s) */
    u16 low_bat_mv;           /* Low-battery warning threshold (default 3500 mV) */
    u16 led_search_ms;        /* Search blink period (default 2000 ms) */
    u16 led_cfg_ms;           /* Config mode double-blink period (default 2500 ms) */
    u8  combo_poll_ms;        /* Combo poll interval (20..200 ms, default 50 ms) */
    u8  wake_and_send;        /* 1 = queue button that woke remote from soft-off */
    u8  tx_power;             /* 0..10 BLE TX power level */
    u8  led_flags;            /* J6_LFLAG_* */
    u8  global_flags;         /* J6_GFLAG_* */
} j6_power_cfg_t; /* 17 bytes */

/* -------------------------------------------------------------------------- */
/* Complete Universal Platform Config (j6_cfg_v2_t)                           */
/* Total size: 5 + 36 + 168 + 64 + 11 + 17 + 2 = 303 bytes packed             */
/* -------------------------------------------------------------------------- */
typedef struct __attribute__((packed)) {
    u32 magic;                                   /* J6_CFG_V2_MAGIC */
    u8  version;                                 /* J6_CFG_V2_VERSION */
    j6_gpio_cfg_t  pins[J6_PIN_COUNT];           /* All 12 QFN20 GPIOs */
    j6_key_entry_t keys[J6_LAYER_COUNT][J6_KEY_COUNT]; /* 2 layers x 7 keys */
    j6_combo_t     combos[J6_MAX_COMBOS];        /* 8 programmable chords */
    j6_qdec_cfg_t  qdec;                         /* Rotary encoder */
    j6_power_cfg_t pwr;                          /* Power, LED & radio tuning */
    u16 crc16;                                   /* CRC16-CCITT over all preceding bytes */
} j6_cfg_v2_t;

/* Capability bits returned by CMD_GET_CAPS (0x25) */
#define J6_CAP_GPIO_MATRIX      BIT(0)
#define J6_CAP_COMBOS           BIT(1)
#define J6_CAP_QDEC             BIT(2)
#define J6_CAP_CONSUMER_HID     BIT(3)
#define J6_CAP_LAYERS           BIT(4)
#define J6_CAP_LIVE_GPIO        BIT(5)
#define J6_CAP_POWER_TUNING     BIT(6)
#define J6_CAP_OTA_V1           BIT(7)
#define J6_CAP_USB_HID          BIT(8)
#define J6_CAP_USB_CFG          BIT(9)

/* AE41/AE42 Protocol Opcodes */
#define CMD_GET_INFO            0x01 /* Backwards compatible */
#define CMD_GET_CFG             0x02 /* Legacy v1 stub (returns status ERR_STATE on v2) */
#define CMD_SET_CFG             0x03 /* Legacy v1 stub */
#define CMD_RESET_CFG           0x04 /* Reset to v2 defaults */
#define CMD_CTRL                0x05 /* 1=reboot, 2=sleep, 3=exit cfg, 4=clear bond, 12-15=LED probes */
#define CMD_OTA_BEGIN           0x10 /* Unchanged verified OTA flow */
#define CMD_OTA_DATA            0x11
#define CMD_OTA_VERIFY          0x12
#define CMD_OTA_APPLY           0x13

/* New v2 Platform Commands */
#define CMD_GET_CFG_V2          0x20 /* req: [off_u16, len_u8<=40] -> rsp: [off_u16, data...] */
#define CMD_SET_CFG_V2          0x21 /* req: [off_u16, data...] -> stages into RAM buffer */
#define CMD_COMMIT_CFG_V2       0x22 /* Validates CRC16, saves to VM, applies live */
#define CMD_GET_GPIO_LIVE       0x23 /* rsp: [raw_12bit_mask_u16, active_layer_u8, active_combos_u8] */
#define CMD_SET_GPIO_OUT        0x24 /* req: [pin_idx_u8, level_u8] */
#define CMD_GET_CAPS            0x25 /* rsp: [caps_u32, cfg_size_u16, pins_u8, keys_u8, layers_u8, combos_u8] */
#define CMD_RESET_CFG_V2        0x26 /* Restores power-efficient defaults, saves & applies */
#define CMD_GET_NAME            0x27 /* rsp: current BLE device name ASCII bytes (1..24) */
#define CMD_SET_NAME            0x28 /* req: ASCII name bytes (0 resets to default, 1..24 sets) */
#define CMD_GET_TUNING          0x29 /* rsp: 8-byte j6_input_tuning_t */
#define CMD_SET_TUNING          0x2A /* req: 0B resets to defaults, 8B sets & saves j6_input_tuning_t */

typedef struct __attribute__((packed)) {
    u8  debounce_ms;     /* 5..60 ms (default 10 ms) */
    u8  reserved;        /* 0 */
    u16 multiclick_ms;   /* 100..600 ms (default 200 ms) */
    u16 long_press_ms;   /* 300..3000 ms (default 750 ms) */
    u16 hold_repeat_ms;  /* 50..1000 ms (default 150 ms) */
} j6_input_tuning_t; /* 8 bytes */

/* Public hooks (same signature as v1.0.7 — zero changes needed in SDK glue!) */
void j6_cfw_init(void);
void j6_cfw_handle_key(u8 key_type, u8 key_value);
void j6_on_ble_connected(void);
void j6_on_ble_disconnected(void);
void j6_on_hid_ready(void);
void j6_on_bt_ready(void);
void j6_on_charge_state(u8 state); /* 0=unplugged, 1=charging, 2=full (plugged in) */
u8   j6_is_charge_only_mode(void);
void j6_usb_set_report_map(const u8 *map, int size);
u8   j6_usb_is_active(void);
u8   j6_usb_is_connected(void);
void j6_usb_proto_process(void);
u8   j6_key_wants_multiclick(u8 key_idx);
u8   j6_key_is_instant(u8 key_idx);
u8   j6_key_is_instant_held(u8 key_idx);
u8   j6_led_is_blue_on(void);
u8   j6_led_is_red_on(void);
void j6_leds_force_off(void);
const char *j6_get_device_name(void);

#endif /* _J6_CFW_H_ */
