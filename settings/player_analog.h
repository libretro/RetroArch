/* Per-port versions of the legacy analog settings. The unnumbered
 * keys remain the fallback for ports without their own value. */
#define PLAYER_ANALOG_FLOATS(X) \
   X(axis_threshold, AXIS_THRESHOLD, BUTTON_AXIS_THRESHOLD, DEFAULT_AXIS_THRESHOLD, SETTING_FMT_3, 0.05f, 0.99f, 0.01f) \
   X(analog_outer_deadzone, ANALOG_OUTER_DEADZONE, ANALOG_OUTER_DEADZONE, DEFAULT_ANALOG_OUTER_DEADZONE, SETTING_FMT_2, 0.0f, 0.5f, 0.05f) \
   X(analog_anti_deadzone, ANALOG_ANTI_DEADZONE, ANALOG_ANTI_DEADZONE, DEFAULT_ANALOG_ANTI_DEADZONE, SETTING_FMT_2, 0.0f, 0.9f, 0.05f) \
   X(analog_response_curve, ANALOG_RESPONSE_CURVE, ANALOG_RESPONSE_CURVE, DEFAULT_ANALOG_RESPONSE_CURVE, SETTING_FMT_1, 0.5f, 3.0f, 0.1f) \
   X(analog_sensitivity, ANALOG_SENSITIVITY, ANALOG_SENSITIVITY, DEFAULT_ANALOG_SENSITIVITY, SETTING_FMT_1, -5.0f, 5.0f, 0.1f)
