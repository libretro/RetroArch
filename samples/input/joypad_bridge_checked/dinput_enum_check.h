/* An ignored controller is released during enumeration, before either
 * driver needs to retain the names owned by the DirectInput callback. */
static struct dinput_enum_job ignored_job;
static unsigned ignored_releases;
static bool ignored_names;

bool input_device_ignored(uint16_t vid, uint16_t pid)
{
   return (vid == 0x1234 && pid == 0x5678)
      || input_ignore_devices_check(NULL, vid, pid);
}

static ULONG WINAPI release_ignored_pad(LPDIRECTINPUTDEVICE8 dev)
{
   const struct dinput_joypad_data *pad = &ignored_job.pads[0];
   ignored_releases++;
   ignored_names = pad->joy_name || pad->joy_friendly_name;
   return 0;
}

static HRESULT WINAPI create_ignored_pad(LPDIRECTINPUT8 ctx, REFGUID guid,
      LPDIRECTINPUTDEVICE8 *out_dev, LPUNKNOWN outer)
{
   static IDirectInputDevice8AVtbl methods;
   static IDirectInputDevice8A dev;
   methods.Release = release_ignored_pad;
   dev.lpVtbl      = &methods;
   *out_dev        = &dev;
   return DI_OK;
}

static unsigned check_ignored_pad(LPDIENUMDEVICESCALLBACK enumerate)
{
   static IDirectInput8AVtbl methods;
   static IDirectInput8A ctx;
   DIDEVICEINSTANCE inst;

   memset(&inst, 0, sizeof(inst));
   inst.guidProduct.Data1 = MAKELONG(0x1234, 0x5678);
   memcpy(inst.tszProductName, "pad", 4);
   memcpy(inst.tszInstanceName, "instance", 9);
   methods.CreateDevice = create_ignored_pad;
   ctx.lpVtbl           = &methods;
   ignored_job.ctx      = &ctx;
   return enumerate(&inst, &ignored_job) != DIENUM_CONTINUE
      || ignored_job.cnt || ignored_releases != 1 || ignored_names;
}
