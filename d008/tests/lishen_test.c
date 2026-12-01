#include "../sif.h"
#include "../app.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

BmsParameters Parameters;
CellInfoReport g_stCellInfoReport;
SocEstimate SOC_Enhance_Element;
Protection FaultState;
BmsStatus SystemStatus;

int main(void)
{
    uint8_t p[64];
    SystemStatus.sample_ok=true;
    Soc_Init(&SOC_Enhance_Element,200);
    g_stCellInfoReport.sum_mv=48000; g_stCellInfoReport.u16TempMax=300; g_stCellInfoReport.u16TempMin=290;
    assert(sif_frame(true,0,p)==6);
#if D008_LISHEN_EXTENDED
    const uint8_t example[]={0,50,48,246,0xc0,0x18};
#else
    const uint8_t example[]={0,50,48,246,0,0x58};
#endif
    assert(!memcmp(p,example,6));
    const int32_t ma[]={INT_MIN,-127500,-127499,-500,-499,0,499,500,127499,127500,INT_MAX};
    const uint8_t expected[]={128,128,129,255,0,0,0,1,127,128,128};
    for (unsigned i=0;i<sizeof(ma)/sizeof(*ma);++i) {
        g_stCellInfoReport.ma=ma[i]; FaultState.active[2]=(1u<<CHARGE_HOT)|(1u<<OV);
        assert(sif_frame(true,0,p)==6);
        assert(p[0]==(D008_LISHEN_EXTENDED?expected[i]:0) && p[4]==(D008_LISHEN_EXTENDED?0xc7:0));
        assert((uint8_t)(p[0]+p[1]+p[2]+p[3]+p[4])==p[5]);
    }
    g_stCellInfoReport.u16TempMax=1674; assert(sif_frame(true,0,p)==6 && p[3]==127);
    g_stCellInfoReport.u16TempMax=1675; assert(!sif_frame(true,0,p));
    g_stCellInfoReport.u16TempMax=g_stCellInfoReport.u16TempMin=0;
    g_stCellInfoReport.sum_mv=499; assert(!sif_frame(true,0,p));
    g_stCellInfoReport.sum_mv=500; assert(sif_frame(true,0,p)==6 && p[2]==1 && p[3]==216);
    g_stCellInfoReport.sum_mv=255500; assert(!sif_frame(true,0,p));
    g_stCellInfoReport.sum_mv=48000; SOC_Enhance_Element.value.remaining_uas=200*UINT64_C(360000000)*101/100; assert(!sif_frame(true,0,p));
    Soc_SetPercent(&SOC_Enhance_Element,50); SystemStatus.sample_ok=false; assert(!sif_frame(true,0,p));
    printf("Lishen extended=%d: 6-byte vectors, signed current, faults, validity, checksum OK\n",D008_LISHEN_EXTENDED);
}
