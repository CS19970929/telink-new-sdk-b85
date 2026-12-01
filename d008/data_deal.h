#pragma once
#include "dvc_afe.h"

void DataLoad(CellInfoReport *report, const BmsParameters *p, const DvcReading *reading,
              unsigned deadband_ma);
bool DataLoad_Sane(const CellInfoReport *report);
