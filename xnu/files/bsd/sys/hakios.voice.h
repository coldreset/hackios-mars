#ifndef _SYS_HAKIOS_VOICE_H_
#define _SYS_HAKIOS_VOICE_H_

#include <stdbool.h>
#include <stdint.h>

struct hakios_qrtr_ops;
typedef void (*hakios_voice_snapshot_fn)(const char *reason);

void hakios_voice_set_snapshot(hakios_voice_snapshot_fn snapshot);
void hakios_voice_data_ready(bool ready);

void hakios_voice_open(const struct hakios_qrtr_ops *transport);
void hakios_voice_poll(void);
void hakios_voice_close(void);
int hakios_voice_dial(const char *number);
int hakios_voice_answer(uint8_t call_id);
int hakios_voice_end(uint8_t call_id);
bool hakios_voice_call_info(uint8_t *call_id, uint8_t *state);

#endif
