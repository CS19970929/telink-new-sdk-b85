#include "data_deal.h"
#include "dvc_bus.h"
#include "fault.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t regmap[0x91], status, fets, alarms, fail_reg=0xff;
static uint32_t ticks;
static int32_t cc2;
static int16_t cc1;
static unsigned cells=16, calibrations;
static bool calibration_stuck;

uint32_t dvc_ticks(void) {return ++ticks;}

bool dvc_read(uint8_t r,uint8_t *out,uint8_t n)
{
    if (r==fail_reg) return false;
    memcpy(out,regmap+r,n);
    if (!r) {
        out[0]=alarms;
        if (n>1) {
            out[1]=status;
            uint32_t bits=(uint32_t)cc2&0xfffffu;
            out[2]=(uint16_t)cc1>>8; out[3]=cc1;
            out[4]=bits>>12; out[5]=bits>>4; out[6]=(bits<<4)|fets;
        }
    }
    if (r==1) out[0]=status;
    if (r==6) out[0]=fets;
    if (r==0x7e) out[0]=0x9c;
    if (r==0x0f) {
        const uint8_t therm[]={0x46,0x50,0x27,0x10,0x27,0x10,0x27,0x10,0x27,0x10};
        memcpy(out,therm,sizeof(therm));
    }
    if (r>=0x1d && r<=0x4c) {
        for (unsigned i=0;i<n;i+=2) {
            unsigned channel=(r-0x1d+i)/2;
            out[i]=channel<cells ? 0x7d : 0;
            out[i+1]=0;
        }
    }
    return true;
}

bool dvc_write(uint8_t r,const uint8_t *data,uint8_t n)
{
    if (r==fail_reg) return false;
    memcpy(regmap+r,data,n);
    if (!r) alarms&=data[0];
    if (r==0x55 && (data[0]&1u)) {
        ++calibrations;
        if (!calibration_stuck) regmap[r]&=~1u;
    }
    return true;
}

bool dvc_set(uint8_t r,uint8_t value,uint8_t mask)
{
    if (r==fail_reg) return false;
    regmap[r]=(regmap[r]&~mask)|(value&mask);
    if (r==0x62 && !(value&0x40)) alarms&=~SCD;
    if (r==0x51 && !value) fets=0;
    return true;
}

DvcStartupResult dvc_startup_off(DvcStartup *startup)
{
    (void)startup;
    return dvc_set(0x51,0,0xff) ? DVC_STARTUP_OK : DVC_STARTUP_ERROR;
}

static AfeResult setup(const BmsParameters *p,bool recalibrate)
{
    Dvc_Begin(p,recalibrate);
    for (unsigned ms=0;ms<2500;ms+=5) {
        AfeResult result=Dvc_SetupStep(ms);
        if (result!=AFE_WAIT) return result;
    }
    return AFE_WAIT;
}

static void protection_groups(const BmsParameters *original)
{
    for (unsigned i=0;i<LIMIT_COUNT;++i) {
        BmsParameters p=*original;
        bool low=limit_low(i);
        p.PRT_E2ROMParas[i]=low ? (ProtectLimit){80,70,60,75,10} : (ProtectLimit){60,70,80,75,10};
        Protection s={0};
        CellInfoReport r={0};
        unsigned value=low ? 50 : 90;
        r.u16VCellMax=r.u16VCellMin=r.u16VCellTotle=value;
        r.u16TempMax=r.u16TempMin=r.u16VCellDelta=r.u16Temperature[9]=value;
        if (i==CHARGE_OC) r.raw_ma=r.calibrated_ma=-(int32_t)value*100;
        if (i==DISCHARGE_OC) r.raw_ma=r.calibrated_ma=(int32_t)value*100;
        for (unsigned ms=0;ms<=100;ms+=50) {
            if (i==SOC_LOW) Protection_SOC(&s,&p,value,ms);
            else Protection_Update(&s,&p,&r,ms);
            for (unsigned level=0;level<3;++level)
                assert(((s.active[level]&FAULT_BIT(i))!=0)==(ms==100));
        }
    }
}

