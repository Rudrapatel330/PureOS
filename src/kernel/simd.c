#include "simd.h"
#include "string.h"

void simd_fill_32(uint32_t *dest, uint32_t value, size_t count) {
  if (count == 0)
    return;

  // Fill until 16-byte aligned
  while (((uintptr_t)dest & 15) && count > 0) {
    *dest++ = value;
    count--;
  }

  if (count >= 4) {
    size_t chunks = count / 4;
    __asm__ volatile("movd %[val], %%xmm0\n\t"
                     "pshufd $0, %%xmm0, %%xmm0\n\t" // Broadcast
                     "1:\n\t"
                     "movdqa %%xmm0, (%[dest])\n\t"
                     "add $16, %[dest]\n\t"
                     "dec %[chunks]\n\t"
                     "jnz 1b\n\t"
                     : [dest] "+r"(dest), [chunks] "+r"(chunks)
                     : [val] "r"(value)
                     : "xmm0", "memory");
    count %= 4;
    __asm__ volatile("sfence" ::: "memory");
  }

  while (count > 0) {
    *dest++ = value;
    count--;
  }
}

void simd_memcpy_32(uint32_t *dest, const uint32_t *src, size_t count) {
  if (count == 0)
    return;

  // If aligned and same offset, use fastest path
  if ((((uintptr_t)dest & 15) == ((uintptr_t)src & 15)) && count >= 4) {
    while (((uintptr_t)dest & 15) && count > 0) {
      *dest++ = *src++;
      count--;
    }

    size_t chunks = count / 4;
    if (chunks > 0) {
      __asm__ volatile(
          "1:\n\t"
          "movaps (%[src]), %%xmm0\n\t"
          "movdqa %%xmm0, (%[dest])\n\t"
          "add $16, %[src]\n\t"
          "add $16, %[dest]\n\t"
          "dec %[chunks]\n\t"
          "jnz 1b\n\t"
          : [dest] "+r"(dest), [src] "+r"(src), [chunks] "+r"(chunks)
          :
          : "xmm0", "memory");
      count %= 4;
      __asm__ volatile("sfence" ::: "memory");
    }
  } else if (count >= 4) {
    // Unaligned path using movups
    size_t chunks = count / 4;
    __asm__ volatile("1:\n\t"
                     "movups (%[src]), %%xmm0\n\t"
                     "movups %%xmm0, (%[dest])\n\t"
                     "add $16, %[src]\n\t"
                     "add $16, %[dest]\n\t"
                     "dec %[chunks]\n\t"
                     "jnz 1b\n\t"
                     : [dest] "+r"(dest), [src] "+r"(src), [chunks] "+r"(chunks)
                     :
                     : "xmm0", "memory");
    count %= 4;
    __asm__ volatile("sfence" ::: "memory");
  }

  while (count > 0) {
    *dest++ = *src++;
    count--;
  }
}

void simd_clear_buffer(uint32_t *dest, uint32_t *src, size_t count) {
  simd_memcpy_32(dest, src, count);
}

