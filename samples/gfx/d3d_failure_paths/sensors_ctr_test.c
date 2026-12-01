/* The 3DS joypad driver's motion sensors, its shipping functions against
 * a stand-in for HID: each sensor is enabled once and only on the
 * console's own pad, read on the poll only while enabled, and handed
 * over in libretro's units and axes - 512 counts a g with HID's y turned
 * round for the accelerometer, HID's degrees per second coefficient
 * (14.375 where HID gives none) to radians with x and z turned round for
 * the gyroscope; a disable stops the reads and drops the values, and a
 * failed enable leaves the sensor off. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <boolean.h>
#include <libretro.h>

typedef int16_t s16;
typedef int32_t Result;
#define R_FAILED(r) ((r) < 0)

typedef struct { s16 x, y, z; } accelVector;
typedef struct { s16 x, z, y; } angularRate;

/* HID */
static accelVector hid_accel;
static angularRate hid_gyro;
static float hid_coef = 14.375f;
static Result hid_coef_result, hid_enable_result;
static unsigned accel_on, gyro_on, accel_reads, gyro_reads;
static void hidAccelRead(accelVector *v) { accel_reads++; *v = hid_accel; }
static void hidGyroRead(angularRate *r)  { gyro_reads++;  *r = hid_gyro; }
static Result HIDUSER_EnableAccelerometer(void)
{
   if (!R_FAILED(hid_enable_result))
      accel_on++;
   return hid_enable_result;
}
static Result HIDUSER_DisableAccelerometer(void) { accel_on--; return 0; }
static Result HIDUSER_EnableGyroscope(void)
{
   if (!R_FAILED(hid_enable_result))
      gyro_on++;
   return hid_enable_result;
}
static Result HIDUSER_DisableGyroscope(void) { gyro_on--; return 0; }
static Result HIDUSER_GetGyroscopeRawToDpsCoefficient(float *c)
{
   *c = hid_coef;
   return hid_coef_result;
}

#include "sensors.inc"

static unsigned failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %u: %s\n", \
   (unsigned)__LINE__, #x); failures++; } } while (0)
#define NEAR(a, b) (fabs((double)(a) - (double)(b)) < 1e-4)

static float get(unsigned id)
{
   float v = 12345.0f;
   if (!ctr_joypad_get_sensor_input(0, id, &v))
      return -999.0f;
   return v;
}

int main(void)
{
   float v;
   double rad = 3.14159265358979 / 180.0;

   /* Off: nothing answers, nothing is read */
   ctr_joypad_poll_sensors();
   CHECK(!accel_reads && !gyro_reads);
   CHECK(!ctr_joypad_get_sensor_input(0, RETRO_SENSOR_ACCELEROMETER_X, &v));
   CHECK(!ctr_joypad_get_sensor_input(0, RETRO_SENSOR_GYROSCOPE_Z, &v));

   /* Only the console's own pad, and no illuminance */
   CHECK(!ctr_joypad_set_sensor_state(1, RETRO_SENSOR_ACCELEROMETER_ENABLE, 60));
   CHECK(!ctr_joypad_set_sensor_state(0, RETRO_SENSOR_ILLUMINANCE_ENABLE, 60));
   CHECK(!accel_on);

   /* The accelerometer: at rest face up, then on its side */
   CHECK(ctr_joypad_set_sensor_state(0, RETRO_SENSOR_ACCELEROMETER_ENABLE, 60));
   CHECK(ctr_joypad_set_sensor_state(0, RETRO_SENSOR_ACCELEROMETER_ENABLE, 60));
   CHECK(accel_on == 1);
   hid_accel.x = 0; hid_accel.y = 0; hid_accel.z = 512;
   ctr_joypad_poll_sensors();
   CHECK(accel_reads == 1 && !gyro_reads);
   CHECK(NEAR(get(RETRO_SENSOR_ACCELEROMETER_X), 0.0f));
   CHECK(NEAR(get(RETRO_SENSOR_ACCELEROMETER_Z), 1.0f));
   hid_accel.x = 256; hid_accel.y = -512; hid_accel.z = 0;
   ctr_joypad_poll_sensors();
   CHECK(NEAR(get(RETRO_SENSOR_ACCELEROMETER_X), 0.5f));
   CHECK(NEAR(get(RETRO_SENSOR_ACCELEROMETER_Y), 1.0f));
   CHECK(NEAR(get(RETRO_SENSOR_ACCELEROMETER_Z), 0.0f));
   /* the gyroscope is still off */
   CHECK(get(RETRO_SENSOR_GYROSCOPE_X) == -999.0f);

   /* The gyroscope, with HID's coefficient */
   hid_coef = 20.0f;
   CHECK(ctr_joypad_set_sensor_state(0, RETRO_SENSOR_GYROSCOPE_ENABLE, 60));
   CHECK(gyro_on == 1);
   hid_gyro.x = 200; hid_gyro.y = 400; hid_gyro.z = -100;
   ctr_joypad_poll_sensors();
   CHECK(NEAR(get(RETRO_SENSOR_GYROSCOPE_X), -10.0 * rad));
   CHECK(NEAR(get(RETRO_SENSOR_GYROSCOPE_Y),  20.0 * rad));
   CHECK(NEAR(get(RETRO_SENSOR_GYROSCOPE_Z),   5.0 * rad));
   CHECK(!ctr_joypad_get_sensor_input(0, 6, &v));
   CHECK(!ctr_joypad_get_sensor_input(1, RETRO_SENSOR_GYROSCOPE_X, &v));

   /* Disabled: no more reads, no value */
   CHECK(ctr_joypad_set_sensor_state(0, RETRO_SENSOR_ACCELEROMETER_DISABLE, 0));
   CHECK(ctr_joypad_set_sensor_state(0, RETRO_SENSOR_ACCELEROMETER_DISABLE, 0));
   CHECK(!accel_on);
   accel_reads = 0;
   ctr_joypad_poll_sensors();
   CHECK(!accel_reads && gyro_reads);
   CHECK(get(RETRO_SENSOR_ACCELEROMETER_Y) == -999.0f);
   CHECK(ctr_joypad_set_sensor_state(0, RETRO_SENSOR_GYROSCOPE_DISABLE, 0));
   CHECK(!gyro_on);

   /* No coefficient from HID: the hardware's 14.375 */
   hid_coef_result = -1;
   CHECK(ctr_joypad_set_sensor_state(0, RETRO_SENSOR_GYROSCOPE_ENABLE, 60));
   hid_gyro.x = 0; hid_gyro.y = 1438; hid_gyro.z = 0;
   ctr_joypad_poll_sensors();
   CHECK(NEAR(get(RETRO_SENSOR_GYROSCOPE_Y), 1438.0 / 14.375 * rad));
   CHECK(ctr_joypad_set_sensor_state(0, RETRO_SENSOR_GYROSCOPE_DISABLE, 0));

   /* An enable HID refuses leaves it off */
   hid_enable_result = -1;
   CHECK(!ctr_joypad_set_sensor_state(0, RETRO_SENSOR_GYROSCOPE_ENABLE, 60));
   CHECK(!ctr_joypad_set_sensor_state(0, RETRO_SENSOR_ACCELEROMETER_ENABLE, 60));
   CHECK(!gyro_on && !accel_on);
   CHECK(!ctr_joypad_get_sensor_input(0, RETRO_SENSOR_GYROSCOPE_Y, &v));

   if (failures)
      return 1;
   puts("sensors_ctr: OK");
   return 0;
}
