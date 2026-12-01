#include "log_record.h"
#include <string.h>

static uint8_t BMS_LOG_RECORD[CLASSIC_LOG_COUNT][2];
static uint8_t next_event, events;
static uint32_t log_update_id, last_clock_ms, interval_ms;
static uint8_t recent[3][CLASSIC_FAULT_COUNT], recent_next[3];

void Log_Restore(const LogImage *log)
{
    memcpy(BMS_LOG_RECORD,log->events,sizeof(BMS_LOG_RECORD));
    events=log->count;
    next_event=events%CLASSIC_LOG_COUNT;
    log_update_id=log->update_id;
}

void Log_Advance(uint32_t ms)
{
    enum { MAX_GAP_MS = 7u*24u*60u*60u*1000u };
    uint32_t elapsed=ms-last_clock_ms;
    last_clock_ms=ms;
    interval_ms = elapsed>MAX_GAP_MS+1u-interval_ms ? MAX_GAP_MS+1u : interval_ms+elapsed;
}

void Log_Event(unsigned id,uint32_t ms)
{
    Log_Advance(ms);
    uint32_t interval=interval_ms;
    unsigned code=171;
    if (id==LOG_START) code=0;
    else if (interval>604800000u) code=170;
    else if (interval>60000u) code=(interval+3599999u)/3600000u;
    interval_ms=0;
    BMS_LOG_RECORD[next_event][0]=id;
    BMS_LOG_RECORD[next_event][1]=code;
    next_event=(next_event+1u)%CLASSIC_LOG_COUNT;
    if (events<CLASSIC_LOG_COUNT) ++events;
}

void Log_Image(LogImage *out)
{
    out->update_id=log_update_id; out->count=events;
    for (unsigned i=0;i<events;++i) {
        unsigned index=(next_event+CLASSIC_LOG_COUNT-events+i)%CLASSIC_LOG_COUNT;
        memcpy(out->events[i],BMS_LOG_RECORD[index],2);
    }
}

void Log_Clear(uint32_t update_id)
{
    next_event=events=0;
    interval_ms=0;
    log_update_id=update_id;
}

uint16_t Log_Word(unsigned newest)
{
    if (newest>=events) return 0;
    unsigned i=(next_event+CLASSIC_LOG_COUNT-1u-newest)%CLASSIC_LOG_COUNT;
    return ((uint16_t)BMS_LOG_RECORD[i][0]<<8)|BMS_LOG_RECORD[i][1];
}

void FaultRecord_Clear(void)
{
    memset(recent,0,sizeof(recent));
    memset(recent_next,0,sizeof(recent_next));
}

void FaultRecord_Edge(unsigned level,uint16_t rising)
{
    for (unsigned i=0;i<LIMIT_COUNT;++i) {
        if (!(rising&(1u<<i))) continue;
        recent[level][recent_next[level]]=1u+i+level*LIMIT_COUNT;
        recent_next[level]=(recent_next[level]+1u)%CLASSIC_FAULT_COUNT;
    }
}

uint8_t FaultRecord_Recent(unsigned level,unsigned newest)
{
    unsigned i=(recent_next[level]+CLASSIC_FAULT_COUNT-1u-newest)%CLASSIC_FAULT_COUNT;
    return recent[level][i];
}
