#include "anim.h"
// #include <math.h> // No standard lib in kernel

// Simple implementation of math functions if libm not linked
// In kernel environment we usually have to implement these or link libm
#define PI 3.141592653589793f
#define TWO_PI 6.283185307179586f

// Fast, robust kernel power of two (2^x) without libm
static float k_exp2(float x) {
  if (x <= -30.0f)
    return 0.0f;
  if (x >= 30.0f)
    return 1073741824.0f;

  int n = (int)x;
  if (x < (float)n)
    n--;
  float f = x - (float)n; // 0.0f <= f < 1.0f

  float p2n;
  if (n >= 0) {
    p2n = (float)(1 << n);
  } else {
    p2n = 1.0f / (float)(1 << (-n));
  }

  // Taylor series expansion for 2^f = e^(f * ln(2)) on [0, 1)
  // ln(2) = 0.6931471805599453f
  float u = f * 0.6931471805599453f;
  float u2 = u * u;
  float u3 = u2 * u;
  float u4 = u2 * u2;
  float u5 = u4 * u;
  float u6 = u3 * u3;
  float ef = 1.0f + u + (u2 * 0.5f) + (u3 * 0.16666666666666666f) +
             (u4 * 0.041666666666666664f) + (u5 * 0.008333333333333333f) +
             (u6 * 0.001388888888888889f);

  return p2n * ef;
}

// Full mathematical power function: base^exp
static float k_pow(float base, float exp) {
  if (exp == 0.0f)
    return 1.0f;
  if (exp == 1.0f)
    return base;
  if (base == 0.0f)
    return (exp > 0.0f) ? 0.0f : 1.0f;
  if (base == 1.0f)
    return 1.0f;
  if (exp == 2.0f)
    return base * base;
  if (exp == 3.0f)
    return base * base * base;

  // Optimized base 2.0 path (primary consumer: CSS/Easing EXPO & ELASTIC curves)
  if (base == 2.0f) {
    return k_exp2(exp);
  }

  // Integer exponent fast path via binary exponentiation
  int int_exp = (int)exp;
  if (exp == (float)int_exp) {
    if (int_exp < 0) {
      if (base == 0.0f)
        return 0.0f;
      base = 1.0f / base;
      int_exp = -int_exp;
    }
    float res = 1.0f;
    float cur = base;
    while (int_exp > 0) {
      if (int_exp & 1)
        res *= cur;
      cur *= cur;
      int_exp >>= 1;
    }
    return res;
  }

  // Generic float base^exp = 2^(exp * log2(base))
  if (base <= 0.0f)
    return 0.0f;

  // Extract IEEE-754 exponent and mantissa for base
  union { float f; uint32_t u; } un;
  un.f = base;
  int e = (int)((un.u >> 23) & 0xFF) - 127;
  un.u = (un.u & 0x007FFFFF) | 0x3F800000; // m in [1.0, 2.0)
  float m = un.f;

  // Rational Padé approximation for ln(m): y = (m - 1) / (m + 1)
  float y = (m - 1.0f) / (m + 1.0f);
  float y2 = y * y;
  float ln_m = 2.0f * y * (1.0f + y2 * (0.333333333f + y2 * (0.2f + y2 * 0.14285714f)));
  // log2(m) = ln(m) / ln(2) = ln(m) * 1.4426950408889634f
  float log2_base = (float)e + (ln_m * 1.4426950408889634f);

  return k_exp2(exp * log2_base);
}

static float k_sin(float x) {
  // Modulo range reduction into [-PI, PI] to prevent polynomial divergence
  while (x > PI)
    x -= TWO_PI;
  while (x < -PI)
    x += TWO_PI;

  // Taylor series approximation: sin(x) = x - x^3/6 + x^5/120 - x^7/5040 + x^9/362880
  float x2 = x * x;
  float t = x;
  float res = t;
  t *= -x2;
  res += t / 6.0f;
  t *= -x2;
  res += t / 120.0f;
  t *= -x2;
  res += t / 5040.0f;
  t *= -x2;
  res += t / 362880.0f;
  return res;
}

