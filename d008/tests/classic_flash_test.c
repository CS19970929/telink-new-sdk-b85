#include "flash_store.h"
#include "classic_upgrade.h"
#include "log_record.h"
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

enum { SECTOR=4096 };
static uint8_t nor[STORAGE_DOMAINS][2*SECTOR], original[sizeof(nor)];
static const uint32_t base[]={0x40000,0x44000,0x4c000};
static jmp_buf power_loss;
static int cut=-1;
static unsigned chunk=256, writes, erases;
static bool deny, failed, lost_readback;
static unsigned marker_errors;

static uint8_t *mapped(uint32_t addr,unsigned n)
{
    for (unsigned i=0;i<STORAGE_DOMAINS;++i)
        if (addr>=base[i] && addr+n<=base[i]+sizeof(nor[i])) return nor[i]+addr-base[i];
    assert(0);
    return 0;
}

static void power(void)
{
    if (cut>=0 && !cut--) longjmp(power_loss,1);
}

bool nor_read(uint32_t addr,void *out,unsigned n)
{
    if (lost_readback && n==1 && (addr&0xff)==0xff) {++marker_errors; return false;}
    memcpy(out,mapped(addr,n),n);
    return true;
}

bool nor_write(uint32_t addr,const void *data,unsigned n)
{
    assert(n && n<=chunk && n<=256-(addr&255));
    if (deny) {store_deferred=true;return false;}
    if (failed) return false;
    ++writes;
    uint8_t *bytes=mapped(addr,n);
    const uint8_t *in=data;
    for (unsigned i=0;i<n;++i) {power(); bytes[i]&=in[i];}
    return true;
}

bool nor_erase(uint32_t addr)
{
    assert(!(addr&(SECTOR-1)));
    if (deny) {store_deferred=true;return false;}
    if (failed) return false;
    ++erases;
    uint8_t *bytes=mapped(addr,SECTOR);
    for (unsigned i=0;i<SECTOR;++i) {power(); bytes[i]=0xff;}
    return true;
}

unsigned nor_write_chunk(void) {return chunk;}

static FlashResult save_config(const BmsParameters *p)
{
    FlashResult result=FLASH_WAIT;
    for (unsigned i=0;i<100 && result==FLASH_WAIT;++i) result=Flash_SaveConfig(p);
    return result;
}

static void log_vectors(void)
{
    LogImage log={0};
    Log_Restore(&log);
    Log_Event(LOG_START,0);
    Log_Event(LOG_CELL_OV,60000);
    Log_Event(LOG_PACK_OV,7200001);
    Log_Event(LOG_CBC,7200001+604800001);
    assert(Log_Word(0)==(LOG_CBC<<8|170) && Log_Word(1)==(LOG_PACK_OV<<8|2));
    assert(Log_Word(2)==(LOG_CELL_OV<<8|171) && Log_Word(3)==(LOG_START<<8));
    for (unsigned i=0;i<101;++i) Log_Event(LOG_BALANCE,7200001+604800010+i);
    assert(Log_Word(99)==(LOG_BALANCE<<8|171) && Log_Word(100)==0);
    Log_Image(&log);
    assert(log.count==100 && log.events[0][0]==LOG_BALANCE);
    assert(Flash_SaveLog(&log)==FLASH_SAVED);
    Log_Clear(44);
    Log_Image(&log);
    assert(log.count==0 && Flash_SaveLog(&log)==FLASH_SAVED);
    assert(Flash_LoadLog(&log)==FLASH_LOADED && log.count==0 && log.update_id==44);
}

