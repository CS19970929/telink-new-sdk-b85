#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef struct __attribute__((packed)) {
    u8 type, rf_len;
    u16 l2capLen, chanId;
    u8 opcode;
    u16 handle;
    u8 value;
} rf_packet_att_write_t;
typedef struct {u16 ota_cmd;} ota_start_t;
typedef struct {u16 ota_cmd;u8 pdu_length,version_compare,rsvd[16];} ota_startExt_t;
typedef struct {u16 ota_cmd;u8 result,rsvd;} ota_result_t;
typedef struct {
    unsigned count, permissions, uuid_length, attrLen;
    u8 *uuid, *value;
    int (*write)(void *);
} attribute_t;

enum { CMD_OTA_START=0xff01, CMD_OTA_START_EXT=0xff03, CMD_OTA_RESULT=0xff06,
       OTA_SUCCESS=0, OTA_WRITE_FLASH_ERR=4, OTA_FLOW_ERR=6, OTA_FAIL_DUE_TO_CONNECTION_TERMINATE=0x0e,
       BLS_LINK_STATE_CONN=5, BLE_SUCCESS=0, BLS_CONN_HANDLE=0,
       FLASH_SIZE_512K=0x80000, FLASH_LOCK_FW_LOW_256K=1,
       FLASH_OP_EVT_STACK_OTA_WRITE_NEW_FW_BEGIN, FLASH_OP_EVT_STACK_OTA_WRITE_NEW_FW_END,
       FLASH_OP_EVT_STACK_OTA_CLEAR_OLD_FW_BEGIN, FLASH_OP_EVT_STACK_OTA_CLEAR_OLD_FW_END,
       GATT_UUID_PRIMARY_SERVICE=0x2800, GATT_UUID_CHARACTER=0x2803,
       SERVICE_UUID_GENERIC_ACCESS=0x1800, GATT_UUID_DEVICE_NAME=0x2a00,
       GATT_UUID_CLIENT_CHAR_CFG=0x2902, CHAR_PROP_READ=2, CHAR_PROP_WRITE=8,
       CHAR_PROP_WRITE_WITHOUT_RSP=4, CHAR_PROP_NOTIFY=16,
       ATT_PERMISSIONS_READ=1, ATT_PERMISSIONS_WRITE=2, ATT_PERMISSIONS_RDWR=3,
       No_Security=0, BLT_EV_FLAG_TERMINATE=4, DT_FLAGS=1, DT_COMPLETE_LOCAL_NAME=9,
       ADV_INTERVAL_500MS=800, ADV_TYPE_CONNECTABLE_UNDIRECTED=0,
       OWN_ADDRESS_RANDOM=1, OWN_ADDRESS_PUBLIC=0, BLT_ENABLE_ADV_ALL=7, ADV_FP_NONE=0,
       RF_POWER_P0dBm=0, BLC_ADV_DISABLE=0, BLC_ADV_ENABLE=1 };
#define TELINK_SPP_UUID_SERVICE 1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
#define TELINK_SPP_DATA_SERVER2CLIENT TELINK_SPP_UUID_SERVICE
#define TELINK_SPP_DATA_CLIENT2SERVER TELINK_SPP_UUID_SERVICE
#define TELINK_OTA_UUID_SERVICE TELINK_SPP_UUID_SERVICE
#define TELINK_SPP_DATA_OTA TELINK_SPP_UUID_SERVICE

static unsigned state, ota_calls, notify_blocked, notices, last_manual_latency;
static unsigned restored_interval, restored_latency, restored_timeout, negotiated_mtu;
static uint8_t notifications[256], ota_failure;
static unsigned notification_size, scan_response_size, scan_updates;
static uint8_t scan_response[31];
static bool flash_locked, advertising;
static unsigned blc_flash_capacity=FLASH_SIZE_512K;
static u32 ota_program_bootAddr=0x20000, ota_program_offset=0x20000;
static u32 ota_firmware_max_size=124*1024, flash_sector_mac_address=0x76000;
static struct {bool init_err;} blc_flashProt;

static void flash_read_page(u32 address,u32 size,u8 *value)
{
    if (address==8 && size==4) memcpy(value,"KNLT",4);
    else memset(value,0x34,size);
}
#define flash_lock(c) ((void)(c),(void)(flash_locked=true))
#define flash_unlock() ((void)(flash_locked=false))
#define flash_protection_init() ((void)0)
#define flash_change_app_lock_block_to_flash_lock_block(b) ((void)(b),1)
#define blc_appRegisterStackFlashOperationCallback(cb) ((void)(cb))
#define flash_read_mid_uid_with_check(mid,uid) ((void)(mid),(void)(uid),false)
#define generateRandomNum(n,p) memset(p,1,n)
#define blc_ll_getCurrentState() state
#define blc_ll_getTxFifoNumber() 0
#define bls_ll_getConnectionInterval() 24
#define bls_ll_getConnectionLatency() 12
#define bls_ll_getConnectionTimeout() 500
#define bls_pm_setManualLatency(n) ((void)(last_manual_latency=(n)))
#define bls_l2cap_requestConnParamUpdate(a,b,c,d) ((void)(a),(void)(restored_interval=(b)),(void)(restored_latency=(c)),(void)(restored_timeout=(d)))
#define random_generator_init() ((void)0)
#define blc_readFlashSize_autoConfigCustomFlashSector() ((void)0)
#define blc_app_loadCustomizedParameters_normal() ((void)0)
#define blc_ll_initBasicMCU() ((void)0)
#define blc_ll_initStandby_module(addr) ((void)(addr))
#define blc_ll_initAdvertising_module(addr) ((void)(addr))
#define blc_ll_initConnection_module() ((void)0)
#define blc_ll_initSlaveRole_module() ((void)0)
#define blc_gap_peripheral_init() ((void)0)
#define blc_l2cap_register_handler(...) ((void)0)
#define bls_att_setAttributeTable(p) ((void)(p))
#define blc_att_setRxMtuSize(n) ((void)(negotiated_mtu=(n)))
#define blc_smp_setSecurityLevel(n) ((void)(n))
#define blc_ota_initOtaServer_module() ((void)0)
#define blc_ota_setOtaProcessTimeout(n) ((void)(n))
#define blc_ota_setOtaDataPacketTimeout(n) ((void)(n))
#define blc_ota_registerOtaStartCmdCb(fn) ((void)(fn))
#define blc_ota_registerOtaResultIndicationCb(fn) ((void)(fn))
#define bls_app_registerEventCallback(n,fn) ((void)(n),(void)(fn))
#define blc_ll_setRandomAddr(p) ((void)(p))
#define bls_ll_setAdvData(p,n) ((void)(p),(void)(n))
static unsigned bls_ll_setScanRspData(const u8 *p,unsigned n)
{
    if (n>sizeof(scan_response)) return 0x12;
    memcpy(scan_response,p,n);
    scan_response_size=n;
    ++scan_updates;
    return BLE_SUCCESS;
}
#define bls_ll_setAdvParam(...) ((void)0)
#define rf_set_power_level_index(n) ((void)(n))
#define bls_ll_setAdvEnable(n) ((void)(advertising=((n)==BLC_ADV_ENABLE)))
static int otaWrite(void *packet);
static unsigned blc_gatt_pushHandleValueNotify(unsigned handle,unsigned attr,const u8 *p,unsigned n);
