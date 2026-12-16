/*
 * video_h264.c - H.264/MP4 video decoder for PureOS
 *
 * Integrates minimp4 (MP4 demuxer) + h264bsd (H.264 decoder)
 * to play standard .mp4 H.264 Baseline videos at native resolution.
 */

/* minimp4 implementation (single-header library) */
#define MINIMP4_IMPLEMENTATION
#include "video_h264.h"
#include "video_dev.h"
#include "../../fs/vfs.h"
#include "../../kernel/mm/heap.h"
#include "../../kernel/string.h"
#include "../../lib/minimp4.h"
#include "../../lib/h264bsd/src/h264bsd_decoder.h"
#include "../../lib/h264bsd/src/h264bsd_util.h"

extern void print_serial(const char *str);
extern void print_serial_hex(uint32_t val);

/* Internal state for H.264 decoding */
typedef struct {
    storage_t *decoder;         /* h264bsd decoder state */
    uint8_t   *file_data;       /* entire MP4 file in memory */
    uint32_t   file_size;       /* file size in bytes */
    MP4D_demux_t mp4;           /* minimp4 demuxer state */
    int        video_track;     /* index of the video track */
    uint32_t   current_sample;  /* current sample/frame index */
    uint32_t   total_samples;   /* total samples in video track */
    int        headers_ready;   /* h264bsd headers initialized */
    uint8_t   *nal_buffer;      /* buffer for Annex-B NAL units */
    uint32_t   nal_buffer_size; /* size of NAL buffer */
} h264_state_t;

/* Callback for minimp4 to read data from our in-memory buffer */
static int mp4_read_callback(int64_t offset, void *buffer, size_t size, void *token) {
    h264_state_t *state = (h264_state_t *)token;
    if (!state || !state->file_data)
        return 1; /* error */
    if (offset < 0 || (uint64_t)(offset + size) > state->file_size)
        return 1; /* out of bounds */
    memcpy(buffer, state->file_data + offset, size);
    return 0; /* success */
}

/* Check if a path ends with .mp4 or .MP4 */
int video_is_mp4(const char *path) {
    if (!path) return 0;
    int len = 0;
    const char *p = path;
    while (*p) { len++; p++; }
    if (len < 4) return 0;
    const char *ext = path + len - 4;
    if ((ext[0] == '.' || ext[0] == '.') &&
        (ext[1] == 'm' || ext[1] == 'M') &&
        (ext[2] == 'p' || ext[2] == 'P') &&
        (ext[3] == '4' || ext[3] == '4'))
        return 1;
    return 0;
}

/* Convert AVCC NAL format (length-prefixed) to Annex-B (start-code prefixed) */
static uint32_t avcc_to_annexb(const uint8_t *avcc_data, uint32_t avcc_size,
                                uint8_t *out, uint32_t out_max,
                                int nal_length_size) {
    uint32_t pos = 0;
    uint32_t out_pos = 0;

    if (avcc_size >= 4 && avcc_data[0] == 0 && avcc_data[1] == 0 && 
        ((avcc_data[2] == 0 && avcc_data[3] == 1) || avcc_data[2] == 1)) {
        if (avcc_size > out_max) return 0;
        memcpy(out, avcc_data, avcc_size);
        return avcc_size;
    }

    while (pos < avcc_size) {
        /* Read NAL length (big-endian, nal_length_size bytes) */
        uint32_t nal_len = 0;
        for (int i = 0; i < nal_length_size; i++) {
            if (pos >= avcc_size) break;
            nal_len = (nal_len << 8) | avcc_data[pos++];
        }
        if (nal_len == 0 || pos + nal_len > avcc_size)
            break;
        if (out_pos + 4 + nal_len > out_max)
            break;

        /* Write Annex-B start code */
        out[out_pos++] = 0x00;
        out[out_pos++] = 0x00;
        out[out_pos++] = 0x00;
        out[out_pos++] = 0x01;

        /* Copy NAL data */
        memcpy(out + out_pos, avcc_data + pos, nal_len);
        out_pos += nal_len;
        pos += nal_len;
    }
    return out_pos;
}

