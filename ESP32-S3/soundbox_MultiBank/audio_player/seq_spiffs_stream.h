// Gapless sequential SPIFFS reader: concatenate multiple small MP3 files without rebuilding pipeline
#pragma once
#include "audio_element.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *uris;     // Array of file paths (must stay valid during playback)
    int count;             // Number of paths
    // Optional tunables (0 -> default)
    int task_stack;
    int task_prio;
    int task_core;
    int out_rb_size;
    int buffer_len;        // internal element buffer len
} seq_spiffs_cfg_t;

audio_element_handle_t seq_spiffs_stream_init(const seq_spiffs_cfg_t *cfg);

#ifdef __cplusplus
}
#endif
