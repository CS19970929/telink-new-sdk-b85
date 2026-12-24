#include "../history.h"
#include "../store.h"
#include <assert.h>
#include <stdio.h>

static uint16_t seen[120];
static unsigned used;
static bool permit;
bool store_deferred;
bool store_available(Domain d) {return d==EVENT_DATA;}
StoreResult store_open_log(void) {return STORE_VALID;}
bool store_log_degraded(void) {return false;}
unsigned store_events(void) {return used;}
uint32_t store_log_sequence(void) {return used;}
bool store_event_at(unsigned i,uint16_t *event)
{
    if (i>=used) return false;
    *event=seen[used-1-i];
    return true;
}
bool store_log_append(uint16_t event)
{
    if (!permit) return false;
    seen[used++]=event; return true;
}
bool store_log_append_ex(uint16_t event, bool allow_erase)
{
    (void)allow_erase;
    return store_log_append(event);
}

int main(void)
{
    uint32_t start=UINT32_MAX-1000u;
    history_note(1,start);
    history_observe((1u<<OV)|(1u<<DISCHARGE_OC),start+100);
    uint16_t event;
    assert(history_count()==3 && !used);
    assert(history_at(0,&event) && event==0x0bab);
    assert(history_flush()==SAVE_ERROR);
    store_deferred=true;
    assert(history_flush()==SAVE_WAIT && history_count()==3 && !used);
    permit=true; store_deferred=false;
    assert(history_flush()==SAVE_MORE && used==1);
    assert(history_at(2,&event) && event==0x0100); /* 已合并 RAM 和 Flash。 */
    assert(history_flush()==SAVE_MORE && history_flush()==SAVE_DONE);
    assert(used==3 && seen[0]==0x0100 && seen[1]==0x06ab && seen[2]==0x0bab);
    history_observe(0,start+10300);
    history_observe(1u<<DISCHARGE_OC,start+10400);
    assert(history_flush()==SAVE_DONE && used==3);
    history_note(2,start+3610600);
    assert(history_flush()==SAVE_DONE && seen[3]==0x0202);
    for (unsigned i=0;i<101;++i) history_note(6+i%2,start+3610700+i);
    assert(history_count()==100 && history_at(99,&event) && event==0x07ab);
    for (unsigned i=0;i<100;++i) assert(history_flush()==(i<99?SAVE_MORE:SAVE_DONE));
    assert(used==104 && seen[4]==0x07ab && seen[103]==0x06ab);
    puts("PASS history: continuity, bounded depth, checkpoint, RAM and flash merge");
}
