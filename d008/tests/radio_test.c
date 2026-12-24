#define D008_RADIO_HOST 1
#include "../radio.c"
#include <assert.h>
#include <stdio.h>

static bool pending_result, checkpoint_error;
static unsigned requests, checkpoint_calls, wanted_checkpoints, prepared;
Device device;
void rtu_reset(RtuSession *s) {memset(s,0,sizeof(*s));}
void device_prepare_ota(void) {++prepared;}
bool device_busy(void) {return false;}
void device_release_ota(void) {}
void wired_pause_frame(void) {}
SaveStep device_checkpoint(bool *saved)
{
    *saved=true;
    ++checkpoint_calls;
    if (checkpoint_error) return SAVE_ERROR;
    if (pending_result) return SAVE_WAIT;
    return checkpoint_calls<wanted_checkpoints ? SAVE_MORE : SAVE_DONE;
}
unsigned rtu_channel(RtuSession *s,const uint8_t *p,unsigned n,uint8_t *out,uint32_t ms)
{
    (void)s;(void)ms;
    const uint8_t read[]={1,3,0x21,0,0,65,0,0};
    assert(n==sizeof(read) && !memcmp(read,p,n));
    ++requests;
    if (pending_result) return RTU_PENDING;
    for (unsigned i=0;i<135;++i) out[i]=i;
    return 135;
}
static int otaWrite(void *packet)
{
    rf_packet_att_write_t *p=packet;
    const uint8_t *bytes=&p->value;
    assert(p->l2capLen==5 && bytes[0]==1 && bytes[1]==255);
    ++ota_calls;
    ota_start();
    return 0;
}
static unsigned blc_gatt_pushHandleValueNotify(unsigned handle,unsigned attr,const u8 *p,unsigned n)
{
    (void)handle;
    if (notify_blocked) {--notify_blocked;return 1;}
    if (attr==8) {
        assert(n<=20);
        memcpy(notifications+notification_size,p,n);
        notification_size+=n;
        ++notices;
    } else {
        assert(attr==12 && n==4 && p[0]==6 && p[1]==255);
        ota_failure=p[2];
    }
    return BLE_SUCCESS;
}

static void disconnect_before_ota_finish(void)
{
    stack_flash(FLASH_OP_EVT_STACK_OTA_WRITE_NEW_FW_BEGIN,0,0x3f000);
    assert(update_active() && !flash_locked);
    state=0;
    disconnected(0,NULL,0);
    /* SDK 主循环还需要写启动标志或清理目标槽。 */
    assert(update_active() && !flash_locked);
}

int main(void)
{
    product_radio_init();
    assert(negotiated_mtu==65 && flash_locked && !advertising);
    assert(!product_radio_connected());
    product_radio_set_advertising(true);
    assert(advertising);
    product_radio_set_advertising(false);
    assert(!advertising);
    device.afe_fault=true;
    product_radio_start();
    assert(advertising); /* AFE 失败也必须开启广播和 OTA。 */
    assert(scan_response_size==sizeof(D008_BLE_NAME)+1 && scan_response[1]==DT_COMPLETE_LOCAL_NAME);
    assert(!memcmp(scan_response+2,D008_BLE_NAME,sizeof(D008_BLE_NAME)-1));
    assert(attrs[GAP_NAME_HANDLE].attrLen==sizeof(D008_BLE_NAME)-1);
    state=BLS_LINK_STATE_CONN;
    assert(product_radio_connected());
    ccc[0]=ota_ccc[0]=1;
    memcpy(device.config.ble_name_suffix,"shop_7",6);
    product_radio_poll(1);
    assert(state==BLS_LINK_STATE_CONN && advertising && scan_updates==2);
    assert(scan_response_size==11 && scan_response[0]==10 && scan_response[1]==DT_COMPLETE_LOCAL_NAME);
    assert(!memcmp(scan_response+2,"BT_shop_7",9));
    assert(attrs[GAP_NAME_HANDLE].attrLen==9 && !strcmp((const char *)name,"BT_shop_7"));
    product_radio_poll(2);
    assert(scan_updates==2);
    union {
        rf_packet_att_write_t att;
        uint8_t bytes[160];
    } packet={0};
    uint8_t *value=packet.bytes+__builtin_offsetof(rf_packet_att_write_t,value);
    packet.att.l2capLen=142;
    receive(&packet.att);
    assert(!product_radio_request_pending()); /* BLE 不能单次写 65 字。 */
    packet.att.l2capLen=11;
    const uint8_t read[]={1,3,0x21,0,0,65,0,0};
    memcpy(value,read,sizeof(read));
    receive(&packet.att);
    pending_result=true;
    product_radio_poll(50);
    assert(product_radio_request_pending() && !notification_size && requests==1);
    notify_blocked=1;
    pending_result=false;
    for (unsigned i=0;i<8;++i) product_radio_poll(51+i);
    assert(!product_radio_request_pending() && notices==7 && notification_size==135 && requests==2);
    for (unsigned i=0;i<135;++i) assert(notifications[i]==i);

    packet.att.l2capLen=5;
    value[0]=1; value[1]=255;
    wanted_checkpoints=100;
    ota_receive(&packet.att);
    value[0]=0; /* 排队时已经复制 START。 */
    for (unsigned i=0;i<99;++i) {
        product_radio_poll(100+i);
        assert(!update_active() && !ota_calls);
    }
    product_radio_poll(199);
    assert(update_active() && ota_calls==1 && prepared==1 && !last_manual_latency);
    ota_result(OTA_WRITE_FLASH_ERR);
    assert(!update_active() && flash_locked && last_manual_latency==12);
    assert(restored_interval==24 && restored_latency==12 && restored_timeout==500);

    value[0]=1;
    pending_result=true;
    ota_receive(&packet.att);
    product_radio_poll(400);
    product_radio_poll(799);
    assert(update_preparing() && !update_active() && ota_calls==1);
    product_radio_poll(800);
    assert(!update_preparing() && update_active() && ota_calls==2);
    ota_result(OTA_WRITE_FLASH_ERR);
    ota_receive(&packet.att);
    product_radio_poll(810);
    state=0;
    disconnected(0,NULL,0);
    pending_result=false;
    product_radio_poll(900);
    assert(!update_preparing() && flash_locked && ota_calls==2);
    ota_program_offset=0x40000;
    state=BLS_LINK_STATE_CONN;
    ota_receive(&packet.att);
    product_radio_poll(901);
    assert(!update_active() && ota_calls==2);

    ota_program_offset=0x20000;
    checkpoint_error=true;
    ota_receive(&packet.att);
    product_radio_poll(1000);
    assert(ota_calls==3 && update_active());
    checkpoint_error=false;
    disconnect_before_ota_finish();
    ota_result(OTA_FAIL_DUE_TO_CONNECTION_TERMINATE);
    stack_flash(FLASH_OP_EVT_STACK_OTA_WRITE_NEW_FW_END,0,0x3f000);
    assert(!update_active() && flash_locked);

    state=BLS_LINK_STATE_CONN;
    ota_receive(&packet.att);
    product_radio_poll(1100);
    assert(ota_calls==4);
    disconnect_before_ota_finish();
    ota_result(OTA_SUCCESS);
    assert(update_active() && !flash_locked);
    stack_flash(FLASH_OP_EVT_STACK_OTA_WRITE_NEW_FW_END,0,0x3f000);
    assert(update_active() && flash_locked); /* 重启前业务 Flash 继续暂缓。 */
    puts("PASS BLE: MTU 65, seven notifications, checkpoint, OTA disconnect and SDK flash finish");
}
