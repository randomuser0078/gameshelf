/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* b33: the game's Npad IMU buffer as the hid service writes it (research/b33/findings.md; read by the SDK's GetNpadImuSamples, sdk
   module of Nintendo Switch Sports Resort v65536). Ring r: 0..9 sensor device 0 of npad No1..No8 (left Joy-Con, or a whole
   controller), 10..19 device 1 (right Joy-Con), 20 Handheld. Each ring: 16 samples of 0x28 bytes, then the u64 write index at +0x280.
   Pure C on a host pointer, tested by tests/imu_test.c */
#ifndef IMU_RING_H
#define IMU_RING_H
#include <stdint.h>
#include <string.h>
#define IMU_RINGS 21
#define IMU_USED 0x3528 /* the bytes of the buffer the rings take (the SDK gives 0x4000) */
static inline uint64_t imu_ring_off(int r) {
  return r == 20 ? 0x32a0 : r >= 10 ? 0x1950 + (uint64_t)(r - 10) * 0x288 : (uint64_t)r * 0x288;
}
/* one sample into a ring: the entry at the write index, then the index moved on (release: the reader's acquire load sees the entry).
   acc in G and gyro in turns a second, as the six-axis state; out in m/s^2 and rad/s */
static inline void imu_ring_write(uint8_t* ring, int64_t num, uint64_t dt_ns, const float acc[3], const float gyro[3]) {
  uint64_t tail = __atomic_load_n((uint64_t*)(ring + 0x280), __ATOMIC_RELAXED) & 15;
  uint8_t e[0x28];
  float v[6];
  for(int i = 0; i < 3; i++) {
    v[i] = acc[i] * 9.80665f;
    v[3 + i] = gyro[i] * 6.2831853f;
  }
  memcpy(e, &num, 8);
  memcpy(e + 8, &dt_ns, 8);
  memcpy(e + 0x10, v, 24);
  memcpy(ring + tail * 0x28, e, 0x28);
  __atomic_store_n((uint64_t*)(ring + 0x280), (tail + 1) & 15, __ATOMIC_RELEASE);
}
#endif