int main(void)
{
    BmsParameters p;
    Parameters_Defaults(&p);
    assert(Parameters_Valid(&p));
    protection_groups(&p);
    assert(Dvc_ShuntMicroohms(&p.OtherElement)==250);
    DvcProfile encoded, profile;
    assert(Dvc_EncodeProtection(&p,&encoded) && encoded.current[9]==0x4f);
    assert(encoded.current[10]==32);
    uint16_t words[DVC_HW_WORDS];
    Dvc_ProtectionWords(&p,&encoded,words);
    assert(words[22]==6000 && words[23]==250);

    status=0xf0; cc2=-2400; cc1=-18; alarms=SCD; regmap[0x62]=0x40;
    assert(setup(&p,true)==AFE_OK && Dvc_DeadbandMa()==500 && !calibrations);
    assert(regmap[0x6a]==0xff && regmap[0x6b]==0 && regmap[0x6c]==0);
    assert(Dvc_ReadProfile(&p,&profile) && !memcmp(&profile,&encoded,sizeof(profile)));
    DvcReading d={0};
    assert(Dvc_Sample(&p,200,&d)==AFE_OK && d.raw_ma==-3000 && d.current_tick==1);
    assert(Dvc_ReverseDirection()==CHARGE);
    status=0;
    assert(Dvc_Sample(&p,400,&d)==AFE_OK && Dvc_ReverseDirection()==0);
    cells=20;
    assert(Dvc_Sample(&p,600,&d)==AFE_SERIES_MISMATCH && Dvc_ReverseDirection()==0);
    cells=16; status=0x70; cc2=80; cc1=0;
    assert(setup(&p,true)==AFE_OK && Dvc_DeadbandMa()==200 && calibrations==1);
    assert(Dvc_Sample(&p,800,&d)==AFE_OK && d.raw_ma==100 && d.zeroed_ma==0);
    regmap[0x77]=0;
    assert(Dvc_Sample(&p,1000,&d)==AFE_RESET);

    p.OtherElement.u16Sys_CS_Res=1;
    p.OtherElement.u16Sys_CS_Res_Num=10;
    assert(Parameters_Valid(&p) && Dvc_EncodeProtection(&p,&encoded) && encoded.current[9]==0x46);
    cc2=0;
    calibration_stuck=true;
    assert(setup(&p,true)==AFE_UNSAFE);
    calibration_stuck=false; regmap[0x55]&=~1u;
    status=0x80;
    assert(setup(&p,true)==AFE_OK);
    status=0x50; cc2=-2400;
    assert(Dvc_Sample(&p,0,&d)==AFE_OK && d.raw_ma==-7500);
    p.g_i16CalibCoefB[MDL_ICHG]=-102;
    p.g_i16CalibCoefB[0]=-10;
    CellInfoReport r={0};
    DataLoad(&r,&p,&d,Dvc_DeadbandMa());
    assert(r.u16VCell[0]==3190 && r.u16VCell[16]==NO_CELL);
    assert(r.u16Ichg==74 && r.ma==-7400 && r.u16Temperature[9]>500);

    Protection fault={0};
    r.u16VCellMax=3520; r.alarms=0;
    Protection_Update(&fault,&p,&r,50);
    Protection_Update(&fault,&p,&r,1050);
    assert((fault.active[0]&1u) && !(fault.active[1]&1u));
    r.u16VCellMax=3650;
    Protection_Update(&fault,&p,&r,1250);
    assert(Protection_Drive(&fault,true,0,0)==12);
    assert(Protection_Drive(&fault,true,0,15)==15);
    Protection_Update(&fault,&p,&r,2250);
    assert(Protection_Third(&fault)&1u);
    assert(Protection_Drive(&fault,true,0,15)==12);
    assert(Protection_Drive(&fault,true,DISCHARGE,12)==14);
    assert(Protection_Drive(&fault,false,DISCHARGE,12)==0);
    r.u16VCellMax=3550;
    Protection_Update(&fault,&p,&r,2450);
    Protection_Update(&fault,&p,&r,3450);
    assert(!(Protection_Third(&fault)&1u) && (fault.active[1]&1u));
    r.u16VCellMax=3500;
    Protection_Update(&fault,&p,&r,3650);
    Protection_Update(&fault,&p,&r,4650);
    assert(!(fault.active[1]&1u));

    r.raw_ma=r.calibrated_ma=150000;
    Protection_Update(&fault,&p,&r,5000);
    Protection_Update(&fault,&p,&r,5500);
    assert(Protection_Third(&fault)&FAULT_BIT(DISCHARGE_OC));
    r.raw_ma=r.calibrated_ma=0;
    Protection_Update(&fault,&p,&r,6000);
    Protection_Update(&fault,&p,&r,36499);
    assert(Protection_Third(&fault)&FAULT_BIT(DISCHARGE_OC));
    Protection_Update(&fault,&p,&r,36500);
    assert(!(Protection_Third(&fault)&FAULT_BIT(DISCHARGE_OC)));

    r.u16VCellMin=3300;
    for (unsigned i=1;i<16;++i) r.u16VCell[i]=3600;
    uint8_t first=0;
    uint32_t mask=0, seen=0;
    for (unsigned i=0;i<16;++i) {
        mask=Balance_Select(&p.OtherElement,&r,mask,&first);
        assert(mask && !(mask&(mask<<1)));
        seen|=mask;
    }
    assert(seen==0xfffeu);
    puts("PASS Classic AFE: readback, shunt, zero downgrade, mismatch, protection, reverse and balance");
    return 0;
}
