#pragma once

/* DVC1124-2 RM V1.2：仅定义当前驱动实际使用的寄存器与字段。
 * 不依赖 C 位域布局，不写未知保留位。 */
enum {
    DVC_REG_ALARM             = 0x00,
    DVC_REG_STATUS            = 0x01,
    DVC_REG_FET_STATUS        = 0x06,
    DVC_REG_NTC_REF           = 0x0F,
    DVC_REG_CELL1             = 0x1D,
    DVC_REG_FET_CTRL          = 0x51,
    DVC_REG_DSG_MASK          = 0x53,
    DVC_REG_CHG_MASK          = 0x54,
    DVC_REG_CADC_CTRL         = 0x55,
    DVC_REG_OCD1_T            = 0x59,
    DVC_REG_OCC1_T            = 0x5A,
    DVC_REG_OCD1_D            = 0x5B,
    DVC_REG_OCC1_D            = 0x5C,
    DVC_REG_OCD2_T            = 0x5E,
    DVC_REG_OCC2_T            = 0x5F,
    DVC_REG_OCD2_D            = 0x60,
    DVC_REG_OCC2_D            = 0x61,
    DVC_REG_SCD_T             = 0x62,
    DVC_REG_SCD_D             = 0x63,
    DVC_REG_DIODE_CTRL        = 0x66,
    DVC_REG_BALANCE_H         = 0x67,
    DVC_REG_BALANCE_M         = 0x68,
    DVC_REG_BALANCE_L         = 0x69,
    DVC_REG_CELL_MASK_H       = 0x6A,
    DVC_REG_CELL_MASK_M       = 0x6B,
    DVC_REG_CELL_MASK_L       = 0x6C,
    DVC_REG_PUMP_CTRL         = 0x6D,
    DVC_REG_VADC_CTRL         = 0x6E,
    DVC_REG_OV_H              = 0x70,
    DVC_REG_OV_L_DELAY        = 0x71,
    DVC_REG_UV_H              = 0x72,
    DVC_REG_UV_L_DELAY        = 0x73,
    DVC_REG_GP123             = 0x74,
    DVC_REG_GP456             = 0x75,
    DVC_REG_WATCHDOG          = 0x77,
    DVC_REG_FRT               = 0x7E
};

enum {
    DVC_MASK_ALL              = 0xFF,
    DVC_ALARM_SCD             = 0x01,
    DVC_STATUS_CC2_DONE       = 0x10,
    DVC_STATUS_VADC_DONE      = 0x40,
    DVC_STATUS_CHARGER        = 0x80,
    DVC_FET_ALL_FEEDBACK      = 0x0F,
    DVC_FET_MAIN_FEEDBACK     = 0x03,
    DVC_FAST_ENABLE           = 0x40,
    DVC_FAST_THRESHOLD_MASK   = 0x3F,
    DVC_FAST_WRITABLE         = 0x7F
};

/* D008 固定板级配置，保留当前寄存器值及屏蔽策略。 */
enum {
    DVC_DSG_MASK_CONFIG       = (1u << 6) | (1u << 4), /* 0x50：DSG 超时关断、体二极管续流不屏蔽 */
    DVC_CHG_MASK_CONFIG       = (1u << 6) | (1u << 5) | (1u << 4) | (1u << 3), /* 0x78：CHG 超时关断、续流不屏蔽 */
    DVC_DIODE_CONFIG          = 2, /* BDPT=2，80 uV */

    DVC_GP_HIGH_Z             = 0,
    DVC_GP_NTC                = 1,
    DVC_GP_LOW_SIDE_FET       = 7,
    DVC_GP123_CONFIG          = (DVC_GP_HIGH_Z << 6) | (DVC_GP_NTC << 3) | DVC_GP_NTC,
    DVC_GP456_CONFIG          = (DVC_GP_NTC << 6) | (DVC_GP_LOW_SIDE_FET << 3) | DVC_GP_LOW_SIDE_FET,

    DVC_CADC_HIGH_SIDE_MASK   = 1u << 7,
    DVC_CADC_WORK_ENABLE      = 1u << 3,
    DVC_CADC_SLEEP_WAKE       = 1u << 2,
    DVC_CADC_MANUAL_ZERO      = 1u << 0,
    DVC_CADC_CONFIG           = DVC_CADC_HIGH_SIDE_MASK | DVC_CADC_WORK_ENABLE,
    DVC_CADC_WRITABLE         = DVC_CADC_CONFIG | DVC_CADC_SLEEP_WAKE | DVC_CADC_MANUAL_ZERO, /* 0x8D */

    DVC_PUMP_10V              = 5u << 3,
    DVC_PUMP_OPEN_WIRE        = 1u << 2,
    DVC_PUMP_MEASURE_MASKED   = 1u << 1,
    DVC_PUMP_SIGNED_CELL      = 1u << 0,
    DVC_PUMP_WRITABLE         = 0x3F, /* CPVS、COW、CMM、CVS */

    DVC_VADC_ENABLE           = 1u << 7,
    DVC_VADC_SYNC_CC2         = 1u << 6,
    DVC_VADC_TIME_1P54MS      = 1,
    DVC_VADC_CONFIG           = DVC_VADC_ENABLE | DVC_VADC_SYNC_CC2 | DVC_VADC_TIME_1P54MS,
    DVC_VADC_WRITABLE         = 0xF3, /* VAE、VASM、VAMP、VAO；保留 bit3:2 */

    DVC_WDT_SLEEP_V3P3        = 1u << 7,
    DVC_WDT_WORK_V3P3         = 1u << 6,
    DVC_WDT_RESTART_V3P3      = 1u << 5,
    DVC_WDT_4S               = 4,
    DVC_WDT_CONFIG           = DVC_WDT_SLEEP_V3P3 | DVC_WDT_WORK_V3P3 | DVC_WDT_4S,
    DVC_WDT_WRITABLE         = 0xE7, /* 保留只读 bit4:3 */

    DVC_STATUS_SHUTDOWN      = 0x0F
};