// SIMD Alpha Blending for 32-bit ARGB (Coverage / Straight Porter-Duff Over)
// Formula: out.rgb = (src * eff_a + dst * (255 - eff_a)) / 255, out.a = 0xFF
void simd_blend_32(uint32_t *dest, const uint32_t *src, uint8_t global_alpha,
                   size_t count) {
  if (count == 0 || global_alpha == 0)
    return;

  uint32_t g_alpha = global_alpha;
  uint32_t val_255 = 255;
  uint32_t alpha_mask = 0xFF000000U;

  size_t chunks = count / 2; // Process 2 pixels at a time
  if (chunks > 0) {
    __asm__ volatile(
        "pxor %%xmm7, %%xmm7\n\t"        // xmm7 = 0 (for unpacking)
        "movd %[am], %%xmm3\n\t"         // xmm3 = [0xFF000000, ...]
        "pshufd $0x00, %%xmm3, %%xmm3\n\t"
        "movd %[ga], %%xmm6\n\t"         // xmm6 = [0,0,0,0,0,0,0,global_alpha]
        "pshuflw $0, %%xmm6, %%xmm6\n\t" // Broadcast global_alpha to lower 4 words
        "punpcklqdq %%xmm6, %%xmm6\n\t"  // Broadcast to all 8 16-bit words

        "movd %[ff], %%xmm5\n\t"
        "pshuflw $0, %%xmm5, %%xmm5\n\t"
        "punpcklqdq %%xmm5, %%xmm5\n\t"  // xmm5 = [255 x 8 words]

        "1:\n\t"
        "movq (%[s]), %%xmm0\n\t" // Load 2 pixels (8 bytes) from src
        "movq (%[d]), %%xmm1\n\t" // Load 2 pixels (8 bytes) from dest

        "punpcklbw %%xmm7, %%xmm0\n\t" // Unpack src: 8-bit to 16-bit
        "punpcklbw %%xmm7, %%xmm1\n\t" // Unpack dest: 8-bit to 16-bit

        // Calculate effective_alpha = (src_alpha * global_alpha) / 255
        "movaps %%xmm0, %%xmm2\n\t"
        "pshuflw $0xFF, %%xmm2, %%xmm2\n\t" // Broadcast A0 to lower 4 words
        "pshufhw $0xFF, %%xmm2, %%xmm2\n\t" // Broadcast A1 to upper 4 words

        "pmullw %%xmm6, %%xmm2\n\t" // xmm2 = src_alpha * global_alpha

        // Accurate / 255: (x + (x >> 8) + 1) >> 8
        "movaps %%xmm2, %%xmm4\n\t"
        "psrlw $8, %%xmm4\n\t"
        "paddw %%xmm4, %%xmm2\n\t"
        "pcmpeqw %%xmm4, %%xmm4\n\t"
        "psrlw $15, %%xmm4\n\t" // xmm4 = 1
        "paddw %%xmm4, %%xmm2\n\t"
        "psrlw $8, %%xmm2\n\t" // xmm2 = eff_a

        "movaps %%xmm5, %%xmm4\n\t"
        "psubw %%xmm2, %%xmm4\n\t"  // xmm4 = inv_effective_alpha = 255 - eff_a

        // Blend: (src * effective_alpha + dest * inv_effective_alpha)
        "pmullw %%xmm2, %%xmm0\n\t"
        "pmullw %%xmm4, %%xmm1\n\t"
        "paddw %%xmm1, %%xmm0\n\t"

        // Accurate / 255: (x + (x >> 8) + 1) >> 8
        "movaps %%xmm0, %%xmm2\n\t"
        "psrlw $8, %%xmm2\n\t"
        "paddw %%xmm2, %%xmm0\n\t"

        "pcmpeqw %%xmm2, %%xmm2\n\t"
        "psrlw $15, %%xmm2\n\t"
        "paddw %%xmm2, %%xmm0\n\t"
        "psrlw $8, %%xmm0\n\t"
        "packuswb %%xmm7, %%xmm0\n\t"
        "por %%xmm3, %%xmm0\n\t"      // Pin output scanout alpha to 0xFF
        "movq %%xmm0, (%[d])\n\t"

        "add $8, %[s]\n\t"
        "add $8, %[d]\n\t"
        "dec %[chunks]\n\t"
        "jnz 1b\n\t"
        : [d] "+r"(dest), [s] "+r"(src), [chunks] "+r"(chunks)
        : [ga] "r"(g_alpha), [ff] "r"(val_255), [am] "r"(alpha_mask)
        : "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
          "memory");
    count %= 2;
  }

  if (count > 0) {
    uint8_t a = global_alpha;
    uint32_t s = *src;
    uint32_t d = *dest;

    uint32_t src_a = (s >> 24) & 0xFF;
    uint32_t sum_a = src_a * a;
    uint32_t eff_a = (sum_a + (sum_a >> 8) + 1) >> 8;

    if (eff_a == 0)
      return;
    if (eff_a >= 255) {
      *dest = s | 0xFF000000U;
      return;
    }

    uint32_t inv_a = 255 - eff_a;
    uint32_t sum_r = ((s >> 16) & 0xFF) * eff_a + ((d >> 16) & 0xFF) * inv_a;
    uint32_t sum_g = ((s >> 8) & 0xFF) * eff_a + ((d >> 8) & 0xFF) * inv_a;
    uint32_t sum_b = (s & 0xFF) * eff_a + (d & 0xFF) * inv_a;

    uint32_t r = (sum_r + (sum_r >> 8) + 1) >> 8;
    uint32_t g = (sum_g + (sum_g >> 8) + 1) >> 8;
    uint32_t b = (sum_b + (sum_b >> 8) + 1) >> 8;
    *dest = 0xFF000000U | (r << 16) | (g << 8) | b;
  }
}