float apply_easing(float t, int type) {
  if (t < 0.0f)
    return 0.0f;
  if (t > 1.0f)
    return 1.0f;

  switch (type) {
  case EASE_LINEAR:
    return t;

  case EASE_IN_QUAD:
    return t * t;

  case EASE_OUT_QUAD:
    return t * (2.0f - t);

  case EASE_IN_OUT_QUAD:
    return t < 0.5f ? 2.0f * t * t : -1.0f + (4.0f - 2.0f * t) * t;

  case EASE_OUT_CUBIC: {
    float f = (t - 1.0f);
    return f * f * f + 1.0f;
  }

  case EASE_IN_OUT_CUBIC: {
    if (t < 0.5f) {
      return 4.0f * t * t * t;
    } else {
      float f = -2.0f * t + 2.0f;
      return 1.0f - (f * f * f) / 2.0f;
    }
  }

  case EASE_OUT_EXPO:
    return (t == 1.0f) ? 1.0f : 1.0f - k_pow(2.0f, -10.0f * t);

  case EASE_OUT_ELASTIC: {
    // Spring effect
    // c4 = (2 * PI) / 3
    const float c4 = (2.0f * PI) / 3.0f;
    if (t == 0.0f)
      return 0.0f;
    if (t == 1.0f)
      return 1.0f;
    return k_pow(2.0f, -10.0f * t) * k_sin((t * 10.0f - 0.75f) * c4) + 1.0f;
  }

  case EASE_OUT_BOUNCE: {
    const float n1 = 7.5625f;
    const float d1 = 2.75f;
    if (t < 1.0f / d1) {
      return n1 * t * t;
    } else if (t < 2.0f / d1) {
      t -= 1.5f / d1;
      return n1 * t * t + 0.75f;
    } else if (t < 2.5f / d1) {
      t -= 2.25f / d1;
      return n1 * t * t + 0.9375f;
    } else {
      t -= 2.625f / d1;
      return n1 * t * t + 0.984375f;
    }
  }

  case EASE_OUT_BACK: {
    // Overshoot constant (1.70158 is standard)
    const float c1 = 1.70158f;
    const float c3 = c1 + 1.0f;
    float f = t - 1.0f;
    return 1.0f + c3 * f * f * f + c1 * f * f;
  }
  }
  return t;
}

