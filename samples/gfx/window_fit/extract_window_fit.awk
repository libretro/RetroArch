# Pulls video_driver_window_fit_dims() out of gfx/video_driver.c, so
# window_fit_test.c runs the driver's own code rather than a copy.
{ sub(/\r$/, "") }
/^static unsigned video_driver_window_fit_dims\(/ { on = 1 }
on { body = body $0 "\n" }
on && /^}/ { on = 0; done = 1 }
END {
   if (!done)
   {
      print "extract_window_fit.awk: an anchor in video_driver.c has moved" > "/dev/stderr"
      exit 1
   }
   print "/* Generated from gfx/video_driver.c by extract_window_fit.awk. */"
   printf "%s", body
}
