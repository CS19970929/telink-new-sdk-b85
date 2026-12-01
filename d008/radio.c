#ifdef D008_RADIO_HOST
#include "tests/radio_mock.h"
#else
#include "tl_common.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#include "vendor/common/ble_flash.h"
#include "vendor/common/flash_prot.h"
#endif
#include "sci_upper.h"
#include "app.h"
#include "link.h"

uint8_t device_address[6];
/* Classic 自动 OTA 在 MTU >= 71 时使用 Extend64。当前 SDK 对该客户端首包返回
 * SEQ_ERR。65 可承载普通参数组，DVC 整组使用现有 0x42 分片事务。 */
enum { D008_ATT_MTU=65 };
static uint16_t lock_command, normal_interval, normal_latency, normal_timeout;
static bool ble_updating, protection_ready, reclaim_due;
enum { OTA_IDLE, OTA_START_QUEUED, OTA_SAVING } ota_stage;
enum { OTA_PREPARE_MS=400, RX_TIMEOUT_US=250000 };
static uint32_t ota_prepare_ms;
static union {
    rf_packet_att_write_t packet;
    uint8_t bytes[__builtin_offsetof(rf_packet_att_write_t,value)+sizeof(ota_startExt_t)];
} ota_start_request;
static RtuSession session;
static uint8_t request[256], response[256];
static unsigned request_size,response_size,sent,rx_used;
static uint32_t rx_tick;
static uint8_t urgent_request[8], urgent_reply[8];
static bool urgent_pending;
static unsigned urgent_size;
static u8 name[]=D008_BLE_NAME;
static u8 ccc[2],ota_ccc[2],dummy[20];
static const u16 primary=GATT_UUID_PRIMARY_SERVICE, characteristic=GATT_UUID_CHARACTER;
static const u16 gap=SERVICE_UUID_GENERIC_ACCESS, name_id=GATT_UUID_DEVICE_NAME, ccc_id=GATT_UUID_CLIENT_CHAR_CFG;
static const u8 spp[]={TELINK_SPP_UUID_SERVICE}, rx_id[]={TELINK_SPP_DATA_SERVER2CLIENT},
    tx_id[]={TELINK_SPP_DATA_CLIENT2SERVER}, ota_service[]={TELINK_OTA_UUID_SERVICE},
    ota_id[]={TELINK_SPP_DATA_OTA};
static const u8 name_decl[]={CHAR_PROP_READ,3,0,0,0x2a};
static const u8 rx_decl[]={CHAR_PROP_WRITE|CHAR_PROP_WRITE_WITHOUT_RSP,6,0,TELINK_SPP_DATA_SERVER2CLIENT};
static const u8 tx_decl[]={CHAR_PROP_READ|CHAR_PROP_NOTIFY,8,0,TELINK_SPP_DATA_CLIENT2SERVER};
static const u8 ota_decl[]={CHAR_PROP_WRITE_WITHOUT_RSP|CHAR_PROP_WRITE|CHAR_PROP_NOTIFY|CHAR_PROP_READ,12,0,TELINK_SPP_DATA_OTA};

bool update_active(void) {return ble_updating;}
bool update_preparing(void) {return ota_stage!=OTA_IDLE;}
static bool update_layout(void)
{
    if (!protection_ready || blc_flash_capacity!=FLASH_SIZE_512K ||
        ota_program_bootAddr!=0x20000 || (ota_program_offset && ota_program_offset!=0x20000) ||
        ota_firmware_max_size!=124*1024) return false;
    u32 mark=0;
    flash_read_page((ota_program_offset?0:0x20000)+8,4,(u8 *)&mark);
    return mark==0x544c4e4b;
}
static void update_lock(bool lock)
{
    if (!protection_ready) return;
    if (lock) flash_lock(lock_command);
    else flash_unlock();
}
static void stack_flash(u8 event,u32 start,u32 end)
{
    /* B85 ota_server.o: 写入回调覆盖两 APP 槽，清理回调只覆盖目标槽。
       end 为开区间，SDK 不擦写业务区、MAC 或校准区。 */
    if (event==FLASH_OP_EVT_STACK_OTA_WRITE_NEW_FW_BEGIN) {
        if (update_layout() && start==0 && end==0x3f000) update_lock(false);
    } else if (event==FLASH_OP_EVT_STACK_OTA_CLEAR_OLD_FW_BEGIN) {
        if (update_layout() && start==ota_program_offset && end==start+0x1f000)
            update_lock(false);
    } else if (event==FLASH_OP_EVT_STACK_OTA_WRITE_NEW_FW_END || event==FLASH_OP_EVT_STACK_OTA_CLEAR_OLD_FW_END)
        update_lock(true);
}

