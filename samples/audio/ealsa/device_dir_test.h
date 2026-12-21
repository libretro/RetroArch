/* A private device directory for the two embedded ALSA harnesses. */
#include <fcntl.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>

static char test_device_dir[] = "/tmp/retroarch-ealsa-XXXXXX";
#define EALSA_DEVICE_DIR test_device_dir

static void device_dir_fixture(int create)
{
   static const char *const names[] = {
      "pcmC10D9p", "pcmC0D12p", "pcmC0D0p", "pcmC0D2p",
      "pcmC0D3c", "controlC0", "pcmCD1p", "pcmC0Dp", "pcmC0D1p.extra"
   };
   size_t i;
   if (create && !mkdtemp(test_device_dir))
      abort();
   for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
   {
      char path[128];
      snprintf(path, sizeof(path), "%s/%s", test_device_dir, names[i]);
      if (create)
      {
         int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0600);
         if (fd < 0 || close(fd) < 0)
            abort();
      }
      else if (unlink(path) < 0)
         abort();
   }
   if (!create && rmdir(test_device_dir) < 0)
      abort();
}
