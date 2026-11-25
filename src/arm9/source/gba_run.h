// OpenDSi GBA runner on the DSi. Clean-room code.
#ifndef ODSI_GBA_RUN_H
#define ODSI_GBA_RUN_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t frames;
    unsigned long long instructions;
    uint32_t real_ms;
    uint32_t fps_x10;
    int stop;
    uint32_t stop_pc;
    uint32_t page_misses;
    char reason[48];
} gba_run_result_t;

// Runs the GBA core for max_frames frames. B stops it.
// Returns true when the frame limit was reached without a fault.
bool gba_run_probe(const char *path, uint32_t max_frames, int save_type, gba_run_result_t *out);

#endif