static int receive(void *packet)
{
    const rf_packet_att_write_t *p=packet;
    if (p->l2capLen<=3 || p->l2capLen>D008_ATT_MTU) return 0;
    unsigned n=p->l2capLen-3;
    const uint8_t *bytes=&p->value;
    if (rtu_priority(bytes,n) && !urgent_pending && !urgent_size) {
        memcpy(urgent_request,bytes,n);
        urgent_pending=true;
        return 0;
    }
    if (request_size || response_size) return 0;
    if (rx_used && clock_time_exceed(rx_tick,RX_TIMEOUT_US)) rx_used=0;
    if (n>sizeof(request)-rx_used) {rx_used=0;return 0;}
    memcpy(request+rx_used,bytes,n);
    rx_used+=n;
    rx_tick=clock_time();
    unsigned expected=rtu_frame_size(request,rx_used);
    if (expected>sizeof(request) || (expected && rx_used>expected)) rx_used=0;
    else if (expected && rx_used==expected) {request_size=rx_used; rx_used=0;}
    return 0;
}
static int ota_receive(void *packet)
{
    const rf_packet_att_write_t *p=packet;
    if (p->l2capLen<5 || (!ble_updating && !update_layout())) return 0;
    const u8 *v=(const u8 *)&p->value;
    unsigned cmd=v[0]|((unsigned)v[1]<<8);
    if (cmd==CMD_OTA_START || cmd==CMD_OTA_START_EXT) {
        unsigned expected=cmd==CMD_OTA_START?sizeof(ota_start_t):sizeof(ota_startExt_t);
        if ((unsigned)p->l2capLen!=expected+3) return 0;
        if (ble_updating || ota_stage!=OTA_IDLE) return 0;
        memcpy(ota_start_request.bytes,p,__builtin_offsetof(rf_packet_att_write_t,value)+expected);
        ota_stage=OTA_START_QUEUED;
        return 0;
    }
    return ota_stage==OTA_IDLE ? otaWrite(packet) : 0;
}
#define A(n,perm,id,val) {n,perm,sizeof(id),sizeof(val),(u8 *)&id,(u8 *)&val}
static const attribute_t attrs[]={
    {13}, A(3,ATT_PERMISSIONS_READ,primary,gap), A(0,ATT_PERMISSIONS_READ,characteristic,name_decl),
    {0,ATT_PERMISSIONS_READ,2,sizeof(name)-1,(u8 *)&name_id,name},
    A(6,ATT_PERMISSIONS_READ,primary,spp), A(0,ATT_PERMISSIONS_READ,characteristic,rx_decl),
    {0,ATT_PERMISSIONS_WRITE,16,sizeof(dummy),(u8 *)rx_id,dummy,receive},
    A(0,ATT_PERMISSIONS_READ,characteristic,tx_decl), A(0,ATT_PERMISSIONS_READ,tx_id,dummy),
    A(0,ATT_PERMISSIONS_RDWR,ccc_id,ccc),
    A(4,ATT_PERMISSIONS_READ,primary,ota_service), A(0,ATT_PERMISSIONS_READ,characteristic,ota_decl),
    {0,ATT_PERMISSIONS_RDWR,16,sizeof(dummy),(u8 *)ota_id,dummy,ota_receive},
    A(0,ATT_PERMISSIONS_RDWR,ccc_id,ota_ccc)
};
static void ota_start(void)
{
    normal_interval=bls_ll_getConnectionInterval();
    normal_latency=bls_ll_getConnectionLatency();
    normal_timeout=bls_ll_getConnectionTimeout();
    ble_updating=true;
    bls_pm_setManualLatency(0);
    bls_l2cap_requestConnParamUpdate(8,12,0,400);
}
static void ota_result(int result)
{
    if (result==OTA_SUCCESS) return;
    ble_updating=false;
    update_lock(true);
    App_FinishOta();
    if (blc_ll_getCurrentState()==BLS_LINK_STATE_CONN) {
        bls_pm_setManualLatency(normal_latency);
        if (normal_interval && normal_timeout)
            bls_l2cap_requestConnParamUpdate(normal_interval,normal_interval,normal_latency,normal_timeout);
    }
}
static void ota_prepare_failed(uint8_t reason)
{
    ota_stage=OTA_IDLE;
    App_FinishOta();
    if ((ota_ccc[0]&1) && blc_ll_getCurrentState()==BLS_LINK_STATE_CONN) {
        ota_result_t result={CMD_OTA_RESULT,reason,0};
        blc_gatt_pushHandleValueNotify(BLS_CONN_HANDLE,12,(u8 *)&result,sizeof(result));
    }
}