void anim_tick(animation_t *anim, float dt) {
  if (!anim->active)
    return;

  if (anim->mode == ANIM_MODE_SPRING) {
    // 2nd-Order Runge-Kutta (RK2 Midpoint) integration with exact fractional substeps
    float remaining_dt = dt;
    const float step_dt = 0.008f; // 8ms maximum physical substep

    float inv_m = (anim->mass > 0.0001f) ? (1.0f / anim->mass) : 1.0f;
    float k = anim->stiffness;
    float d = anim->damping;

    while (remaining_dt > 0.0001f) {
      float h = (remaining_dt > step_dt) ? step_dt : remaining_dt;

      // Current state displacement and velocity
      float x0 = anim->current_val - anim->end_val;
      float v0 = anim->velocity;

      // Acceleration at t0: a0 = (-k * x0 - d * v0) / m
      float a0 = (-k * x0 - d * v0) * inv_m;

      // Midpoint estimation at t0 + h/2
      float half_h = h * 0.5f;
      float x_mid = x0 + v0 * half_h;
      float v_mid = v0 + a0 * half_h;

      // Acceleration at midpoint
      float a_mid = (-k * x_mid - d * v_mid) * inv_m;

      // Full step integration using midpoint derivative
      anim->current_val += v_mid * h;
      anim->velocity += a_mid * h;

      remaining_dt -= h;
    }

    // Stop Condition: Use high precision thresholds for normalized values (scale/opacity <= 2.0)
    // so scale springs don't terminate prematurely on frame 1 or 2.
    float displacement = anim->current_val - anim->end_val;
    float abs_disp = (displacement < 0) ? -displacement : displacement;
    float abs_vel = (anim->velocity < 0) ? -anim->velocity : anim->velocity;

    float total_range = anim->end_val - anim->start_val;
    if (total_range < 0) total_range = -total_range;

    float disp_thresh = 0.5f;
    float vel_thresh = 1.0f;
    if (total_range <= 2.0f) {
      disp_thresh = 0.002f;
      vel_thresh = 0.01f;
    }

    if (abs_disp < disp_thresh && abs_vel < vel_thresh) {
      anim->current_val = anim->end_val;
      anim->active = 0;
      anim->velocity = 0.0f;
      if (anim->on_complete) {
        anim->on_complete(anim->user_data);
      }
    }
  } else {
    // Easing Mode
    anim->elapsed += dt;
    if (anim->elapsed >= anim->duration) {
      anim->elapsed = anim->duration;
      anim->current_val = anim->end_val;
      anim->active = 0;
      if (anim->on_complete) {
        anim->on_complete(anim->user_data);
      }
    } else {
      float progress = anim->elapsed / anim->duration;
      float eased_p = apply_easing(progress, anim->easing_type);
      anim->current_val =
          anim->start_val + (anim->end_val - anim->start_val) * eased_p;
    }
  }

  // Final Safety Check: Prevent NaN or extreme values from breaking the kernel
  if (anim->current_val != anim->current_val || anim->current_val > 10000.0f ||
      anim->current_val < -10000.0f) {
    anim->current_val = anim->end_val;
    anim->velocity = 0;
    anim->active = 0;
  }
}

void anim_init(animation_t *anim) {
  if (!anim)
    return;
  anim->active = 0;
  anim->current_val = 0.0f;
  anim->start_val = 0.0f;
  anim->end_val = 0.0f;
  anim->velocity = 0.0f;
  anim->elapsed = 0.0f;
  anim->on_complete = 0;
  anim->user_data = 0;
}

void anim_init_val(animation_t *anim, float val) {
  if (!anim)
    return;
  anim_init(anim);
  anim->current_val = val;
  anim->start_val = val;
  anim->end_val = val;
}

void anim_start(animation_t *anim, float start, float end, float duration,
                int type) {
  if (!anim)
    return;

  anim->mode = ANIM_MODE_EASE;
  anim->start_val = start;
  anim->end_val = end;
  anim->current_val = start;
  anim->duration = duration;
  anim->elapsed = 0.0f;
  anim->easing_type = type;
  anim->active = 1;

  anim->on_complete = 0;
  anim->user_data = 0;
}

void anim_start_spring(animation_t *anim, float start, float end, float stiff,
                       float damp) {
  if (!anim)
    return;

  anim->mode = ANIM_MODE_SPRING;
  anim->start_val = start;
  anim->end_val = end;
  anim->current_val = start;
  anim->stiffness = stiff;
  anim->damping = damp;
  anim->mass = 1.0f;
  anim->velocity = 0.0f;
  anim->active = 1;

  anim->on_complete = 0;
  anim->user_data = 0;
}

void anim_retarget(animation_t *anim, float new_end) {
  if (!anim)
    return;
  anim->end_val = new_end;
  if (!anim->active) {
    anim->active = 1;
    if (anim->mode == ANIM_MODE_EASE) {
      // If inactive and using ease mode, we kind of need to reset elapsed or
      // start_val But usually retargeting is best for springs
      anim->start_val = anim->current_val;
      anim->elapsed = 0.0f;
    }
  } else {
    if (anim->mode == ANIM_MODE_EASE) {
      // For easing, retargeting is tricky without jumping. We treat current as
      // new start
      float remaining = anim->duration - anim->elapsed;
      if (remaining < 0.05f)
        remaining = 0.05f; // ensure some time
      anim->start_val = anim->current_val;
      anim->elapsed = 0.0f;
      anim->duration = remaining;
    }
  }
}
