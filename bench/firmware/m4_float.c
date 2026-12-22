// SPDX-License-Identifier: Apache-2.0
// Single-precision loops as firmware has them, one for each image: KERNEL is 0 for a FIR filter,
// 1 for a biquad, 2 for a 4x4 matrix product and 3 for a controller that limits, scales by a
// quotient and converts from and to integers. The fused products are written out, so that the
// result does not depend on the compiler.
#include <stdint.h>
#include <string.h>

static float x[64], y[64], h[16], a[16], b[16], c[16];

#if KERNEL == 0
enum { kPasses = 20000 };
static const uint32_t expected = 0x626ab323u;
__attribute__((noinline)) static void kernel(void) {
  for (int i = 0; i < 48; i++) {
    float sum = 0;
    for (int j = 0; j < 16; j++) sum = __builtin_fmaf(x[i + j], h[j], sum);
    y[i] = sum;
  }
}
#elif KERNEL == 1
enum { kPasses = 100000 };
static float state[2];
static const uint32_t expected = 0x9e12794eu;
__attribute__((noinline)) static void kernel(void) {
  float s = state[0], t = state[1];
  for (int i = 0; i < 64; i++) {
    const float in = x[i];
    const float out = __builtin_fmaf(in, 0.2929f, s);
    s = __builtin_fmaf(in, 0.5858f, out * 0.1f) + t;
    t = __builtin_fmaf(in, 0.2929f, -(out * 0.1716f));
    y[i] = out;
  }
  state[0] = s;
  state[1] = t;
}
#elif KERNEL == 3
enum { kPasses = 60000 };
static int32_t raw[16];
static const uint32_t expected = 0x49c2eeb9u;
__attribute__((noinline)) static void kernel(void) {
  float integral = 0, last = 0, peak = 0;
  for (int i = 0; i < 16; i++) {
    const float error = (float)raw[i] * 0.01f - x[i];
    integral += error * 0.05f;
    if (integral > 4.0f) integral = 4.0f;
    if (integral < -4.0f) integral = -4.0f;
    float out = error * 1.5f + integral + (error - last) * 0.2f;
    last = error;
    const float size = __builtin_fabsf(out);
    if (size > peak) peak = size;
    out /= 1.0f + size;
    y[i] = __builtin_sqrtf(size) + peak;
    raw[i] = (int32_t)(out * 1000.0f) + i;
  }
}
#else
enum { kPasses = 60000 };
static const uint32_t expected = 0x05f1da2au;
__attribute__((noinline)) static void kernel(void) {
  for (int i = 0; i < 4; i++)
    for (int j = 0; j < 4; j++) {
      float sum = 0;
      for (int k = 0; k < 4; k++) sum = __builtin_fmaf(a[i * 4 + k], b[k * 4 + j], sum);
      c[i * 4 + j] = sum;
    }
}
#endif

int main(void) {
  for (int i = 0; i < 64; i++) x[i] = (float)((i * 37) % 19) - 8.9f;
  for (int i = 0; i < 16; i++) {
    h[i] = 0.06f + 0.001f * (float)i;
    a[i] = (float)i * 0.25f;
    b[i] = 1.0f / (float)(i + 1);
  }
  for (int n = 0; n < kPasses; n++) kernel();
  uint32_t digest = 0, word;
  for (int i = 0; i < 64; i++) {
    memcpy(&word, &y[i], 4);
    digest = digest * 31 + word;
  }
  for (int i = 0; i < 16; i++) {
    memcpy(&word, &c[i], 4);
    digest = digest * 31 + word;
  }
  return digest == expected ? 0 : 1;
}