static void ota_checkpoint_poll(uint32_t ms)
{
    if (ota_stage==OTA_IDLE) return;
    if (blc_ll_getCurrentState()!=BLS_LINK_STATE_CONN) {
        ota_prepare_failed(OTA_FLOW_ERR);
        return;
    }
    if (ota_stage==OTA_START_QUEUED) {
        App_PrepareOta(ms);
        ota_stage=OTA_SAVING;
        ota_prepare_ms=ms;
    }
    if (ms-ota_prepare_ms<OTA_PREPARE_MS) {
        SaveStep result=App_Checkpoint(ms);
        if (result==SAVE_WAIT || result==SAVE_MORE) return;
    }
    if (!update_layout()) {
        ota_prepare_failed(OTA_WRITE_FLASH_ERR);
        return;
    }
    ota_stage=OTA_IDLE;
    /* 业务区保存失败不能阻止 SDK 对合法镜像的校验和升级。 */
    otaWrite(&ota_start_request.packet);
    if (!ble_updating) App_FinishOta();
}

static void disconnected(u8 event,u8 *data,int n)
{
    (void)event; (void)data; (void)n;
    rtu_reset(&session);
    request_size=response_size=sent=rx_used=urgent_size=0;
    urgent_pending=false;
    if (ota_stage!=OTA_IDLE) {
        ota_stage=OTA_IDLE;
        App_FinishOta();
    }
    /* 已进入 SDK 的 OTA 由 SDK 结果回调结束，断链时不提前放开输出或 Flash 锁。 */
    reclaim_due=true;
    memset(ccc,0,2); memset(ota_ccc,0,2);
}
void product_radio_init(void)
{
    random_generator_init();
    blc_readFlashSize_autoConfigCustomFlashSector();
    blc_app_loadCustomizedParameters_normal();
    flash_read_page(flash_sector_mac_address,6,device_address);
    u8 blank[6]={255,255,255,255,255,255}, zero[6]={0};
    bool random=!memcmp(device_address,blank,6) || !memcmp(device_address,zero,6);
    if (random) {
        u8 uid[16]; unsigned int mid;
        if (flash_read_mid_uid_with_check(&mid,uid)) memcpy(device_address,uid,6);
        else generateRandomNum(6,device_address);
        device_address[5]|=0xc0;
    }
    flash_protection_init();
    lock_command=flash_change_app_lock_block_to_flash_lock_block(FLASH_LOCK_FW_LOW_256K);
    protection_ready=!blc_flashProt.init_err && lock_command && blc_flash_capacity==FLASH_SIZE_512K;
    update_lock(true);
    blc_appRegisterStackFlashOperationCallback(stack_flash);
    blc_ll_initBasicMCU();
    blc_ll_initStandby_module(device_address); blc_ll_initAdvertising_module(device_address);
    blc_ll_initConnection_module(); blc_ll_initSlaveRole_module();
    blc_gap_peripheral_init(); blc_l2cap_register_handler(blc_l2cap_packet_receive);
    bls_att_setAttributeTable((u8 *)attrs); blc_att_setRxMtuSize(D008_ATT_MTU);
    blc_smp_setSecurityLevel(No_Security);
    if (update_layout()) {
        blc_ota_initOtaServer_module(); blc_ota_setOtaProcessTimeout(600); blc_ota_setOtaDataPacketTimeout(15);
        blc_ota_registerOtaStartCmdCb(ota_start); blc_ota_registerOtaResultIndicationCb(ota_result);
    }
    bls_app_registerEventCallback(BLT_EV_FLAG_TERMINATE,disconnected);
    if (random) blc_ll_setRandomAddr(device_address);
    const u8 adv[]={2,DT_FLAGS,6,17,0x07,TELINK_SPP_UUID_SERVICE};
    u8 scan[31]={sizeof(name),DT_COMPLETE_LOCAL_NAME};
    memcpy(scan+2,name,sizeof(name)-1);
    bls_ll_setAdvData((u8 *)adv,sizeof(adv)); bls_ll_setScanRspData(scan,sizeof(name)+1);
    bls_ll_setAdvParam(ADV_INTERVAL_500MS,ADV_INTERVAL_500MS,ADV_TYPE_CONNECTABLE_UNDIRECTED,
        random?OWN_ADDRESS_RANDOM:OWN_ADDRESS_PUBLIC,0,0,BLT_ENABLE_ADV_ALL,ADV_FP_NONE);
    rf_set_power_level_index(RF_POWER_P0dBm); bls_ll_setAdvEnable(BLC_ADV_ENABLE);
}
bool product_radio_request_pending(void) {return request_size || urgent_pending || urgent_size || update_preparing();}

