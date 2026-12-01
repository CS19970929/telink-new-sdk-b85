#include "classic_upgrade.h"

bool Classic_UpgradeConfig(BmsParameters *p)
{
    bool changed=p->firmware_cells!=D008_CELLS;
    if (changed) {
        p->firmware_cells=D008_CELLS;
        p->OtherElement.u16Sys_SeriesNum=D008_CELLS;
        Parameters_PackLimits(p);
    }
    const uint32_t id=D008_CONFIG_UPDATE_ID;
    if (id<=p->update_id) return changed;
    if (D008_RESET_CONFIG) {
        ProductionInfo serial=p->ProductionInfor;
        Parameters_Defaults(p);
        p->ProductionInfor=serial;
    }
    const uint16_t previous_series=p->OtherElement.u16Sys_SeriesNum;
    D008_APPLY_CONFIG_UPDATE(p);
    if (p->OtherElement.u16Sys_SeriesNum!=previous_series) Parameters_PackLimits(p);
    p->update_id=id;
    return true;
}

bool Classic_UpgradeSoc(SocEstimate *soc)
{
    const uint32_t id=D008_SOC_UPDATE_ID;
    if (id<=soc->value.update_id) return false;
    if (D008_UPDATE_SOC_PERCENT<=100) Soc_SetPercent(soc,D008_UPDATE_SOC_PERCENT);
    if (D008_UPDATE_CYCLES<=SOC_MAX_CYCLES) Soc_SetCycles(soc,D008_UPDATE_CYCLES);
    soc->value.update_id=id;
    return true;
}

bool Classic_UpgradeLog(LogImage *log)
{
    const uint32_t id=D008_LOG_UPDATE_ID;
    if (id<=log->update_id) return false;
    log->count=0;
    log->update_id=id;
    return true;
}