/* Feed SPS/PPS from DSI (DecoderSpecificInfo) to h264bsd */
static int feed_sps_pps(h264_state_t *state, const MP4D_demux_t *mp4, int track) {
    const void *sps_data;
    const void *pps_data;
    int sps_bytes, pps_bytes;
    u32 readBytes;

    /* Feed all SPS */
    int sps_idx = 0;
    while ((sps_data = MP4D_read_sps(mp4, track, sps_idx, &sps_bytes)) != NULL) {
        /* Convert to Annex-B format with start code */
        uint32_t annexb_size = sps_bytes + 4;
        uint8_t *annexb = kmalloc(annexb_size);
        if (!annexb) return -1;

        annexb[0] = 0x00;
        annexb[1] = 0x00;
        annexb[2] = 0x00;
        annexb[3] = 0x01;
        memcpy(annexb + 4, sps_data, sps_bytes);

        u32 result = h264bsdDecode(state->decoder, annexb, annexb_size, 0, &readBytes);
        kfree(annexb);

        if (result == H264BSD_HDRS_RDY) {
            state->headers_ready = 1;
            print_serial("H264: SPS headers ready\n");
        } else if (result == H264BSD_ERROR || result == H264BSD_PARAM_SET_ERROR) {
            print_serial("H264: SPS decode error\n");
        }
        sps_idx++;
    }

    /* Feed all PPS */
    int pps_idx = 0;
    while ((pps_data = MP4D_read_pps(mp4, track, pps_idx, &pps_bytes)) != NULL) {
        uint32_t annexb_size = pps_bytes + 4;
        uint8_t *annexb = kmalloc(annexb_size);
        if (!annexb) return -1;

        annexb[0] = 0x00;
        annexb[1] = 0x00;
        annexb[2] = 0x00;
        annexb[3] = 0x01;
        memcpy(annexb + 4, pps_data, pps_bytes);

        u32 result = h264bsdDecode(state->decoder, annexb, annexb_size, 0, &readBytes);
        kfree(annexb);

        if (result == H264BSD_ERROR || result == H264BSD_PARAM_SET_ERROR) {
            print_serial("H264: PPS decode error\n");
        }
        pps_idx++;
    }

    return 0;
}

