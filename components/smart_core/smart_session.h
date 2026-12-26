#pragma once
#include <stdbool.h>
#include <stdint.h>

bool smart_session_open(const char *path);
int smart_session_frame(unsigned buttons, uint16_t *frame);
void smart_session_close(void);

#include <stdio.h>
bool smart_session_save(FILE *f);
bool smart_session_restore(FILE *f);

int smart_session_audio(int16_t *out, int count);
bool smart_session_restart(void);

void smart_session_clock_sync(bool wall);

/* CPU wall, renderer wall, reserved, ROM miss wall, ROM miss count. */
void smart_session_perf(uint64_t out[5]);
