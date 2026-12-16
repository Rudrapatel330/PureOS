/*
 * video_h264.h - H.264/MP4 video decoder interface for PureOS
 *
 * Uses minimp4 for MP4 demuxing + h264bsd for H.264 Baseline decoding.
 * Provides the same video_ctx_t interface as the existing MPEG-1 decoder.
 */
#ifndef VIDEO_H264_H
#define VIDEO_H264_H

#include <stdint.h>
#include <stddef.h>

/* Forward declaration - actual type defined in video_dev.h */
typedef struct video_ctx video_ctx_t;

/* Check if a file path is an MP4/H264 file */
int video_is_mp4(const char *path);

/* Open an MP4 file for H.264 decoding */
video_ctx_t *video_h264_open(const char *path);

/* Decode next frame from H.264 stream. Returns 1 if frame decoded, 0 if not, -1 on error/EOF */
int video_h264_decode_frame(video_ctx_t *ctx);

/* Close H.264 decoder and free resources */
void video_h264_close(video_ctx_t *ctx);

#endif /* VIDEO_H264_H */
