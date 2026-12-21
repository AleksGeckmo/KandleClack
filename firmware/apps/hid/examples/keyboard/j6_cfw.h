#ifndef _J6_CFW_H_
#define _J6_CFW_H_

#include "typedef.h"

#define J6_CFW_VER_MAJOR        1
#define J6_CFW_VER_MINOR        0
#define J6_CFW_VER_PATCH        7

#define J6_CFG_MAGIC            0x4A364346UL /* "J6CF" */
#define J6_CFG_VERSION          1

/* Fixed flash geometry (see build_cfw.py):
 *   0x00000 - 0x01FFF : stock flash header, uboot.boot, isd_config.ini (UNTOUCHED)
 *   0x02000 - 0x2EFFF : app area + cfg_tool.bin + p11_code.bin (max 0x2D000 = 180 KB)
 *   0x30000 - 0x3EFFF : VM settings & Kindle BLE bond (preserved across OTA!)
 *   0x3F000 - 0x3FFFF : key_mac / RF calibration (UNTOUCHED)
 *   0x40000 - 0x40FFF : BTIF reserved area (UNTOUCHED)
 *   0x42000 - 0x7FFFF : empty upper 248 KB used as OTA staging buffer
 */
#define J6_APP_FLASH_BASE       0x02000UL
#define J6_OTA_STAGE_BASE       0x42000UL
#define J6_OTA_MAX_SIZE         0x2D000UL /* 180 KB */
#define J6_OTA_MIN_VBAT_10MV    350       /* require >= 3.50 V to apply OTA */

/* Flags in j6_cfg_t.flags */
#define J6_FLAG_LONG_REPEAT     BIT(0)

typedef struct __attribute__((packed)) {
    u32 magic;
    u8  version;
    u8  short_key[6];      /* HID keyboard usage for keys 0..5 (Up,Down,Left,Right,Center,Btn2) */
    u8  short_mod[6];      /* HID modifier byte for short press */
    u8  long_key[6];       /* Optional HID usage for long press (0 = instant click only) */
    u8  long_mod[6];       /* HID modifier byte for long press */
    u16 idle_sleep_sec;    /* Connected idle auto-sleep timeout (0 = disabled) */
    u16 disconn_sleep_sec; /* Disconnected auto-sleep timeout (0 = disabled) */
    u8  wake_and_send;     /* 1 = queue button that woke remote from soft-off */
    u8  tx_power;          /* 0..10 BLE TX power level */
    u8  flags;             /* J6_FLAG_* */
    u8  reserved;
    u16 crc16;             /* CRC16-CCITT over all preceding bytes */
} j6_cfg_t;

void j6_cfw_init(void);
void j6_cfw_handle_key(u8 key_type, u8 key_value);
void j6_on_ble_connected(void);
void j6_on_ble_disconnected(void);
void j6_on_hid_ready(void);
void j6_on_charge_state(u8 charging);

#endif
