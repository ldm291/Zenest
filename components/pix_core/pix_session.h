#pragma once
#include <stdbool.h>
#include <stdint.h>

bool pix_session_open(const char *path, int64_t seconds);
int pix_session_frame(unsigned buttons, uint16_t *rgb565);
/* Result of the last successful frame call. Display settings can still force redraw. */
bool pix_session_picture_changed(void);
void pix_session_close(void);

#include <stdio.h>
bool pix_session_save(FILE *f);
bool pix_session_restore(FILE *f);

int pix_session_audio(int16_t *out, int count);
bool pix_session_restart(void);

void pix_session_clock_sync(uint32_t seconds);

bool pix_session_pet_stage(uint16_t *id, uint8_t *stage);

/* CPU wall, renderer wall, reserved, ROM miss wall, ROM miss count. */
void pix_session_perf(uint64_t out[5]);

/* File reads, prefetch hits and bytes returned since open. */
void pix_session_io(uint32_t *reads, uint32_t *hits, uint32_t *bytes);
