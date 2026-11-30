#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef enum { SAVE_DONE, SAVE_MORE, SAVE_WAIT, SAVE_ERROR } SaveStep;
void history_note(unsigned id,uint32_t ms);
void history_observe(uint16_t active,uint32_t ms);
bool history_clear(uint32_t update_id,uint32_t factory_id);
SaveStep history_flush(void);
unsigned history_count(void);
bool history_at(unsigned newest_index,uint16_t *event);