int main(void)
{
    BmsParameters p, loaded;
    SocEstimate soc;
    LogImage log={0};
    memset(nor,0xff,sizeof(nor));
    /* 模拟旧版本记录和尾部物理脏数据。 */
    nor[CONFIG_DATA][0]='D'; nor[CONFIG_DATA][1]='8';
    assert(Flash_LoadConfig(&p)==FLASH_EMPTY && Flash_LoadSoc(&soc.value)==FLASH_EMPTY);
    assert(Flash_LoadLog(&log)==FLASH_EMPTY);
    Parameters_Defaults(&p);
    Soc_Init(&soc,200);
    assert(Flash_SaveSoc(&soc.value)==FLASH_SAVED);
    log_vectors();

    p.g_i16CalibCoefB[32]=-29;
    memcpy(p.ProductionInfor.BMS_SerialNumber,"D008-TEST",9);
    p.OtherElement.u16Sys_SeriesNum=20;
    Parameters_PackLimits(&p);
    assert(!Classic_UpgradeConfig(&p));
    p.firmware_cells=23;
    assert(Classic_UpgradeConfig(&p) && p.OtherElement.u16Sys_SeriesNum==D008_CELLS);
    assert(p.g_i16CalibCoefB[32]==-29);
    for (unsigned i=0;i<9;++i) {
        p.OtherElement.u16Soc_Ah=200+i;
        assert(save_config(&p)==FLASH_SAVED);
    }
    memcpy(original,nor,sizeof(nor));
    p.OtherElement.u16Soc_Ah=400;
    volatile unsigned tested=0;
    for (volatile unsigned byte=0;byte<4800;++byte) {
        memcpy(nor,original,sizeof(nor));
        assert(Flash_LoadConfig(&loaded)==FLASH_LOADED && loaded.OtherElement.u16Soc_Ah==208);
        if (!setjmp(power_loss)) {
            cut=byte;
            assert(save_config(&p)==FLASH_SAVED);
        }
        cut=-1;
        assert(Flash_LoadConfig(&loaded)==FLASH_LOADED);
        assert(loaded.OtherElement.u16Soc_Ah==208 || loaded.OtherElement.u16Soc_Ah==400);
        assert(!memcmp(loaded.ProductionInfor.BMS_SerialNumber,"D008-TEST",9));
        assert(loaded.g_i16CalibCoefB[32]==-29 && loaded.OtherElement.u16CBC_DelayT==2560);
        ++tested;
    }
    assert(Flash_LoadSoc(&soc.value)==FLASH_LOADED && soc.value.capacity_dah==200);
    assert(Flash_LoadLog(&log)==FLASH_LOADED && log.update_id==44);
    const unsigned latest_sector=0; /* 此轮从配置扇区 1 切回扇区 0。 */
    nor[CONFIG_DATA][latest_sector*SECTOR+35]^=0x80;
    assert(Flash_LoadConfig(&loaded)==FLASH_LOADED && loaded.OtherElement.u16Soc_Ah==208);

    chunk=16;
    deny=true;
    unsigned before=writes;
    for (unsigned i=0;i<100;++i) assert(Flash_SaveConfig(&p)==FLASH_WAIT);
    assert(writes==before && store_deferred);
    deny=false;
    assert(save_config(&p)==FLASH_SAVED);
    assert(Flash_LoadConfig(&loaded)==FLASH_LOADED && loaded.OtherElement.u16Soc_Ah==400);
    chunk=256;

    /* 提交标志已写入，但总线读回暂时失败，之后的命令递增序号。 */
    p.OtherElement.u16Soc_Ah=401;
    lost_readback=true;
    assert(save_config(&p)==FLASH_FAILED && marker_errors>=3);
    lost_readback=false;
    p.OtherElement.u16Soc_Ah=402;
    assert(save_config(&p)==FLASH_SAVED);
    assert(Flash_LoadConfig(&loaded)==FLASH_LOADED && loaded.OtherElement.u16Soc_Ah==402);
    failed=true;
    p.OtherElement.u16Soc_Ah=403;
    assert(save_config(&p)==FLASH_FAILED && !store_deferred);
    failed=false;
    assert(Flash_LoadConfig(&loaded)==FLASH_LOADED && loaded.OtherElement.u16Soc_Ah==402);
    printf("PASS Classic Flash: %u cut points, CRC, uncertain commit and independent domains\n",(unsigned)tested);
    return 0;
}
