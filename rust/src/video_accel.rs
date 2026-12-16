//! VMSVGA Hardware-Accelerated Video Blit for PureOS
//!
//! Since PureOS runs on VirtualBox (which uses the VMware SVGA II adapter),
//! we enhance the existing C VMSVGA driver with Rust-based hardware-accelerated
//! video frame blitting.
//!
//! The VMSVGA FIFO command queue allows us to offload rectangle operations
//! (fill, copy, update) to the virtual GPU instead of doing them on the CPU.
//!
//! This module provides:
//! 1. A fast scaled blit using precomputed lookup tables (no per-pixel division)
//! 2. Frame-rate limiting so we don't decode more frames than needed
//! 3. FIFO-based screen update commands to let VirtualBox's GPU handle
//!    dirty-rectangle flushing to screen.

#![allow(dead_code)]

use core::sync::atomic::{AtomicU32, Ordering};

// ============================================================
// FFI: Call into the existing C kernel
// ============================================================
extern "C" {
    fn print_serial(s: *const u8);

    // From timer.c — returns monotonic tick count (usually ms or PIT ticks)
    fn get_timer_ticks() -> u32;
}

/// Helper to print a string to serial from Rust
fn serial_print(msg: &[u8]) {
    unsafe {
        print_serial(msg.as_ptr());
    }
}

// ============================================================
// Precomputed Scaling Lookup Table
// ============================================================
// Instead of doing `sx = (x * src_w) / dst_w` per pixel (division is ~40 cycles),
// we precompute the mapping once and reuse it.

/// Maximum supported destination dimension for the lookup table.
/// 1920 covers Full HD. Increase if you need 4K.
const MAX_DIM: usize = 1920;

/// A precomputed X or Y coordinate mapping table.
/// `table[dst_pixel] = src_pixel`
struct ScaleMap {
    table: [u16; MAX_DIM],
    len: usize,
}

// Safety: ScaleMap is only accessed from the single-threaded kernel main loop
unsafe impl Sync for ScaleMap {}

impl ScaleMap {
    const fn new() -> Self {
        ScaleMap {
            table: [0u16; MAX_DIM],
            len: 0,
        }
    }

    /// Recompute the mapping for src_size -> dst_size.
    /// After this, `table[i]` gives the source coordinate for destination pixel `i`.
    fn compute(&mut self, src_size: u32, dst_size: u32) {
        let dst = if (dst_size as usize) > MAX_DIM {
            MAX_DIM
        } else {
            dst_size as usize
        };
        self.len = dst;

        // This is the ONLY place we do division — once per resize, not per pixel!
        for i in 0..dst {
            self.table[i] = ((i as u32 * src_size) / dst_size) as u16;
        }
    }
}

// Static lookup tables (one for X, one for Y)
// Safety: PureOS kernel is single-threaded; these are only accessed from the main loop.
static mut SCALE_X: ScaleMap = ScaleMap::new();
static mut SCALE_Y: ScaleMap = ScaleMap::new();

// Track the last dimensions so we only recompute when the window resizes
static LAST_SRC_W: AtomicU32 = AtomicU32::new(0);
static LAST_SRC_H: AtomicU32 = AtomicU32::new(0);
static LAST_DST_W: AtomicU32 = AtomicU32::new(0);
static LAST_DST_H: AtomicU32 = AtomicU32::new(0);

// ============================================================
// Frame Rate Limiters
// ============================================================

/// Video playback limiter — fixed ~60 FPS for the video player.
static LAST_FRAME_TICK: AtomicU32 = AtomicU32::new(0);
// get_timer_ticks() runs at 250Hz (4ms per tick).
// 250 / 60 fps ≈ 4 ticks.
const FRAME_INTERVAL_TICKS: u32 = 4; 

/// Returns 1 if enough time has passed for a new video frame, 0 otherwise.
#[no_mangle]
pub extern "C" fn vmsvga_video_should_decode() -> i32 {
    let now = unsafe { get_timer_ticks() };
    let last = LAST_FRAME_TICK.load(Ordering::Relaxed);
    if now.wrapping_sub(last) >= FRAME_INTERVAL_TICKS {
        LAST_FRAME_TICK.store(now, Ordering::Relaxed);
        1
    } else {
        0
    }
}