bool product_radio_reply_pending(void)
{
    return response_size || urgent_size || (blc_ll_getCurrentState()==BLS_LINK_STATE_CONN && blc_ll_getTxFifoNumber());
}

void product_radio_poll(uint32_t ms)
{
    ota_checkpoint_poll(ms);
    if (urgent_pending) {
        urgent_size=rtu_channel(&session,urgent_request,sizeof(urgent_request),urgent_reply,ms);
        urgent_pending=false;
    }
    if (!(ccc[0]&1)) response_size=urgent_size=0;
    if (urgent_size && (!response_size || !sent)) {
        if (blc_gatt_pushHandleValueNotify(BLS_CONN_HANDLE,8,urgent_reply,urgent_size)==BLE_SUCCESS)
            urgent_size=0;
        return;
    }
    if (request_size) {
        unsigned size=rtu_channel(&session,request,request_size,response,ms);
        if (size==RTU_PENDING) return;
        response_size=(ccc[0]&1) ? size : 0;
        sent=0;
        request_size=0;
    }
    if (response_size) {
        unsigned n=response_size-sent;
        if (n>20) n=20;
        if (blc_gatt_pushHandleValueNotify(BLS_CONN_HANDLE,8,response+sent,n)==BLE_SUCCESS &&
            (sent+=n)==response_size) response_size=0;
    }
    if (reclaim_due && !App_Busy() && !wired_transmitting() && blc_ll_getCurrentState()!=BLS_LINK_STATE_CONN) {
        reclaim_due=false;
        App_ReclaimFlash();
    }
}