/* Open an MP4 file for H.264 decoding */
video_ctx_t *video_h264_open(const char *path) {
    print_serial("H264: Opening ");
    print_serial(path);
    print_serial("\n");

    /* Open and read file into memory */
    int fd = vfs_open(path, 0);
    if (fd < 0) {
        print_serial("H264: Failed to open file\n");
        return NULL;
    }

    uint32_t size = vfs_lseek(fd, 0, 2); /* SEEK_END */
    vfs_lseek(fd, 0, 0);                 /* SEEK_SET */

    if (size == 0 || size > 256 * 1024 * 1024) { /* 256MB limit for H.264 */
        if (size > 0)
            print_serial("H264: File too large (>256MB)\n");
        vfs_close(fd);
        return NULL;
    }

    uint8_t *file_data = kmalloc(size);
    if (!file_data) {
        print_serial("H264: Failed to allocate file buffer\n");
        vfs_close(fd);
        return NULL;
    }

    vfs_read(fd, file_data, size);
    vfs_close(fd);

    /* Allocate internal state */
    h264_state_t *state = kmalloc(sizeof(h264_state_t));
    if (!state) {
        kfree(file_data);
        return NULL;
    }
    memset(state, 0, sizeof(h264_state_t));
    state->file_data = file_data;
    state->file_size = size;

    /* Parse MP4 container */
    if (!MP4D_open(&state->mp4, mp4_read_callback, state, size)) {
        print_serial("H264: Failed to parse MP4 container\n");
        kfree(file_data);
        kfree(state);
        return NULL;
    }

    /* Find the H.264 video track */
    state->video_track = -1;
    for (unsigned int i = 0; i < state->mp4.track_count; i++) {
        MP4D_track_t *track = &state->mp4.track[i];
        if (track->handler_type == MP4D_HANDLER_TYPE_VIDE &&
            track->object_type_indication == MP4_OBJECT_TYPE_AVC) {
            state->video_track = i;
            state->total_samples = track->sample_count;
            print_serial("H264: Found AVC video track\n");
            break;
        }
    }

    if (state->video_track < 0) {
        print_serial("H264: No H.264 video track found\n");
        MP4D_close(&state->mp4);
        kfree(file_data);
        kfree(state);
        return NULL;
    }

    /* Initialize H.264 decoder */
    state->decoder = h264bsdAlloc();
    if (!state->decoder) {
        print_serial("H264: Failed to allocate decoder\n");
        MP4D_close(&state->mp4);
        kfree(file_data);
        kfree(state);
        return NULL;
    }

    if (h264bsdInit(state->decoder, 1) != HANTRO_OK) {
        print_serial("H264: Decoder init failed\n");
        h264bsdFree(state->decoder);
        MP4D_close(&state->mp4);
        kfree(file_data);
        kfree(state);
        return NULL;
    }

    /* Feed SPS/PPS from MP4 DSI */
    if (feed_sps_pps(state, &state->mp4, state->video_track) < 0) {
        print_serial("H264: SPS/PPS feed failed\n");
        h264bsdShutdown(state->decoder);
        h264bsdFree(state->decoder);
        MP4D_close(&state->mp4);
        kfree(file_data);
        kfree(state);
        return NULL;
    }

    /* Allocate NAL buffer (large enough for any single sample) */
    state->nal_buffer_size = 8 * 1024 * 1024; /* 8MB for 4K frames */
    state->nal_buffer = kmalloc(state->nal_buffer_size);
    if (!state->nal_buffer) {
        print_serial("H264: Failed to allocate NAL buffer\n");
        h264bsdShutdown(state->decoder);
        h264bsdFree(state->decoder);
        MP4D_close(&state->mp4);
        kfree(file_data);
        kfree(state);
        return NULL;
    }

    /* Create the video_ctx_t to return */
    video_ctx_t *ctx = kmalloc(sizeof(video_ctx_t));
    if (!ctx) {
        kfree(state->nal_buffer);
        h264bsdShutdown(state->decoder);
        h264bsdFree(state->decoder);
        MP4D_close(&state->mp4);
        kfree(file_data);
        kfree(state);
        return NULL;
    }
    memset(ctx, 0, sizeof(video_ctx_t));

    /* Get dimensions from h264bsd if headers are ready */
    if (state->headers_ready) {
        ctx->width = h264bsdPicWidth(state->decoder) * 16;
        ctx->height = h264bsdPicHeight(state->decoder) * 16;
    } else {
        /* Fall back to MP4 track info */
        ctx->width = state->mp4.track[state->video_track].SampleDescription.video.width;
        ctx->height = state->mp4.track[state->video_track].SampleDescription.video.height;
    }

    /* Allocate frame buffer */
    ctx->frame_buffer = kmalloc(ctx->width * ctx->height * 4);
    if (ctx->frame_buffer) memset(ctx->frame_buffer, 0, ctx->width * ctx->height * 4);
    if (!ctx->frame_buffer) {
        print_serial("H264: Failed to allocate frame buffer\n");
        kfree(state->nal_buffer);
        h264bsdShutdown(state->decoder);
        h264bsdFree(state->decoder);
        MP4D_close(&state->mp4);
        kfree(file_data);
        kfree(state);
        kfree(ctx);
        return NULL;
    }

    ctx->plm = state;  /* Store h264_state_t in the plm field (repurposed) */
    ctx->buffer = file_data;
    ctx->size = size;
    ctx->framerate = 30.0f; /* Default; could compute from MP4 timescale */
    ctx->is_playing = 1;
    ctx->decoder_type = VIDEO_TYPE_H264;

    print_serial("H264: Opened successfully, ");
    /* We can't easily print dimensions without printf, so just confirm */
    print_serial("ready to decode\n");

    return ctx;
}

