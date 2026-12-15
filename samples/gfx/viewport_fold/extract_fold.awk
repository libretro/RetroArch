# Pulls video_viewport_fold_area() out of gfx/video_driver.c, so
# viewport_fold_test.c runs the driver's own code.
{ sub(/\r$/, "") }
/^static unsigned video_viewport_fold_area\(/ { fn = 1 }
fn { body = body $0 "\n"; if ($0 ~ /^}/) fn = 0; next }
END {
   if (body == "")
   {
      print "extract_fold.awk: an anchor in video_driver.c has moved" > "/dev/stderr"
      exit 1
   }
   print "/* Generated from gfx/video_driver.c by extract_fold.awk. */"
   printf "%s", body
}
