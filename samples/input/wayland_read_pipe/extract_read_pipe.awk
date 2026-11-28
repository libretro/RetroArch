# Pulls wl_ioready() and wl_read_pipe_all() out of
# input/common/wayland_common.c, so wayland_read_pipe_test.c runs the
# driver's own code.
{ sub(/\r$/, "") }
/^static int wl_ioready\(/ { on = 1 }
on { body = body $0 "\n" }
on && /^static void \*wl_read_pipe_all\(/ { last = 1 }
on && last && /^}/ { on = 0; done = 1 }
END {
   if (!done)
   {
      print "extract_read_pipe.awk: an anchor in wayland_common.c has moved" > "/dev/stderr"
      exit 1
   }
   print "/* Generated from input/common/wayland_common.c by extract_read_pipe.awk. */"
   printf "%s", body
}