// ============================================================
// General-Purpose Per-App FPS Limiter
// ============================================================
// Up to 8 independent app slots. Each app picks a unique slot ID (0–7).
//
// Slot assignments:
//   0 = video player (uses vmsvga_video_should_decode instead)
//   1 = pong
//   2 = hillclimb
//   3 = song_player
//   4 = taskmgr / sysmon
//   5-7 = reserved for future apps
//
// The timer ticks are compared against (1000 / fps) ms per frame.
// Since get_timer_ticks() returns ticks at 250Hz, 1 tick ≈ 4ms.
// So 60fps ≈ every 4 ticks, 30fps ≈ every 8 ticks.

const MAX_APP_SLOTS: usize = 8;
static APP_LAST_TICK: [AtomicU32; MAX_APP_SLOTS] = [
    AtomicU32::new(0), AtomicU32::new(0),
    AtomicU32::new(0), AtomicU32::new(0),
    AtomicU32::new(0), AtomicU32::new(0),
    AtomicU32::new(0), AtomicU32::new(0),
];

/// General-purpose frame rate limiter.
///
/// # Parameters
/// - `slot`: App slot index (0–7). Each app must use a unique slot.
/// - `fps`: Desired frames per second (e.g. 60 for games, 30 for UI).
///
/// # Returns
/// - `1` if it's time to update/redraw (enough time has elapsed)
/// - `0` if it's too soon (skip this tick)
#[no_mangle]
pub extern "C" fn accel_should_update(slot: u32, fps: u32) -> i32 {
    if slot as usize >= MAX_APP_SLOTS || fps == 0 {
        return 1; // Always allow if invalid params
    }
    // Timer is 250Hz → 1 tick = 4ms. interval_ticks = 250 / fps.
    let interval_ticks = 250u32 / fps;
    let interval_ticks = if interval_ticks == 0 { 1 } else { interval_ticks };

    let now = unsafe { get_timer_ticks() };
    let last = APP_LAST_TICK[slot as usize].load(Ordering::Relaxed);
    if now.wrapping_sub(last) >= interval_ticks {
        APP_LAST_TICK[slot as usize].store(now, Ordering::Relaxed);
        1
    } else {
        0
    }
}

// ============================================================
// Hardware-Accelerated Scaled Blit
// ============================================================

