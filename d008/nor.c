#include "tl_common.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#include "vendor/common/ble_flash.h"
#include "store.h"
#include "link.h"

enum { FLASH_BLE_READ_BYTES=64, FLASH_BLE_WRITE_BYTES=16 };

static bool allowed(uint32_t addr, unsigned n)
{
    const uint32_t bases[] = {D008_CONFIG_BASE,D008_SOC_BASE,D008_LOG_BASE};
    for (unsigned i=0;i<3;++i)
        if (n && n<=D008_DOMAIN_BYTES && addr>=bases[i] && addr-bases[i]<=(unsigned)D008_DOMAIN_BYTES-n) return true;
    return false;
}

static bool witness(void)
{
    uint32_t mark=0;
    if (ota_program_offset!=0 && ota_program_offset!=D008_OTA_SLOT_BASE) return false;
    uint32_t active=ota_program_offset ? 0 : D008_OTA_SLOT_BASE;
    flash_read_page(active+D008_BOOT_MARK_OFFSET,4,(u8 *)&mark);
    return mark==D008_BOOT_MARK;
}

bool nor_read(uint32_t addr,void *out,unsigned n)
{
    if (!allowed(addr,n) || blc_flash_capacity!=FLASH_SIZE_512K || !witness()) return false;
    uint8_t *dst=(uint8_t *)out;
    while (n) {
        unsigned chunk=n>FLASH_BLE_READ_BYTES?FLASH_BLE_READ_BYTES:n;
        flash_read_page(addr,chunk,dst);
        addr+=chunk; dst+=chunk; n-=chunk;
    }
    return true;
}

static bool modify(uint32_t addr,const void *data,unsigned n)
{
    if (update_active() || wired_transmitting()) {store_deferred=true;return false;}
    if (!allowed(addr,n) || !witness() ||
        blc_flash_capacity!=FLASH_SIZE_512K || flash_read_mid()!=blc_flash_mid) return false;
    switch (blc_flash_mid) {
    case 0x1360c8: case 0x13325e: case 0x134051: case 0x136085: case 0x1360eb: break;
    default: return false;
    }
    bool connected=blc_ll_getCurrentState()==BLS_LINK_STATE_CONN;
    if (connected) {
        /* 官方 API 以 ms 授予 BRX 空窗；擦除延后到断开连接。 */
        if (!data || bls_ll_requestConnBrxEventDisable()<10) {store_deferred=true;return false;}
        bls_ll_disableConnBrxEvent();
    }
    if (data) {
        /* 原厂 Sonos Flash 写函数自行避让 BLE；ETOX 连接态单次写不超过 16 B。 */
        bool timing_managed=flash_write_page!=flash_page_program;
        unsigned chunk_max=connected && !timing_managed?FLASH_BLE_WRITE_BYTES:n;
        const uint8_t *p=(const uint8_t *)data;
        while (n) {
            unsigned chunk=n>chunk_max?chunk_max:n;
            flash_write_page(addr,chunk,(u8 *)p);
            addr+=chunk; p+=chunk; n-=chunk;
        }
    } else flash_erase_sector(addr);
    if (connected) bls_ll_restoreConnBrxEvent();
    return !(flash_read_status(FLASH_READ_STATUS_CMD_LOWBYTE)&1u) && witness();
}

bool nor_write(uint32_t addr,const void *data,unsigned n)
{
    return n && n<=(unsigned)D008_FLASH_PAGE_BYTES-(addr&(D008_FLASH_PAGE_BYTES-1u)) && modify(addr,data,n);
}
bool nor_erase(uint32_t addr)
{
    return !(addr&(D008_FLASH_SECTOR_BYTES-1u)) && modify(addr,0,D008_FLASH_SECTOR_BYTES);
}