// Linux DRM_MODE_BLEND_PIXEL_NONE: ignore pixel alpha, blend solely with global_alpha
void simd_blend_pixel_none_32(uint32_t *dest, const uint32_t *src,
                              uint8_t global_alpha, size_t count) {
  if (count == 0 || global_alpha == 0)
    return;

  if (global_alpha == 255) {
    for (size_t i = 0; i < count; i++) {
      dest[i] = src[i] | 0xFF000000U;
    }
    return;
  }

  uint32_t g_alpha = global_alpha;
  uint32_t inv_g = 255U - g_alpha;
  uint32_t alpha_mask = 0xFF000000U;

  size_t chunks = count / 2;
  if (chunks > 0) {
    __asm__ volatile(
        "pxor %%xmm7, %%xmm7\n\t"
        "movd %[am], %%xmm3\n\t"
        "pshufd $0x00, %%xmm3, %%xmm3\n\t"
        "movd %[ga], %%xmm6\n\t"
        "pshuflw $0, %%xmm6, %%xmm6\n\t"
        "punpcklqdq %%xmm6, %%xmm6\n\t"
        "movd %[ig], %%xmm4\n\t"
        "pshuflw $0, %%xmm4, %%xmm4\n\t"
        "punpcklqdq %%xmm4, %%xmm4\n\t"

        "1:\n\t"
        "movq (%[s]), %%xmm0\n\t"
        "movq (%[d]), %%xmm1\n\t"
        "punpcklbw %%xmm7, %%xmm0\n\t"
        "punpcklbw %%xmm7, %%xmm1\n\t"
        "pmullw %%xmm6, %%xmm0\n\t"
        "pmullw %%xmm4, %%xmm1\n\t"
        "paddw %%xmm1, %%xmm0\n\t"

        "movaps %%xmm0, %%xmm2\n\t"
        "psrlw $8, %%xmm2\n\t"
        "paddw %%xmm2, %%xmm0\n\t"
        "pcmpeqw %%xmm2, %%xmm2\n\t"
        "psrlw $15, %%xmm2\n\t"
        "paddw %%xmm2, %%xmm0\n\t"
        "psrlw $8, %%xmm0\n\t"
        "packuswb %%xmm7, %%xmm0\n\t"
        "por %%xmm3, %%xmm0\n\t"
        "movq %%xmm0, (%[d])\n\t"

        "add $8, %[s]\n\t"
        "add $8, %[d]\n\t"
        "dec %[chunks]\n\t"
        "jnz 1b\n\t"
        : [d] "+r"(dest), [s] "+r"(src), [chunks] "+r"(chunks)
        : [ga] "r"(g_alpha), [ig] "r"(inv_g), [am] "r"(alpha_mask)
        : "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm6", "xmm7", "memory");
    count %= 2;
  }

  if (count > 0) {
    uint32_t s = *src;
    uint32_t d = *dest;
    uint32_t sum_r = ((s >> 16) & 0xFF) * g_alpha + ((d >> 16) & 0xFF) * inv_g;
    uint32_t sum_g = ((s >> 8) & 0xFF) * g_alpha + ((d >> 8) & 0xFF) * inv_g;
    uint32_t sum_b = (s & 0xFF) * g_alpha + (d & 0xFF) * inv_g;
    uint32_t r = (sum_r + (sum_r >> 8) + 1) >> 8;
    uint32_t g = (sum_g + (sum_g >> 8) + 1) >> 8;
    uint32_t b = (sum_b + (sum_b >> 8) + 1) >> 8;
    *dest = 0xFF000000U | (r << 16) | (g << 8) | b;
  }
}

