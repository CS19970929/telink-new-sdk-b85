#include "history.h"
#include "store.h"

enum { DEPTH=100, WEEK_MS=168u*3600000u };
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
    if (id>2 && id==last_id && interval_ms<=60000) return;
    unsigned code=0;
    if (id!=1) code=interval_ms<=60000?171:interval_ms>WEEK_MS?170:(interval_ms+3599999)/3600000;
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

bool history_clear(uint32_t update_id,uint32_t factory_id)
{
    if (!store_available(EVENT_DATA) && store_open_log()==STORE_IO_ERROR) return false;
    bool cleared=store_log_clear(update_id,factory_id);
    if (!cleared && store_available(EVENT_DATA)) return false;
    /* 清除提交结果不确定时，旧 RAM 事件不得写入可能已生效的下一代。 */
    first=count=last_id=0;
    interval_ms=0;
    uncertain=false;
    return cleared;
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

SaveStep history_flush(void)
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
    if (!store_log_append(pending[first])) {
        uncertain=!store_available(EVENT_DATA);
        return store_deferred ? SAVE_WAIT : SAVE_ERROR;
    }
    first=(first+1)%DEPTH; --count;
    return count ? SAVE_MORE : store_log_degraded() ? SAVE_ERROR : SAVE_DONE;
}
