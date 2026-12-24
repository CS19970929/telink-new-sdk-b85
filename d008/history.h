#pragma once
#include <stdbool.h>
#include <stdint.h>
enum { D008_HISTORY_DEPTH=100, HISTORY_POWER_ON=1, HISTORY_POWER_OFF=2 };
typedef enum { SAVE_DONE, SAVE_MORE, SAVE_WAIT, SAVE_ERROR } SaveStep;
void history_note(unsigned id,uint32_t ms);
void history_observe(uint16_t active,uint32_t ms);
SaveStep history_flush(void);
SaveStep history_flush_ex(bool allow_erase);
bool history_pending(void);
unsigned history_count(void);
bool history_at(unsigned newest_index,uint16_t *event);
