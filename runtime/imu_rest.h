/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* b33: a motion sensor's gyro rest offset, learnt while the controller lies still. After SDL's factory calibration a Switch 1 Joy-Con
   still reads up to 0.6 deg/s turning while it lies on a desk (measured 2026-12-11: left 0.00038 / 0.00073 / -0.00149, right
   0.00028 / 0.00171 / -0.00078 turns a second, noise about 0.0007 peak to peak, accelerometer noise 0.003 G); integrated by the game's
   sensor fusion that is about 18 degrees in a 30 s rally (nxnative saw the same as Boxing's phantom punches). A window of IMU_REST_N
   samples (1 s at 200 Hz) counts as still when on every axis the gyro varies less than IMU_REST_GYRO turns a second and the
   accelerometer less than IMU_REST_ACC G, gravity is between 0.95 and 1.05 G and the mean turn is under IMU_REST_MAX (a bigger one is a
   real slow turn, not an offset); its mean turn is then the offset taken off every sample. A hand holding the controller shakes more
   than that, so it is learnt while the controller is put down (as on the console, whose calibration asks for a flat surface). Pure C,
   tested by tests/imu_test.c */
#ifndef IMU_REST_H
#define IMU_REST_H
#include <math.h>
#define IMU_REST_N 200
#define IMU_REST_GYRO 0.003f /* turns a second, about 1 deg/s */
#define IMU_REST_ACC 0.015f  /* G */
#define IMU_REST_MAX 0.01f   /* turns a second, 3.6 deg/s */
typedef struct {
  float off[3];   /* the offset taken off (turns a second) */
  int learnt;     /* windows that were still */
  int n;
  double sum[3];
  float gmin[3], gmax[3], amin[3], amax[3], anorm_min, anorm_max;
} ImuRest;
static inline void imu_rest_update(ImuRest* r, const float acc[3], const float gyro[3]) {
  if(!r->n) {
    for(int i = 0; i < 3; i++) {
      r->sum[i] = 0;
      r->gmin[i] = r->gmax[i] = gyro[i];
      r->amin[i] = r->amax[i] = acc[i];
    }
    r->anorm_min = 1e9f;
    r->anorm_max = 0;
  }
  float an = sqrtf(acc[0] * acc[0] + acc[1] * acc[1] + acc[2] * acc[2]);
  if(an < r->anorm_min) r->anorm_min = an;
  if(an > r->anorm_max) r->anorm_max = an;
  for(int i = 0; i < 3; i++) {
    r->sum[i] += gyro[i];
    if(gyro[i] < r->gmin[i]) r->gmin[i] = gyro[i];
    if(gyro[i] > r->gmax[i]) r->gmax[i] = gyro[i];
    if(acc[i] < r->amin[i]) r->amin[i] = acc[i];
    if(acc[i] > r->amax[i]) r->amax[i] = acc[i];
  }
  if(++r->n < IMU_REST_N) return;
  int still = r->anorm_min > 0.95f && r->anorm_max < 1.05f;
  float mean[3];
  for(int i = 0; i < 3; i++) {
    mean[i] = (float)(r->sum[i] / r->n);
    still &= r->gmax[i] - r->gmin[i] < IMU_REST_GYRO && r->amax[i] - r->amin[i] < IMU_REST_ACC && fabsf(mean[i]) < IMU_REST_MAX;
  }
  if(still) {
    for(int i = 0; i < 3; i++) r->off[i] = mean[i];
    r->learnt++;
  }
  r->n = 0;
}
#endif
