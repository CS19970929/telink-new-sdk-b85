#include "history.h"
#include "store.h"

enum { DEPTH=D008_HISTORY_DEPTH, MS_PER_HOUR=3600000, MS_PER_MINUTE=60000, WEEK_MS=168u*3600000u,
       HISTORY_INTERVAL_OVER_WEEK=170, HISTORY_INTERVAL_WITHIN_MINUTE=171 };
static uint16_t pending[DEPTH], previous_faults;
static unsigned first,count,last_id;
static uint32_t observed_ms,interval_ms,queued,uncertain_seq,uncertain_head;
static bool uncertain;

static void advance(uint32_t ms)
{
    uint32_t dt=ms-observed_ms;
    observed_ms=ms;
    uint32_t space=WEEK_MS+1000-interval_ms;
    interval_ms+=dt<space?dt:space;
}

void history_note(unsigned id,uint32_t ms)
{
    advance(ms);
    if (id>HISTORY_POWER_OFF && id==last_id && interval_ms<=MS_PER_MINUTE) return;
    unsigned code=0;
    if (id!=HISTORY_POWER_ON) code=interval_ms<=MS_PER_MINUTE?HISTORY_INTERVAL_WITHIN_MINUTE:interval_ms>WEEK_MS?HISTORY_INTERVAL_OVER_WEEK:(interval_ms+MS_PER_HOUR-1)/MS_PER_HOUR;
    if (count==DEPTH) {first=(first+1)%DEPTH; --count;}
    pending[(first+count)%DEPTH]=(uint16_t)(id<<8|code);
    ++count; ++queued; last_id=id; interval_ms=0;
}

void history_observe(uint16_t active,uint32_t ms)
{
    static const uint8_t ids[]={6,9,7,10,8,11,14,12,15,13,0,16,0,18,20};
    uint16_t rising=active&~previous_faults;
    previous_faults=active;
    advance(ms);
    for (unsigned i=0;i<sizeof(ids);++i)
        if ((rising&(1u<<i)) && ids[i]) history_note(ids[i],ms);
}

bool history_pending(void)
{
    return count != 0;
}

unsigned history_count(void)
{
    unsigned total=count+store_events();
    return total<DEPTH ? total : DEPTH;
}

bool history_at(unsigned i,uint16_t *event)
{
    if (!event || i>=history_count()) return false;
    if (i>=count) return store_event_at(i-count,event);
    *event=pending[(first+count-1-i)%DEPTH];
    return true;
}

SaveStep history_flush_ex(bool allow_erase)
{
    if (!store_available(EVENT_DATA) && store_open_log()==STORE_IO_ERROR) return SAVE_ERROR;
    if (uncertain) {
        /* 回读丢失时先核对上次的序号。RAM 可能已经淘汰那条事件。 */
        if (count && queued-count==uncertain_head && store_log_sequence()==uncertain_seq) {
            uint16_t latest;
            if (!store_event_at(0,&latest)) return SAVE_ERROR;
            if (pending[first]==latest) {first=(first+1)%DEPTH; --count;}
        }
        uncertain=false;
    }
    if (!count) return SAVE_DONE;
    uncertain_seq=store_log_sequence()+1u;
    uncertain_head=queued-count;
    if (!store_log_append_ex(pending[first], allow_erase)) {
        uncertain=!store_available(EVENT_DATA);
        return store_deferred ? SAVE_WAIT : SAVE_ERROR;
    }
    first=(first+1)%DEPTH; --count;
    return count ? SAVE_MORE : store_log_degraded() ? SAVE_ERROR : SAVE_DONE;
}

SaveStep history_flush(void)
{
    return history_flush_ex(true);
}
