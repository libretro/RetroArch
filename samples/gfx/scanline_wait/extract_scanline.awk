# Pulls the Scanline Sync wait out of gfx/video_driver.c and its state's
# indices out of gfx/video_driver.h, so scanline_wait_test.c runs the
# driver's own code rather than a copy of it.
{ sub(/\r$/, "") }
/^enum video_driver_scanline$/ { en = 1 }
en { idx = idx $0 "\n"; if ($0 ~ /^};/) en = 0; next }
/^VIDEO_NOINLINE static void video_driver_scanline_after_frame\(video_driver_state_t \*video_st,$/ { fn = 1 }
fn { body = body $0 "\n"; if ($0 ~ /^}/) fn = 0; next }
/^static bool display_menu_libretro\(/ { menu = 1 }
menu && /^   if \(libretro_running\)/ { live = 1 }
live && /if \(!core_run\(\)\)/ { found = 1; live = menu = 0 }
live { start = start $0 "\n" }
/^   runloop_st->core_run_time += new_time -/ { timing = 1 }
timing {
   elapsed = elapsed $0 "\n"
   if ($0 ~ /core_run_time += 0;/) timing = 0
}
END {
   if (!found || start == "" || elapsed == "" || timing)
   {
      print "extract_scanline.awk: missing menu frame timing" > "/dev/stderr"
      exit 1
   }
   print "static void menu_frame(test_loop_t *runloop_st, test_input_t *input_st,"
   print "      bool libretro_running, retro_time_t current_time)"
   print "{"
   printf "%s", start
   print "      test_video_sample(runloop_st, t_now + 5000);"
   print "   }"
   print "}"
   print "static void test_video_sample(test_loop_t *runloop_st, retro_time_t new_time)"
   print "{"
   printf "%s", elapsed
   print "}"
   if (idx == "" || body == "")
   {
      print "extract_scanline.awk: an anchor in video_driver.[ch] has moved" > "/dev/stderr"
      exit 1
   }
   print "/* Generated from gfx/video_driver.[ch] by extract_scanline.awk. */"
   printf "%s\n%s", idx, body
}