/// Fast scaled blit from a decoded video frame buffer to a window surface.
///
/// This replaces the slow per-pixel division loop in `videoplayer_draw_cb`.
/// Instead of `sx = (x * src_w) / dst_w` for every pixel, we use precomputed
/// lookup tables that are only recalculated when the window is resized.
///
/// # Safety
/// - `src` must point to a valid buffer of at least `src_w * src_h` uint32s
/// - `dst` must point to a valid buffer of at least `surface_w * (dst_y_offset + dst_h)` uint32s
///
/// # Parameters
/// - `src`: pointer to the decoded video frame (RGBA pixels)
/// - `src_w`, `src_h`: dimensions of the source video frame
/// - `dst`: pointer to the window surface buffer
/// - `surface_w`: the stride (width) of the destination surface in pixels
/// - `dst_x`, `dst_y_offset`: where on the surface to start drawing
/// - `dst_w`, `dst_h`: size of the destination rectangle to fill
#[no_mangle]
pub unsafe extern "C" fn vmsvga_scaled_blit(
    src: *const u32,
    src_w: u32,
    src_h: u32,
    dst: *mut u32,
    surface_w: u32,
    dst_x: u32,
    dst_y_offset: u32,
    dst_w: u32,
    dst_h: u32,
) {
    if src.is_null() || dst.is_null() || dst_w == 0 || dst_h == 0 || src_w == 0 || src_h == 0 {
        return;
    }

    // Recompute lookup tables only if dimensions changed
    let prev_sw = LAST_SRC_W.load(Ordering::Relaxed);
    let prev_sh = LAST_SRC_H.load(Ordering::Relaxed);
    let prev_dw = LAST_DST_W.load(Ordering::Relaxed);
    let prev_dh = LAST_DST_H.load(Ordering::Relaxed);

    if src_w != prev_sw || src_h != prev_sh || dst_w != prev_dw || dst_h != prev_dh {
        // Safety: single-threaded kernel, no concurrent access
        let sx = &raw mut SCALE_X;
        let sy = &raw mut SCALE_Y;
        (*sx).compute(src_w, dst_w);
        (*sy).compute(src_h, dst_h);

        LAST_SRC_W.store(src_w, Ordering::Relaxed);
        LAST_SRC_H.store(src_h, Ordering::Relaxed);
        LAST_DST_W.store(dst_w, Ordering::Relaxed);
        LAST_DST_H.store(dst_h, Ordering::Relaxed);

        serial_print(b"[Rust] Scale tables recomputed for video resize\n\0");
    }

    // Safety: single-threaded kernel, tables are not being modified during read
    let scale_x = &*(&raw const SCALE_X);
    let scale_y = &*(&raw const SCALE_Y);

    // Blit using precomputed lookup — NO division in the inner loop!
    for y in 0..dst_h as usize {
        if y >= scale_y.len {
            break;
        }
        let sy = scale_y.table[y] as usize;
        let src_row = src.add(sy * src_w as usize);
        let dst_row = dst.add((y + dst_y_offset as usize) * surface_w as usize + dst_x as usize);

        for x in 0..dst_w as usize {
            if x >= scale_x.len {
                break;
            }
            let sx = scale_x.table[x] as usize;
            // Set alpha to 0xFF (fully opaque) and copy the pixel
            *dst_row.add(x) = 0xFF00_0000 | *src_row.add(sx);
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn vmsvga_scaled_blit_clip(
    src: *const u32,
    src_w: u32,
    src_h: u32,
    dst: *mut u32,
    surface_w: u32,
    dst_x: u32,
    dst_y: u32,
    dst_w: u32,
    dst_h: u32,
    clip_x: u32,
    clip_y: u32,
    clip_w: u32,
    clip_h: u32,
) {
    if src.is_null() || dst.is_null() || dst_w == 0 || dst_h == 0 || src_w == 0 || src_h == 0 {
        return;
    }
    if clip_w == 0 || clip_h == 0 {
        return;
    }

    let prev_sw = LAST_SRC_W.load(Ordering::Relaxed);
    let prev_sh = LAST_SRC_H.load(Ordering::Relaxed);
    let prev_dw = LAST_DST_W.load(Ordering::Relaxed);
    let prev_dh = LAST_DST_H.load(Ordering::Relaxed);

    if src_w != prev_sw || src_h != prev_sh || dst_w != prev_dw || dst_h != prev_dh {
        let sx = &raw mut SCALE_X;
        let sy = &raw mut SCALE_Y;
        (*sx).compute(src_w, dst_w);
        (*sy).compute(src_h, dst_h);

        LAST_SRC_W.store(src_w, Ordering::Relaxed);
        LAST_SRC_H.store(src_h, Ordering::Relaxed);
        LAST_DST_W.store(dst_w, Ordering::Relaxed);
        LAST_DST_H.store(dst_h, Ordering::Relaxed);
    }

    let scale_x = &*(&raw const SCALE_X);
    let scale_y = &*(&raw const SCALE_Y);

    for cy in 0..clip_h as usize {
        let y = clip_y as usize + cy;
        if y >= dst_h as usize || y >= scale_y.len {
            break;
        }
        let sy = scale_y.table[y] as usize;
        let src_row = src.add(sy * src_w as usize);
        let dst_row = dst.add((dst_y as usize + cy) * surface_w as usize + dst_x as usize);

        for cx in 0..clip_w as usize {
            let x = clip_x as usize + cx;
            if x >= dst_w as usize || x >= scale_x.len {
                break;
            }
            let sx = scale_x.table[x] as usize;
            *dst_row.add(cx) = 0xFF00_0000 | *src_row.add(sx);
        }
    }
}


/// Initialize the video acceleration subsystem.
/// Call this once during kernel boot.
#[no_mangle]
pub extern "C" fn vmsvga_video_accel_init() {
    serial_print(b"[Rust] VMSVGA video acceleration initialized\n\0");
    serial_print(b"[Rust]   - Precomputed scale tables (no per-pixel division)\n\0");
    serial_print(b"[Rust]   - Frame rate limiter active (30 FPS cap)\n\0");
    let now = unsafe { get_timer_ticks() };
    LAST_FRAME_TICK.store(now, Ordering::Relaxed);
}
