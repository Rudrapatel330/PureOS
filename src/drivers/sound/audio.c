#include "audio.h"
#include "../../kernel/diag/bootlog.h"

extern void print_serial(const char *str);

#define MAX_AUDIO_DEVICES 8
static const audio_ops_t *g_audio_devices[MAX_AUDIO_DEVICES];
static int g_audio_device_count = 0;
static const audio_ops_t *g_active_audio = 0;

void audio_register_device(const audio_ops_t *ops) {
    if (!ops || !ops->name) return;

    for (int i = 0; i < g_audio_device_count; i++) {
        if (g_audio_devices[i] == ops) return;
    }

    if (g_audio_device_count < MAX_AUDIO_DEVICES) {
        g_audio_devices[g_audio_device_count++] = ops;
    }

    if (!g_active_audio || ops->priority > g_active_audio->priority) {
        g_active_audio = ops;
        print_serial("AUDIO: Active device -> ");
        print_serial(ops->name);
        print_serial("\n");
        bootlogf("AUDIO: Active backend=%s (prio=%d)", ops->name, ops->priority);
    }
}

const audio_ops_t *audio_get_active_device(void) {
    return g_active_audio;
}

int audio_is_ready(void) {
    return g_active_audio != 0;
}

void audio_play_pcm(const void *data, uint32_t size, uint32_t sample_rate,
                    uint8_t bits, uint8_t channels) {
    if (g_active_audio && g_active_audio->play_pcm) {
        g_active_audio->play_pcm(data, size, sample_rate, bits, channels);
    }
}

void audio_stream_pcm(const void *data, uint32_t size, uint32_t sample_rate,
                      uint8_t bits, uint8_t channels) {
    if (g_active_audio && g_active_audio->stream_pcm) {
        g_active_audio->stream_pcm(data, size, sample_rate, bits, channels);
    }
}

void audio_stop_playback(void) {
    if (g_active_audio && g_active_audio->stop_playback) {
        g_active_audio->stop_playback();
    }
}

void audio_poll(void) {
    if (g_active_audio && g_active_audio->poll) {
        g_active_audio->poll();
    }
}

int audio_is_playback_done(void) {
    if (g_active_audio && g_active_audio->is_playback_done) {
        return g_active_audio->is_playback_done();
    }
    return 0;
}

void audio_get_playback_progress(uint32_t *played_samples_out,
                                 uint32_t *total_samples_out) {
    if (played_samples_out) *played_samples_out = 0;
    if (total_samples_out) *total_samples_out = 0;
    if (g_active_audio && g_active_audio->get_playback_progress) {
        g_active_audio->get_playback_progress(played_samples_out, total_samples_out);
    }
}

void audio_start_capture(void *buffer, uint32_t size) {
    if (g_active_audio && g_active_audio->start_capture) {
        g_active_audio->start_capture(buffer, size);
    }
}

uint32_t audio_read_capture(void *buffer, uint32_t size) {
    if (g_active_audio && g_active_audio->read_capture) {
        return g_active_audio->read_capture(buffer, size);
    }
    return 0;
}

void audio_stop_capture(void) {
    if (g_active_audio && g_active_audio->stop_capture) {
        g_active_audio->stop_capture();
    }
}

void audio_release_capture(int pid) {
    for (int i = 0; i < g_audio_device_count; i++) {
        if (g_audio_devices[i] && g_audio_devices[i]->release_capture) {
            g_audio_devices[i]->release_capture(pid);
        }
    }
}
