#ifndef SOUND_AUDIO_H
#define SOUND_AUDIO_H

#include <stdint.h>

// Priority levels (higher priority device becomes active default)
#define AUDIO_PRIO_ES1370 50
#define AUDIO_PRIO_AC97   100
#define AUDIO_PRIO_VIRTIO 200
#define AUDIO_PRIO_USB    250
#define AUDIO_PRIO_HDA    300

typedef struct audio_ops {
    const char *name;
    int priority;
    void (*play_pcm)(const void *data, uint32_t size, uint32_t sample_rate,
                     uint8_t bits, uint8_t channels);
    void (*stream_pcm)(const void *data, uint32_t size, uint32_t sample_rate,
                       uint8_t bits, uint8_t channels);
    void (*stop_playback)(void);
    void (*poll)(void);
    int (*is_playback_done)(void);
    void (*get_playback_progress)(uint32_t *played_samples_out,
                                  uint32_t *total_samples_out);
    void (*start_capture)(void *buffer, uint32_t size);
    uint32_t (*read_capture)(void *buffer, uint32_t size);
    void (*stop_capture)(void);
    void (*release_capture)(int pid);
} audio_ops_t;

void audio_register_device(const audio_ops_t *ops);
const audio_ops_t *audio_get_active_device(void);
int audio_is_ready(void);

void audio_play_pcm(const void *data, uint32_t size, uint32_t sample_rate,
                    uint8_t bits, uint8_t channels);
void audio_stream_pcm(const void *data, uint32_t size, uint32_t sample_rate,
                      uint8_t bits, uint8_t channels);
void audio_stop_playback(void);
void audio_poll(void);
int audio_is_playback_done(void);
void audio_get_playback_progress(uint32_t *played_samples_out,
                                 uint32_t *total_samples_out);

void audio_start_capture(void *buffer, uint32_t size);
uint32_t audio_read_capture(void *buffer, uint32_t size);
void audio_stop_capture(void);
void audio_release_capture(int pid);

#endif // SOUND_AUDIO_H
