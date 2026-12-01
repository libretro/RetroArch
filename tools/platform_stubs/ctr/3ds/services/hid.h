/* Host stand-in for libctru's 3ds/services/hid.h: the key bits, the
 * position and motion records, the reads and the sensor switches
 * ctr_joypad.c and ctr_input.c use, as
 * libctru declares them. */
#ifndef PLATFORM_STUB_3DS_HID_H
#define PLATFORM_STUB_3DS_HID_H
#include <3ds/types.h>

enum
{
   KEY_A      = 1u << 0,
   KEY_B      = 1u << 1,
   KEY_SELECT = 1u << 2,
   KEY_START  = 1u << 3,
   KEY_DRIGHT = 1u << 4,
   KEY_DLEFT  = 1u << 5,
   KEY_DUP    = 1u << 6,
   KEY_DDOWN  = 1u << 7,
   KEY_R      = 1u << 8,
   KEY_L      = 1u << 9,
   KEY_X      = 1u << 10,
   KEY_Y      = 1u << 11,
   KEY_ZL     = 1u << 14,
   KEY_ZR     = 1u << 15,
   KEY_TOUCH  = 1u << 20
};

typedef struct
{
   u16 px;
   u16 py;
} touchPosition;

typedef struct
{
   s16 dx;
   s16 dy;
} circlePosition;

typedef struct
{
   s16 x;
   s16 y;
   s16 z;
} accelVector;

typedef struct
{
   s16 x;
   s16 z;
   s16 y;
} angularRate;

void hidScanInput(void);
u32  hidKeysHeld(void);
void hidTouchRead(touchPosition *pos);
void hidCircleRead(circlePosition *pos);
void hidAccelRead(accelVector *vector);
void hidGyroRead(angularRate *rate);

Result HIDUSER_EnableAccelerometer(void);
Result HIDUSER_DisableAccelerometer(void);
Result HIDUSER_EnableGyroscope(void);
Result HIDUSER_DisableGyroscope(void);
Result HIDUSER_GetGyroscopeRawToDpsCoefficient(float *coeff);

#endif
