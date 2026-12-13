# Pulls wl_locked_motion_step() out of input/common/wayland_common.c, so
# wayland_locked_motion_test.c runs the driver's own code.
{ sub(/\r$/, "") }
/^static int wl_locked_motion_step\(/ { on = 1 }
on { body = body $0 "\n" }
on && /^}/ { on = 0; done = 1 }
END {
   if (!done)
   {
      print "extract_locked_motion.awk: an anchor in wayland_common.c has moved" > "/dev/stderr"
      exit 1
   }
   print "/* Generated from input/common/wayland_common.c by extract_locked_motion.awk. */"
   # wayland-util.h's 24.8 fixed point; the denominator is wp-fractional-scale-v1's
   print "typedef int wl_fixed_t;"
   print "#define FRACTIONAL_SCALE_V1_DEN 120"
   printf "%s", body
}