/* Decode next H.264 frame */
int video_h264_decode_frame(video_ctx_t *ctx) {
    if (!ctx || !ctx->plm)
        return -1;

    h264_state_t *state = (h264_state_t *)ctx->plm;

    if (state->current_sample >= state->total_samples)
        return -1; /* EOF */

    /* Get sample offset and size from MP4 */
    unsigned int frame_bytes;
    unsigned int timestamp, duration;
    MP4D_file_offset_t offset = MP4D_frame_offset(
        &state->mp4, state->video_track, state->current_sample,
        &frame_bytes, &timestamp, &duration);

    if (frame_bytes == 0 || offset + frame_bytes > state->file_size) {
        state->current_sample++;
        return 0; /* skip corrupt sample */
    }

    /* Get pointer to raw sample data in memory */
    const uint8_t *sample_data = state->file_data + offset;

    /* NAL length size is typically 4 bytes. 
       We cannot read track->dsi[4] here because minimp4 overwrites the DSI buffer 
       with its own format during parsing! */
    int nal_length_size = 4;

    /* Convert AVCC format to Annex-B NAL units */
    uint32_t annexb_size = avcc_to_annexb(
        sample_data, frame_bytes,
        state->nal_buffer, state->nal_buffer_size,
        nal_length_size);

    if (annexb_size == 0) {
        state->current_sample++;
        return 0; /* conversion failed, skip */
    }

    /* Feed NAL data to h264bsd decoder */
    uint32_t bytes_remaining = annexb_size;
    uint8_t *data_ptr = state->nal_buffer;
    int got_picture = 0;

    while (bytes_remaining > 0) {
        u32 readBytes = 0;
        u32 result = h264bsdDecode(state->decoder, data_ptr, bytes_remaining,
                                    state->current_sample, &readBytes);

        switch (result) {
            case H264BSD_PIC_RDY: {
                /* A picture has been decoded! */
                u32 picId, isIdr, numErrMbs;
                u32 *rgba = h264bsdNextOutputPictureBGRA(
                    state->decoder, &picId, &isIdr, &numErrMbs);

                if (rgba) {
                    /* Update dimensions in case they changed */
                    uint32_t w = h264bsdPicWidth(state->decoder) * 16;
                    uint32_t h = h264bsdPicHeight(state->decoder) * 16;

                    if (w != ctx->width || h != ctx->height) {
                        ctx->width = w;
                        ctx->height = h;
                        /* Reallocate frame buffer */
                        kfree(ctx->frame_buffer);
                        ctx->frame_buffer = kmalloc(w * h * 4);
                        if (ctx->frame_buffer) memset(ctx->frame_buffer, 0, w * h * 4);
                    }

                    if (ctx->frame_buffer) {
                        memcpy(ctx->frame_buffer, rgba, w * h * 4);
                    }
                    got_picture = 1;
                }
                break;
            }
            case H264BSD_HDRS_RDY: {
                state->headers_ready = 1;
                uint32_t w = h264bsdPicWidth(state->decoder) * 16;
                uint32_t h = h264bsdPicHeight(state->decoder) * 16;
                if (w > 0 && h > 0 && (w != ctx->width || h != ctx->height)) {
                    ctx->width = w;
                    ctx->height = h;
                    kfree(ctx->frame_buffer);
                    ctx->frame_buffer = kmalloc(w * h * 4);
                    if (ctx->frame_buffer) memset(ctx->frame_buffer, 0, w * h * 4);
                }
                break;
            }
            case H264BSD_RDY:
                /* More data needed, continue */
                break;
            case H264BSD_ERROR:
                print_serial("H264: Decode Error\n");
                break;
            case H264BSD_PARAM_SET_ERROR:
                print_serial("H264: Param Set Error\n");
                break;
            case H264BSD_MEMALLOC_ERROR:
                print_serial("H264: Memory allocation error during decode\n");
                return -1;
        }

        if (readBytes >= bytes_remaining)
            break;
        data_ptr += readBytes;
        bytes_remaining -= readBytes;
    }

    state->current_sample++;
    return got_picture ? 1 : 0;
}

/* Close H.264 decoder */
void video_h264_close(video_ctx_t *ctx) {
    if (!ctx) return;

    h264_state_t *state = (h264_state_t *)ctx->plm;
    if (state) {
        if (state->nal_buffer)
            kfree(state->nal_buffer);
        if (state->decoder) {
            h264bsdShutdown(state->decoder);
            h264bsdFree(state->decoder);
        }
        MP4D_close(&state->mp4);
        /* file_data is stored in ctx->buffer and freed below */
        kfree(state);
    }

    if (ctx->frame_buffer)
        kfree(ctx->frame_buffer);
    if (ctx->buffer)
        kfree(ctx->buffer);
    kfree(ctx);
}
