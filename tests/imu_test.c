/* b33: imu_ring.h against the SDK's reader, imu_rest.h's still detection.
   gcc -O1 -o /tmp/imu_test tests/imu_test.c -lm && /tmp/imu_test */
#include <stdio.h>
#include <stdlib.h>
#include "../runtime/imu_ring.h"
#include "../runtime/imu_rest.h"

static int fails;
#define CHECK(c) do{ if(!(c)){ printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#c); fails++; } }while(0)

/* nn::hid::GetNpadImuSamples as the game's sdk module has it (sdk+0x6ca820, findings.md 2): ring by the handle's npad (byte 1) and
   device (byte 2), a private read index per ring, copies while read != tail */
static uint64_t rd[IMU_RINGS];
static int sdk_get(uint8_t* buf, uint8_t* out, int n, uint32_t handle) {
  int npad = handle >> 8 & 0xff, dev = handle >> 16 & 0xff, r;
  uint8_t* ring;
  if(npad == 0x20) { r = 20; ring = buf + 0x32a0; }
  else if(dev == 1) { r = 10 + npad; ring = buf + npad * 0x288 + 0x1950; }
  else { r = npad; ring = buf + npad * 0x288; }
  int i;
  for(i = 0; i < n; i++) {
    if(rd[r] == __atomic_load_n((uint64_t*)(ring + 0x280), __ATOMIC_ACQUIRE)) break;
    memcpy(out + i * 0x28, ring + rd[r] * 0x28, 0x28);
    rd[r] = (rd[r] + 1) & 15;
  }
  return i;
}
static int64_t num_of(const uint8_t* e) { int64_t v; memcpy(&v, e, 8); return v; }
static float f_at(const uint8_t* e, int off) { float v; memcpy(&v, e + off, 4); return v; }

int main(void) {
  uint8_t* buf = calloc(1, 0x4000), out[16 * 0x28];
  /* the layout: the last ring ends inside the used size, inside the SDK's 0x4000 */
  CHECK(imu_ring_off(0) == 0 && imu_ring_off(10) == 0x1950 && imu_ring_off(20) == 0x32a0);
  CHECK(imu_ring_off(20) + 0x288 == IMU_USED && IMU_USED <= 0x4000);
  CHECK(imu_ring_off(9) + 0x288 <= imu_ring_off(10));
  /* a pair on No1: left on handle 0x5, right on 0x10005, each only its own */
  float accL[3] = {0, 0, -1}, gyL[3] = {0.25f, 0, 0}, accR[3] = {0, -1, 0}, gyR[3] = {0, 0, -0.5f};
  for(int k = 1; k <= 3; k++) {
    imu_ring_write(buf + imu_ring_off(0), k, 5000000, accL, gyL);
    imu_ring_write(buf + imu_ring_off(10), k, 5000000, accR, gyR);
  }
  int n = sdk_get(buf, out, 16, 0x5);
  CHECK(n == 3);
  CHECK(num_of(out) == 1 && num_of(out + 2 * 0x28) == 3);
  CHECK(f_at(out, 0x18) < -9.80f && f_at(out, 0x18) > -9.81f);           /* acc z, m/s^2, face up */
  CHECK(f_at(out, 0x1c) > 1.5707f && f_at(out, 0x1c) < 1.5709f);         /* gyro x: a quarter turn a second, rad/s */
  { uint64_t dt; memcpy(&dt, out + 8, 8); CHECK(dt == 5000000); }
  n = sdk_get(buf, out, 16, 0x10005);
  CHECK(n == 3 && f_at(out, 0x14) < -9.8f && f_at(out, 0x24) < -3.14f && f_at(out, 0x24) > -3.15f);
  CHECK(sdk_get(buf, out, 16, 0x5) == 0);                                /* nothing new */
  /* a reader that asks for fewer gets the oldest first, the rest next time */
  for(int k = 4; k <= 9; k++) imu_ring_write(buf + imu_ring_off(0), k, 5000000, accL, gyL);
  CHECK(sdk_get(buf, out, 4, 0x5) == 4 && num_of(out) == 4);
  CHECK(sdk_get(buf, out, 16, 0x5) == 2 && num_of(out) == 8);
  /* No3's right Joy-Con (0x10205) and the Handheld ring (0x2004 | 0x20 << 8) are rings of their own */
  imu_ring_write(buf + imu_ring_off(12), 1, 5000000, accR, gyR);
  CHECK(sdk_get(buf, out, 16, 0x10205) == 1 && sdk_get(buf, out, 16, 0x10005) == 0);
  imu_ring_write(buf + imu_ring_off(20), 1, 5000000, accL, gyL);
  CHECK(sdk_get(buf, out, 16, 0x22004) == 1);
  /* a writer 15 ahead: all 15 read; the ring index wraps */
  for(int k = 10; k < 25; k++) imu_ring_write(buf + imu_ring_off(0), k, 5000000, accL, gyL);
  n = sdk_get(buf, out, 16, 0x5);
  CHECK(n == 15 && num_of(out) == 10 && num_of(out + 14 * 0x28) == 24);

  /* rest: lying still with an offset and the measured noise: learnt within a second, close to the offset */
  srand(1);
  ImuRest r; memset(&r, 0, sizeof r);
  const float off[3] = {0.00028f, 0.00171f, -0.00078f};
  for(int i = 0; i < 2 * IMU_REST_N; i++) {
    float a[3] = {-0.03f + (rand() % 100) * 3e-5f, -0.087f, 1.008f + (rand() % 100) * 3e-5f}, g[3];
    for(int k = 0; k < 3; k++) g[k] = off[k] + ((rand() % 100) - 50) * 0.7e-5f;
    imu_rest_update(&r, a, g);
  }
  CHECK(r.learnt == 2);
  for(int k = 0; k < 3; k++) CHECK(fabsf(r.off[k] - off[k]) < 0.0001f);
  /* held in a hand (1.3 deg/s of shake): not still, the offset stays */
  ImuRest h = r;
  for(int i = 0; i < IMU_REST_N; i++) {
    float a[3] = {0, 0, -1}, g[3] = {off[0] + (i % 2 ? 0.002f : -0.002f), off[1], off[2]};
    imu_rest_update(&h, a, g);
  }
  CHECK(h.learnt == 2 && h.off[0] == r.off[0]);
  /* a slow steady turn (5 deg/s about the vertical, no shake): a real turn, not an offset */
  ImuRest s; memset(&s, 0, sizeof s);
  for(int i = 0; i < IMU_REST_N; i++) { float a[3] = {0, 0, -1}, g[3] = {0, 0, 0.0139f}; imu_rest_update(&s, a, g); }
  CHECK(s.learnt == 0 && s.off[2] == 0);
  /* being swung (gravity off 1 G): not still */
  ImuRest w; memset(&w, 0, sizeof w);
  for(int i = 0; i < IMU_REST_N; i++) { float a[3] = {0, 0, i == 50 ? -2.5f : -1}, g[3] = {0.001f, 0, 0}; imu_rest_update(&w, a, g); }
  CHECK(w.learnt == 0);
  printf(fails ? "imu_test: %d FAILED\n" : "imu_test: all passed\n", fails);
  return fails != 0;
}