// Linux DRM_MODE_BLEND_PREMULTI: out.rgb = global_alpha*src.rgb + (1 - eff_a)*dst.rgb
void simd_blend_premul_32(uint32_t *dest, const uint32_t *src,
                          uint8_t global_alpha, size_t count) {
  if (count == 0 || global_alpha == 0)
    return;

  uint32_t g_alpha = global_alpha;
  uint32_t val_255 = 255;
  uint32_t alpha_mask = 0xFF000000U;

  size_t chunks = count / 2;
  if (chunks > 0) {
    __asm__ volatile(
        "pxor %%xmm7, %%xmm7\n\t"
        "movd %[am], %%xmm3\n\t"
        "pshufd $0x00, %%xmm3, %%xmm3\n\t"
        "movd %[ga], %%xmm6\n\t"
        "pshuflw $0, %%xmm6, %%xmm6\n\t"
        "punpcklqdq %%xmm6, %%xmm6\n\t"
        "movd %[ff], %%xmm5\n\t"
        "pshuflw $0, %%xmm5, %%xmm5\n\t"
        "punpcklqdq %%xmm5, %%xmm5\n\t"

        "1:\n\t"
        "movq (%[s]), %%xmm0\n\t"
        "movq (%[d]), %%xmm1\n\t"
        "punpcklbw %%xmm7, %%xmm0\n\t"
        "punpcklbw %%xmm7, %%xmm1\n\t"

        "movaps %%xmm0, %%xmm2\n\t"
        "pshuflw $0xFF, %%xmm2, %%xmm2\n\t"
        "pshufhw $0xFF, %%xmm2, %%xmm2\n\t"
        "pmullw %%xmm6, %%xmm2\n\t"

        "movaps %%xmm2, %%xmm4\n\t"
        "psrlw $8, %%xmm4\n\t"
        "paddw %%xmm4, %%xmm2\n\t"
        "pcmpeqw %%xmm4, %%xmm4\n\t"
        "psrlw $15, %%xmm4\n\t"
        "paddw %%xmm4, %%xmm2\n\t"
        "psrlw $8, %%xmm2\n\t"      // xmm2 = eff_a

        "movaps %%xmm5, %%xmm4\n\t"
        "psubw %%xmm2, %%xmm4\n\t"  // xmm4 = 255 - eff_a

        // Premultiplied: scale foreground directly by global_alpha (xmm6), background by (255 - eff_a)
        "pmullw %%xmm6, %%xmm0\n\t"
        "pmullw %%xmm4, %%xmm1\n\t"
        "paddusw %%xmm1, %%xmm0\n\t"

        "movaps %%xmm0, %%xmm2\n\t"
        "psrlw $8, %%xmm2\n\t"
        "paddusw %%xmm2, %%xmm0\n\t"
        "pcmpeqw %%xmm2, %%xmm2\n\t"
        "psrlw $15, %%xmm2\n\t"
        "paddusw %%xmm2, %%xmm0\n\t"
        "psrlw $8, %%xmm0\n\t"
        "packuswb %%xmm7, %%xmm0\n\t"
        "por %%xmm3, %%xmm0\n\t"
        "movq %%xmm0, (%[d])\n\t"

        "add $8, %[s]\n\t"
        "add $8, %[d]\n\t"
        "dec %[chunks]\n\t"
        "jnz 1b\n\t"
        : [d] "+r"(dest), [s] "+r"(src), [chunks] "+r"(chunks)
        : [ga] "r"(g_alpha), [ff] "r"(val_255), [am] "r"(alpha_mask)
        : "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
          "memory");
    count %= 2;
  }

  if (count > 0) {
    uint32_t s = *src;
    uint32_t d = *dest;
    uint32_t src_a = (s >> 24) & 0xFF;
    uint32_t sum_a = src_a * g_alpha;
    uint32_t eff_a = (sum_a + (sum_a >> 8) + 1) >> 8;
    uint32_t inv_a = (eff_a >= 255U) ? 0U : (255U - eff_a);

    uint32_t sum_r = ((s >> 16) & 0xFF) * g_alpha + ((d >> 16) & 0xFF) * inv_a;
    uint32_t sum_g = ((s >> 8) & 0xFF) * g_alpha + ((d >> 8) & 0xFF) * inv_a;
    uint32_t sum_b = (s & 0xFF) * g_alpha + (d & 0xFF) * inv_a;

    uint32_t r = (sum_r + (sum_r >> 8) + 1) >> 8;
    uint32_t g = (sum_g + (sum_g >> 8) + 1) >> 8;
    uint32_t b = (sum_b + (sum_b >> 8) + 1) >> 8;
    if (r > 255U) r = 255U;
    if (g > 255U) g = 255U;
    if (b > 255U) b = 255U;
    *dest = 0xFF000000U | (r << 16) | (g << 8) | b;
  }
}

void simd_blend_32_mode(uint32_t *dest, const uint32_t *src,
                        uint8_t global_alpha, size_t count, int blend_mode) {
  switch (blend_mode) {
  case WIN_BLEND_PIXEL_NONE:
    simd_blend_pixel_none_32(dest, src, global_alpha, count);
    break;
  case WIN_BLEND_PREMULTI:
    simd_blend_premul_32(dest, src, global_alpha, count);
    break;
  case WIN_BLEND_COVERAGE:
  default:
    simd_blend_32(dest, src, global_alpha, count);
    break;
  }
}
