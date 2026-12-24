/* Standalone menu QR tests never open a hardware camera. */
static camera_driver_state_t test_camera;
static enum camera_preview_state test_camera_status = CAMERA_PREVIEW_OWN;

camera_driver_state_t *camera_state_get_ptr(void)
{
   return &test_camera;
}

void camera_driver_preview_open(const camera_preview_sink_t *sink)
{
   test_camera.preview = *sink;
   test_camera.preview_on = true;
}

void camera_driver_preview_close(void)
{
   memset(&test_camera.preview, 0, sizeof(test_camera.preview));
   test_camera.preview_on = false;
}

enum camera_preview_state camera_driver_preview_poll(void)
{
   return test_camera_status;
}
