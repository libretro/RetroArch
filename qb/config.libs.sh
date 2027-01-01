# Use add_opt to set HAVE_FOO variables the first time
# example: add_opt FOO no
#
# Only needed when check_enabled ($2), check_platform, check_lib, check_pkgconf,
# check_header, check_macro and check_switch are not used.
#
# This file also runs once ahead of time in a subshell with QB_DRY set, to
# find the compiles it will run (see qb_compile). Commands that act on
# anything outside the shell, other than the check helpers, are skipped
# when QB_DRY is set, and nothing here exports variables, since a compile
# that ran ahead saw the environment configure started with.

check_switch '' C99 -std=gnu99 ''

if [ "$HAVE_C99" = 'no' ]; then
   HAVE_C99='auto'
   check_switch '' C99 -std=c99 'Cannot find a C99 compatible compiler.'
fi

check_switch cxx CXX11 -std=c++11 ''
check_switch cxx CXX17 -std=c++17 ''
check_switch '' NOUNUSED -Wno-unused-result ''
check_switch '' NOUNUSED_VARIABLE -Wno-unused-variable ''

# There are still broken 64-bit Linux distros out there. :)
[ -z "$CROSS_COMPILE" ] && [ -d /usr/lib64 ] && add_dirs LIBRARY /usr/lib64

[ -z "$CROSS_COMPILE" ] && [ -d /opt/local/lib ] && add_dirs LIBRARY /opt/local/lib

[ "${GLOBAL_CONFIG_DIR:-}" ] ||
{	case "$PREFIX" in
		/usr*) GLOBAL_CONFIG_DIR=/etc ;;
		*) GLOBAL_CONFIG_DIR="$PREFIX"/etc ;;
	esac
}

DYLIB=-ldl
CLIB=-lc
PTHREADLIB=-lpthread
SOCKETLIB=-lc
SOCKETHEADER=
INCLUDES='usr/include usr/local/include'
SORT='sort'
EXTRA_GL_LIBS=''
VC_PREFIX=''

if [ "$OS" = 'BSD' ]; then
   [ -d /usr/local/include ] && add_dirs INCLUDE /usr/local/include
   [ -d /usr/local/lib ] && add_dirs LIBRARY /usr/local/lib
   DYLIB=-lc;
elif [ "$OS" = 'Darwin' ]; then
   DYLIB=
elif [ "$OS" = 'Haiku' ]; then
   DYLIB=""
   CLIB=-lroot
   PTHREADLIB=-lroot
   SOCKETLIB=-lnetwork
   CFLAGS="$CFLAGS -D_BSD_SOURCE"
elif [ "$OS" = 'Win32' ]; then
   SOCKETLIB=-lws2_32
   SOCKETHEADER="#include <winsock2.h>"
   DYLIB=
elif [ "$OS" = 'Cygwin' ]; then
   die 1 'Error: Cygwin is not a supported platform. See https://bot.libretro.com/docs/compilation/windows/'
elif [ "$OS" = 'SunOS' ]; then
   SORT='gsort'
fi

add_define MAKEFILE DATA_DIR "$SHARE_DIR"
add_define MAKEFILE DYLIB_LIB "$DYLIB"

check_lib '' SYSTEMD -lsystemd sd_get_machine_names

if [ "$HAVE_VIDEOCORE" != "no" ]; then
   check_pkgconf VC_TEST bcm_host

   # use fallback if pkgconfig is not available
   if [ -z "$VC_TEST_LIBS" ]; then
      [ -d /opt/vc/lib ] && add_dirs LIBRARY /opt/vc/lib /opt/vc/lib/GL
      check_lib '' VIDEOCORE -lbcm_host bcm_host_init "-lvcos -lvchiq_arm"
   else
      add_opt VIDEOCORE "$HAVE_VC_TEST"
   fi
fi

if [ "$HAVE_VIDEOCORE" = 'yes' ]; then
   HAVE_OPENGLES='auto'
   VC_PREFIX='brcm'
   INCLUDES="${INCLUDES} opt/vc/include"

   # use fallback if pkgconfig is not available
   if [ -z "$VC_TEST_LIBS" ]; then
      [ -d /opt/vc/include ] && add_dirs INCLUDE /opt/vc/include
      [ -d /opt/vc/include/interface/vcos/pthreads ] && add_dirs INCLUDE /opt/vc/include/interface/vcos/pthreads
      [ -d /opt/vc/include/interface/vmcs_host/linux ] && add_dirs INCLUDE /opt/vc/include/interface/vmcs_host/linux
      EXTRA_GL_LIBS="-lbrcmEGL -lbrcmGLESv2 -lbcm_host -lvcos -lvchiq_arm"
   fi
fi

# The dispmanx video driver is built against the legacy Broadcom VideoCore
# firmware stack (bcm_host.h, libbcm_host) from /opt/vc, which is absent on
# the Raspberry Pi 4 and later (they use the open-source Mesa/DRM-KMS path).
# Without VideoCore the driver cannot compile, so auto-disable it here with a
# clear notice rather than failing later with "bcm_host.h: No such file".
if [ "$HAVE_DISPMANX" = 'yes' ] && [ "$HAVE_VIDEOCORE" != 'yes' ]; then
   HAVE_DISPMANX='no'
   die : 'Notice: Dispmanx support disabled, VideoCore (bcm_host) was not found.'
fi

if [ "$HAVE_PRESERVE_DYLIB" = "yes" ]; then
   die : 'Notice: Disabling dlclose() of shared objects for Valgrind support.'
fi

if [ "$HAVE_NEON" = "yes" ]; then
   add_define MAKEFILE NEON_CFLAGS '-mfpu=neon -marm'
   add_define MAKEFILE NEON_ASFLAGS -mfpu=neon
fi

if [ "$HAVE_FLOATHARD" = "yes" ]; then
   add_define MAKEFILE FLOATHARD_CFLAGS -mfloat-abi=hard
fi

if [ "$HAVE_FLOATSOFTFP" = "yes" ]; then
   add_define MAKEFILE FLOATSOFTFP_CFLAGS -mfloat-abi=softfp
fi


if [ "$HAVE_ANGLE" = 'yes' ]; then
   eval "HAVE_EGL=\"yes\""
   add_dirs INCLUDE ./gfx/include/ANGLE
   add_opt OPENGL no
   add_opt OPENGLES yes
   add_define MAKEFILE OPENGLES_LIBS "-lGLESv2"

   case "$PLATFORM_NAME" in
      MINGW32* )
         add_dirs LIBRARY ./pkg/windows/x86
      ;;
      MINGW64* )
         add_dirs LIBRARY ./pkg/windows/x86_64
      ;;
   esac
else
   check_header '' EGL EGL/egl.h EGL/eglext.h
   # some systems have EGL libs, but no pkgconfig
   # https://github.com/linux-sunxi/sunxi-mali/pull/8
   check_val '' EGL "-l${VC_PREFIX}EGL $EXTRA_GL_LIBS" '' "${VC_PREFIX}egl" '' '' true
fi

if [ "$HAVE_EGL" = 'yes' ]; then
   EGL_LIBS="$EGL_LIBS $EXTRA_GL_LIBS"
fi

# .xdelta softpatching is a self-contained VCDIFF decoder in
# libretro-common now; it has no external dependency, so there is
# nothing to probe for.
[ "$HAVE_XDELTA" = 'auto' ] && HAVE_XDELTA='yes'
check_lib '' SSA '-lfribidi -lass' ass_library_init
check_lib '' SSE '-msse -msse2'
check_pkgconf EXYNOS libdrm_exynos

if [ "$LIBRETRO" ]; then
   die : 'Notice: Explicit libretro used, disabling dynamic libretro loading ...'
   add_opt DYNAMIC no
else
   LIBRETRO="-lretro"
fi

[ "$HAVE_DYNAMIC" = 'yes' ] || {
   check_lib '' RETRO "$LIBRETRO" retro_init "$DYLIB" '' '' 'Cannot find libretro, did you forget --with-libretro="-lretro"?'
   add_define MAKEFILE libretro "$LIBRETRO"
}

add_define MAKEFILE ASSETS_DIR "${ASSETS_DIR:-$SHARE_DIR}/retroarch"
add_define MAKEFILE FILTERS_DIR "${FILTERS_DIR:-$SHARE_DIR}/retroarch"
add_define MAKEFILE CORE_INFO_DIR "${CORE_INFO_DIR:-$SHARE_DIR}/retroarch"
add_define MAKEFILE BIN_DIR "${BIN_DIR:-${PREFIX}/bin}"
add_define MAKEFILE DOC_DIR "${DOC_DIR:-${SHARE_DIR}/doc/retroarch}"
add_define MAKEFILE MAN_DIR "${MAN_DIR:-${SHARE_DIR}/man}"

check_platform DOS SHADERPIPELINE 'Shader-based pipelines are' false
check_platform DOS LANGEXTRA 'Extra languages are' false

check_lib '' THREADS "$PTHREADLIB" pthread_create
check_enabled THREADS THREAD_STORAGE 'Thread Local Storage' 'Threads are' false
check_lib '' THREAD_STORAGE "$PTHREADLIB" pthread_key_create

check_pkgconf LIBCHECK check 0.15

if [ "$OS" = 'Linux' ]; then
   check_header '' CDROM sys/ioctl.h scsi/sg.h
fi

check_platform 'Linux Win32' CDROM 'CD-ROM is' user

if [ "$OS" = 'Linux' ]; then
   check_header '' NFC_LINUX linux/netlink.h linux/genetlink.h
fi

check_platform Linux NFC_LINUX 'The Linux NFC reader is' true
check_enabled THREADS NFC_LINUX 'the Linux NFC reader' 'Threads are' false

if [ "$OS" = 'Win32' ]; then
   add_opt DYLIB yes
else
   check_lib '' DYLIB "$DYLIB" dlopen
fi

check_lib '' NETWORKING "$SOCKETLIB" socket "" "$SOCKETHEADER"

if [ "$HAVE_NETWORKING" != 'no' ]; then
   add_opt GETADDRINFO auto
   add_opt SOCKET_LEGACY no

   # WinXP+ implements getaddrinfo()
   if [ "$OS" = 'Win32' ]; then
      HAVE_GETADDRINFO=yes
   else
      check_lib '' GETADDRINFO "$SOCKETLIB" getaddrinfo
      if [ "$HAVE_GETADDRINFO" != 'yes' ]; then
         HAVE_SOCKET_LEGACY=yes
         die : 'Notice: RetroArch will use legacy socket support'
      fi
   fi

   add_opt NETWORK_CMD yes
else
   add_opt NETWORK_CMD no
fi

check_enabled RWEBM WEBMPLAYER 'the WebM player' 'RWEBM is' false
check_enabled RVP9 WEBMPLAYER 'the WebM player' 'RVP9 is' false

check_enabled DYNAMIC LINK 'link sessions' 'Dynamic cores are' false
check_enabled RUNAHEAD LINK 'link sessions' 'Run-ahead is' false

# libco's mingw backends are x86 and x86-64 alone
if [ "$OS" = 'Win32' ] && [ "$HAVE_LINK" != 'no' ]; then
   case "$($CC -dumpmachine 2>/dev/null)" in
      i?86-*|x86_64-*) ;;
      *)
         [ "${USER_LINK:-}" = 'yes' ] && \
            die 1 'Error: link sessions on Windows need x86 or x86-64.'
         HAVE_LINK=no
         die : 'Notice: link sessions on Windows need x86 or x86-64, disabling them.'
         ;;
   esac
fi

# Link sessions need a libco backend that builds and runs here
link_backend='#if defined(__amd64__)
#elif (defined(__powerpc64__) || defined(_ARCH_PPC64)) && defined(_CALL_ELF) && _CALL_ELF == 2
#elif defined(__i386__) || defined(_ARCH_PPC)
#if defined(__OpenBSD__) || defined(__NetBSD__)
#error x86.c and ppc.c make their code writable and executable, which W^X refuses
#endif
#elif defined(__riscv) && __riscv_xlen == 64
#elif defined(__s390x__) || defined(__loongarch_lp64)
#elif defined(__arm__) || defined(__ARM_EABI__)
#if !defined(__APPLE__) && !defined(__FreeBSD__) && !defined(__NetBSD__) && !defined(__OpenBSD__)
#include <malloc.h>
#endif
#elif defined(__aarch64__) || defined(__mips__)
#if !defined(__APPLE__) && !defined(__OpenBSD__)
#include <malloc.h>
#endif
#else
#error only sjlj.c, which longjmps into a signal handler that has returned
#endif
int main(void) { return 0; }
'
if [ "$HAVE_LINK" != 'no' ]; then
   printf %s 'Checking for a libco backend ... '
   if qb_compile "$TEMP_C" "$link_backend" $CC -c -o "$TEMP_EXE" "$TEMP_C" \
         $BUILD_DIRS $CFLAGS; then
      printf %s\\n 'yes'
   else
      printf %s\\n 'no'
      [ "${USER_LINK:-}" = 'yes' ] && \
         die 1 'Error: link sessions need a libco backend that works on this platform.'
      HAVE_LINK=no
      die : 'Notice: link sessions need a libco backend that works on this platform, disabling them.'
   fi
fi

check_enabled NETWORKING CHEEVOS cheevos 'Networking is' false
check_enabled NETWORKING PYROWAVE 'PyroWave streaming' 'Networking is' false
check_enabled NETWORKING DISCORD discord 'Networking is' false
check_enabled NETWORKING SSL ssl 'Networking is' false
check_enabled NETWORKING MCP 'the MCP server' 'Networking is' false
check_enabled NETWORKING TRANSLATE OCR 'Networking is' false
check_enabled NETWORKING HAVE_NETPLAYDISCOVERY 'Netplay discovery' 'Networking is' false

check_enabled NETWORKING NETWORKGAMEPAD 'the networked game pad' 'Networking is' true

check_lib '' STDIN_CMD "$CLIB" fcntl

if [ "$HAVE_NETWORK_CMD" = "yes" ] || [ "$HAVE_STDIN_CMD" = "yes" ]; then
   add_opt COMMAND yes
else
   add_opt COMMAND no
fi

check_lib '' GETOPT_LONG "$CLIB" getopt_long

if [ "$HAVE_DYLIB" = 'no' ] && [ "$HAVE_DYNAMIC" = 'yes' ]; then
   die 1 'Error: Dynamic loading of libretro is enabled, but your platform does not appear to have dlopen(), use --disable-dynamic or --with-libretro="-lretro".'
fi

check_val '' ALSA -lasound alsa alsa '' '' false
check_val '' CACA -lcaca '' caca '' '' false
check_val '' SIXEL -lsixel '' libsixel 1.6.0 '' false

check_macro AUDIOIO AUDIO_SETINFO sys/audioio.h

if [ "$HAVE_OSS" != 'no' ]; then
   check_header '' OSS sys/soundcard.h
   check_header '' OSS_BSD soundcard.h
   check_lib '' OSS_LIB -lossaudio
fi

check_platform Linux TINYALSA 'Tinyalsa is' true
check_platform Linux RPILED 'The RPI led driver is' true

check_platform Darwin METAL 'Metal is' true

if [ "$OS" = 'Darwin' ]; then
   # Detect whether we're building against a pre-10.7 (Lion) macOS target.
   # Many modern Apple APIs used by RetroArch require 10.7 or later
   # (Metal, Vulkan/MoltenVK, GCD, NSWindowDelegate protocol, C11
   # <stdatomic.h>, AVFoundation, @available).  On Tiger/Leopard /
   # PowerPC / Xcode 3.1 those APIs are absent and builds fail.
   #
   # We also compute macos_target_pre_10_11 for code that requires
   # Xcode 7-era Obj-C features (nullability macros, lightweight
   # generics) - those need SDK 10.11 / Xcode 7 or newer.
   #
   # MACOSX_DEPLOYMENT_TARGET (set by the invoker or the toolchain)
   # takes priority over sw_vers, because on a cross-build the host
   # OS version may be newer than the target.
   macos_target_pre_10_5=no
   macos_target_pre_10_7=no
   macos_target_pre_10_11=no
   macos_target_ver="${MACOSX_DEPLOYMENT_TARGET:-}"
   if [ -z "$macos_target_ver" ] && command -v sw_vers >/dev/null 2>&1; then
      macos_target_ver="$(sw_vers -productVersion 2>/dev/null)"
   fi
   if [ -n "$macos_target_ver" ]; then
      mt_major=$(printf %s "$macos_target_ver" | cut -d. -f1)
      mt_minor=$(printf %s "$macos_target_ver" | cut -d. -f2)
      [ -z "$mt_major" ] && mt_major=0
      [ -z "$mt_minor" ] && mt_minor=0
      if [ "$mt_major" -lt 10 ] || \
         { [ "$mt_major" -eq 10 ] && [ "$mt_minor" -lt 5 ]; }; then
         macos_target_pre_10_5=yes
      fi
      if [ "$mt_major" -lt 10 ] || \
         { [ "$mt_major" -eq 10 ] && [ "$mt_minor" -lt 7 ]; }; then
         macos_target_pre_10_7=yes
      fi
      if [ "$mt_major" -lt 10 ] || \
         { [ "$mt_major" -eq 10 ] && [ "$mt_minor" -lt 11 ]; }; then
         macos_target_pre_10_11=yes
      fi
      unset mt_major mt_minor
   fi

   # macOS: the Metal and Vulkan (MoltenVK) defaults differ from what the
   # generic qb logic produces.
   #   * HAVE_METAL defaults to 'no' in config.params.sh so check_platform
   #     early-outs. Force it on here so the Metal video driver is built,
   #     unless the user explicitly passed --disable-metal.
   #   * HAVE_VULKAN is forced on alongside it. Link-time libvulkan is
   #     not required on Darwin; MoltenVK is loaded dynamically at
   #     runtime by gfx/common/vulkan_common.c.
   # Skip the force-on on pre-10.7 targets â€” Metal is 10.11+ and
   # MoltenVK is 10.11+, so neither is buildable on Tiger/Leopard.
   if [ "$macos_target_pre_10_7" = 'no' ]; then
      [ "${USER_METAL:-}"  != 'no' ] && HAVE_METAL=yes
      [ "${USER_VULKAN:-}" != 'no' ] && HAVE_VULKAN=yes
   else
      die : "Notice: macOS target $macos_target_ver is pre-10.7; Metal/Vulkan not forced on (neither is available before 10.11)."
   fi

   check_platform Darwin COCOA 'Cocoa is' true
   check_lib '' COREAUDIO "-framework AudioUnit" AudioUnitInitialize
   check_lib '' CORETEXT "-framework CoreText" CTFontCreateWithName
   # The modeline engine stays on: macOS cannot program a timing (the
   # Apple display server has no modeline ops), but the engine also
   # carries the EDID reader that System Information > Display
   # Information > EDID shows, and that works here.

   # The microphone driver (audio/drivers/coreaudio_mic_macos.m) uses
   # C11 <stdatomic.h>, which requires a 10.6/10.7-era SDK or newer.
   # On Xcode 3.1 / 10.4-10.5 / PowerPC the header doesn't exist and
   # the driver cannot be compiled.  Auto-disable microphone support
   # on pre-10.7 targets unless the user passed --enable-microphone.
   if [ "$macos_target_pre_10_7" = 'yes' ] && \
      [ "${USER_MICROPHONE:-}" != 'yes' ] && \
      [ "$HAVE_MICROPHONE" != 'no' ]; then
      HAVE_MICROPHONE=no
      die : "Notice: macOS target $macos_target_ver is pre-10.7; disabling microphone (requires C11 <stdatomic.h>).  Override with --enable-microphone."
   fi

   # RetroArchPlaylistManager.m/.h uses Obj-C nullability macros
   # (NS_ASSUME_NONNULL_BEGIN/END, nullable, _Nonnull) and
   # lightweight generics (NSArray<...>) - all Xcode 7+ (2015)
   # features requiring SDK 10.11 / iOS 9.0 or newer.  Enable on
   # iOS/tvOS (any HAVE_COCOATOUCH build is modern enough in
   # practice) and on macOS 10.11+ targets.  Disable on pre-10.11
   # macOS where GCC/old-clang can't parse the syntax.
   if [ "$HAVE_COCOATOUCH" = 'yes' ] || \
      [ "$macos_target_pre_10_11" = 'no' ]; then
      HAVE_RETROARCH_PLAYLIST_MANAGER=yes
   else
      HAVE_RETROARCH_PLAYLIST_MANAGER=no
   fi

   # AVFoundation camera + recording drivers.  The framework itself
   # is Apple-wide, but the RetroArch driver sources (camera/drivers/
   # avfoundation.m, record/drivers/record_avfoundation.m) use APIs
   # that landed in macOS 10.7 (AVCaptureSession, dispatch_queue_t
   # blocks, @autoreleasepool as a statement).  On iOS/tvOS any
   # HAVE_COCOATOUCH build is modern enough in practice.  On macOS
   # gate on the same 10.7 threshold we already use for
   # Metal/Vulkan/microphone.  Also requires the AVFoundation
   # framework to be present in the SDK (checked immediately below);
   # we pre-check it here so the version gate and framework gate are
   # evaluated together before macos_target_ver goes out of scope.
   check_lib '' AVFOUNDATION "-framework AVFoundation"
   if [ "${USER_AVF:-}" = 'no' ]; then
      HAVE_AVF=no
   elif [ "$HAVE_AVFOUNDATION" != 'yes' ]; then
      HAVE_AVF=no
      [ "${USER_AVF:-}" = 'yes' ] && \
         die 1 "Forced AVFoundation enable but -framework AVFoundation is not available in the SDK."
   elif [ "$HAVE_COCOATOUCH" = 'yes' ] || \
        [ "$macos_target_pre_10_7" = 'no' ]; then
      HAVE_AVF=yes
   else
      HAVE_AVF=no
      die : "Notice: macOS target $macos_target_ver is pre-10.7; disabling AVFoundation camera/recording drivers.  Override with --enable-avf."
   fi

   # The CoreLocation driver (location/drivers/corelocation.m) is
   # written for ARC, blocks and @available - a clang-era file.  A
   # pre-10.7 target is a GCC-era target with none of those, so the
   # driver is left out there unless the user asks for it.
   if [ "$macos_target_pre_10_7" = 'yes' ] && \
      [ "${USER_CORELOCATION:-}" != 'yes' ] && \
      [ "$HAVE_CORELOCATION" != 'no' ]; then
      HAVE_CORELOCATION=no
      die : "Notice: macOS target $macos_target_ver is pre-10.7; disabling CoreLocation (requires ARC and blocks).  Override with --enable-corelocation."
   fi

   # IOHIDManager (the joypad HID driver) is 10.5.  A 10.4 target
   # leaves it out unless asked; the binary then launches on Tiger
   # with keyboard and mouse input.
   if [ "$macos_target_pre_10_5" = 'yes' ] && \
      [ "${USER_IOHIDMANAGER:-}" != 'yes' ] && \
      [ "$HAVE_IOHIDMANAGER" != 'no' ]; then
      HAVE_IOHIDMANAGER=no
      die : "Notice: macOS target $macos_target_ver is pre-10.5; disabling IOHIDManager joypad support (10.5 API).  Override with --enable-iohidmanager."
   fi

   unset macos_target_ver macos_target_pre_10_5 macos_target_pre_10_7 macos_target_pre_10_11

   check_lib '' COCOA "-framework AppKit" NSApplicationMain

   check_lib '' CORELOCATION "-framework CoreLocation"
   check_lib '' IOHIDMANAGER "-framework IOKit" IOHIDManagerCreate
   check_lib '' AL "-framework OpenAL" alcOpenDevice
   # MFi (Made For iPhone) / GameController.framework joypad support.
   # Used for any modern gamepad on macOS (Xbox, DualShock, DualSense, MFi).
   # Matches the -DHAVE_MFI default in pkg/apple/BaseConfig.xcconfig.
   check_lib '' MFI "-framework GameController"
   HAVE_X11=no # X11 breaks on recent OSXes even if present.
   HAVE_SDL=no
   HAVE_SW2=no
else
   check_lib '' AL -lopenal alcOpenDevice
fi

check_pkgconf RSOUND rsound 1.1
check_pkgconf ROAR libroar 1.0.12
check_val '' JACK -ljack '' jack 0.120.1 '' false
check_val '' PULSE -lpulse '' libpulse '' '' false
# The driver's writer hands audio to the server's thread through a
# lock-free ring and parks on an eventcount, both threads-only.
check_enabled THREADS PULSE PulseAudio 'Threads are' false
check_val '' PIPEWIRE -lpipewire-0.3 'pipewire-0.3 spa-0.2' libpipewire-0.3 '' '' false
# PIPEWIRE_STABLE only qualifies PIPEWIRE (it gates the camera driver), so
# it must not be probed when PipeWire itself is off: with --disable-pipewire
# and libpipewire installed it used to end up defined on its own.
if [ "$HAVE_PIPEWIRE" = 'no' ]; then
   add_opt PIPEWIRE_STABLE no
else
   check_val '' PIPEWIRE_STABLE -lpipewire-0.3 'pipewire-0.3 spa-0.2' libpipewire-0.3 1.0.0 '' false
fi

# Without pkg-config the library check above cannot see the version, so
# PIPEWIRE_STABLE takes it from the headers instead.
if [ "$HAVE_PIPEWIRE_STABLE" = 'yes' ] && [ "$PKG_CONF_PATH" = 'none' ]; then
   printf %s 'Checking PipeWire headers >= 1.0.0 ... '
   if qb_compile "$TEMP_C" "#include <pipewire/version.h>$NL#if !PW_CHECK_VERSION(1, 0, 0)$NL#error PipeWire older than 1.0.0$NL#endif${NL}int main(void) { return 0; }$NL" \
         $CC -o "$TEMP_EXE" "$TEMP_C" \
         $BUILD_DIRS $CFLAGS $PIPEWIRE_STABLE_CFLAGS $LDFLAGS; then
      printf %s\\n 'yes'
   else
      printf %s\\n 'no'
      HAVE_PIPEWIRE_STABLE=no
   fi
fi
check_val '' SDL -lSDL SDL sdl 1.2.10 '' true
check_val '' SDL2 -lSDL2 SDL2 sdl2 2.0.0 '' true
check_val '' SDL3 -lSDL3 SDL3 sdl3 3.2.20 '' true

if [ "$HAVE_SDL3" = 'yes' ] && { [ "$HAVE_SDL2" = 'yes' ] || [ "$HAVE_SDL" = 'yes' ]; }; then
   if [ "$USER_SDL2" = 'yes' ] && [ "$USER_SDL3" != 'yes' ]; then
      die : 'Notice: SDL2 was explicitly enabled, disabling SDL3 drivers.'
      HAVE_SDL3=no
   else
      die : 'Notice: SDL drivers will be replaced by SDL3 ones.'
      HAVE_SDL=no
      HAVE_SDL2=no
   fi
fi
if [ "$HAVE_SDL2" = 'yes' ] && [ "$HAVE_SDL" = 'yes' ]; then
   die : 'Notice: SDL drivers will be replaced by SDL2 ones.'
   HAVE_SDL=no
fi

check_enabled CXX11 CXX C++ 'C++11 support is' false
check_enabled CXX17 CXX C++ 'C++17 support is' false

check_platform Haiku DISCORD 'Discord is' false
check_enabled CXX DISCORD discord 'The C++ compiler is' false
check_enabled CXX QT 'Qt companion' 'The C++ compiler is' false

if [ "$HAVE_QT" != 'no' ]; then
   _have_qt=$HAVE_QT
   if [ "$HAVE_CXX17" = 'yes' ]; then
      check_pkgconf QT6CORE Qt6Core 6.2 '' '' nopkg
      check_pkgconf QT6GUI Qt6Gui 6.2 '' '' nopkg
      check_pkgconf QT6WIDGETS Qt6Widgets 6.2 '' '' nopkg
      #check_pkgconf QT6WEBENGINE Qt6WebEngine 6.2

      # Without pkg-config, Qt's own qmake answers for its headers and
      # libraries.
      if [ "$PKG_CONF_PATH" = 'none' ] && _qmake="$(nopkg_qmake 6)"; then
         _qh="$("$_qmake" -query QT_INSTALL_HEADERS)"
         _ql="-L$("$_qmake" -query QT_INSTALL_LIBS)"
         _qspec="$("$_qmake" -query QT_INSTALL_ARCHDATA)/mkspecs/$("$_qmake" -query QMAKE_XSPEC)"
         [ -d "$_qspec" ] || _qspec=''
         check_nopkg cxx QT6CORE "$_ql -lQt6Core" \
            "$_qh/QtCore $_qh -DQT_CORE_LIB $_qspec" \
            '#include <QtCore/QCoreApplication>
int main(int argc, char **argv) { QCoreApplication a(argc, argv); return 0; }' \
            "$CXX17_CFLAGS -fPIC"
         check_nopkg cxx QT6GUI "$_ql -lQt6Gui -lQt6Core" \
            "$_qh/QtGui $_qh $_qh/QtCore -DQT_GUI_LIB -DQT_CORE_LIB $_qspec" \
            '#include <QtGui/QGuiApplication>
int main(int argc, char **argv) { QGuiApplication a(argc, argv); return 0; }' \
            "$CXX17_CFLAGS -fPIC"
         check_nopkg cxx QT6WIDGETS "$_ql -lQt6Widgets -lQt6Gui -lQt6Core" \
            "$_qh/QtWidgets $_qh $_qh/QtCore $_qh/QtGui -DQT_WIDGETS_LIB -DQT_GUI_LIB -DQT_CORE_LIB $_qspec" \
            '#include <QtWidgets/QApplication>
int main(int argc, char **argv) { QApplication a(argc, argv); return 0; }' \
            "$CXX17_CFLAGS -fPIC"
      fi


      check_enabled QT6CORE QT Qt 'Qt6Core is' user
      check_enabled QT6GUI QT Qt 'Qt6GUI is' user
      check_enabled QT6WIDGETS QT Qt 'Qt6Widgets is' user
      #check_enabled QT6WEBENGINE QT Qt 'Qt6Webengine is' user

      if [ "$HAVE_QT6CORE" = 'yes' ] && \
         [ "$HAVE_QT6GUI" = 'yes' ] &&  \
         [ "$HAVE_QT6WIDGETS" = 'yes' ]
      then
         HAVE_QT6='yes'
         add_define MAKEFILE HAVE_QT6 1
         add_define CONFIG HAVE_QT6 1
      fi
   fi
   if [ "$HAVE_QT6" != 'yes' ]; then
      HAVE_QT=$_have_qt
      check_pkgconf QT5CORE Qt5Core 5.2 '' '' nopkg
      check_pkgconf QT5GUI Qt5Gui 5.2 '' '' nopkg
      check_pkgconf QT5WIDGETS Qt5Widgets 5.2 '' '' nopkg
      #check_pkgconf QT5WEBENGINE Qt6WebEngine 5.2

      # Without pkg-config, Qt's own qmake answers for its headers and
      # libraries.
      if [ "$PKG_CONF_PATH" = 'none' ] && _qmake="$(nopkg_qmake 5)"; then
         _qh="$("$_qmake" -query QT_INSTALL_HEADERS)"
         _ql="-L$("$_qmake" -query QT_INSTALL_LIBS)"
         _qspec="$("$_qmake" -query QT_INSTALL_ARCHDATA)/mkspecs/$("$_qmake" -query QMAKE_XSPEC)"
         [ -d "$_qspec" ] || _qspec=''
         check_nopkg cxx QT5CORE "$_ql -lQt5Core" \
            "$_qh/QtCore $_qh -DQT_CORE_LIB $_qspec" \
            '#include <QtCore/QCoreApplication>
int main(int argc, char **argv) { QCoreApplication a(argc, argv); return 0; }' \
            "$CXX11_CFLAGS -fPIC"
         check_nopkg cxx QT5GUI "$_ql -lQt5Gui -lQt5Core" \
            "$_qh/QtGui $_qh $_qh/QtCore -DQT_GUI_LIB -DQT_CORE_LIB $_qspec" \
            '#include <QtGui/QGuiApplication>
int main(int argc, char **argv) { QGuiApplication a(argc, argv); return 0; }' \
            "$CXX11_CFLAGS -fPIC"
         check_nopkg cxx QT5WIDGETS "$_ql -lQt5Widgets -lQt5Gui -lQt5Core" \
            "$_qh/QtWidgets $_qh $_qh/QtCore $_qh/QtGui -DQT_WIDGETS_LIB -DQT_GUI_LIB -DQT_CORE_LIB $_qspec" \
            '#include <QtWidgets/QApplication>
int main(int argc, char **argv) { QApplication a(argc, argv); return 0; }' \
            "$CXX11_CFLAGS -fPIC"
      fi


      check_enabled QT5CORE QT Qt 'Qt5Core is' true
      check_enabled QT5GUI QT Qt 'Qt5GUI is' true
      check_enabled QT5WIDGETS QT Qt 'Qt5Widgets is' true
      #check_enabled QT5WEBENGINE QT Qt 'Qt5Webengine is' true
   fi

   if [ "$HAVE_QT" != yes ]; then
      die : 'Notice: Qt support disabled, required libraries were not found.'
   fi
   moc_start

   check_pkgconf OPENSSL openssl 1.0.0 '' '' nopkg
   check_nopkg '' OPENSSL '-lssl -lcrypto' '' \
      '#include <openssl/ssl.h>
int main(void) { return SSL_new(NULL) != NULL; }'
fi

check_val '' FLAC '-lFLAC' '' flac '' '' false


check_enabled SSL RETROSSL 'retro ssl' 'ssl is' false
check_enabled CRYPTO RETROSSL 'retro ssl' 'crypto is' false
check_enabled DYNAMIC CORE_SIGNATURES 'core signatures' 'dynamic loading is' false
check_enabled CRYPTO CORE_SIGNATURES 'core signatures' 'crypto is' false
check_enabled CORE_SIGNATURES CORE_LOAD_CHECK 'core load check' 'core signatures is' false
check_enabled CORE_SIGNATURES CORE_SIGNING_TEST_KEY 'core signing test key' 'core signatures is' false
check_enabled SSL MBEDTLS 'system mbedtls' 'ssl is' false
check_enabled SSL BEARSSL 'system bearssl' 'ssl is' false

# The built-in client is the default and needs no library. A system
# mbedTLS or BearSSL replaces it when asked for, and is then required:
# nothing is bundled any more, so a library asked for and not found is
# an error rather than a silent fallback.
if [ "$HAVE_MBEDTLS" = 'yes' ] && [ "$HAVE_BEARSSL" = 'yes' ]; then
  die 1 "Can't enable multiple SSL backends"
fi
if [ "$HAVE_MBEDTLS" = 'yes' ]; then
  check_val '' MBEDTLS '-lmbedtls' 'mbedtls' mbedtls 2.5.1 '' true
  check_val '' MBEDX509 '-lmbedx509' 'mbedtls' mbedx509 2.5.1 '' true
  check_val '' MBEDCRYPTO '-lmbedcrypto' 'mbedtls' mbedcrypto 2.5.1 '' true
  if [ "$HAVE_MBEDTLS" = 'yes' ] && [ -z "$MBEDTLS_VERSION" ]; then
    # Ancient versions (such as the one included in the Ubuntu version used
    # for build checks) don't have this header
    check_header '' MBEDTLS mbedtls/net_sockets.h
  fi
  if [ "$HAVE_MBEDTLS" != 'yes' ] || [ "$HAVE_MBEDX509" != 'yes' ] || [ "$HAVE_MBEDCRYPTO" != 'yes' ]; then
    die 1 'Error: --enable-mbedtls requires a system mbedTLS (mbedtls, mbedx509 and mbedcrypto), and none was found.'
  fi
  HAVE_RETROSSL=no
fi
if [ "$HAVE_BEARSSL" = 'yes' ]; then
  check_lib '' BEARSSL -lbearssl br_ssl_client_init_full
  check_header '' BEARSSL bearssl.h
  if [ "$HAVE_BEARSSL" != 'yes' ]; then
    die 1 'Error: --enable-bearssl requires a system BearSSL, and none was found.'
  fi
  HAVE_RETROSSL=no
fi

SSL_BACKEND_CHOSEN=no
if [ "$HAVE_RETROSSL" = "yes" ] || [ "$HAVE_MBEDTLS" = "yes" ] || [ "$HAVE_BEARSSL" = "yes" ]; then
  SSL_BACKEND_CHOSEN=yes
fi
# The built-in client comes first: no library to find, and the
# one every main build ships.
if [ "$SSL_BACKEND_CHOSEN" = "no" ] && [ "$HAVE_RETROSSL" = "auto" ]; then
  HAVE_RETROSSL=yes
  SSL_BACKEND_CHOSEN=yes
fi
if [ "$HAVE_RETROSSL" = "auto" ]; then HAVE_RETROSSL=no; fi
check_enabled RETROSSL SYSTEM_CA 'system CA bundle' 'retro ssl is' false
if [ "$HAVE_MBEDX509" = "auto" ]; then HAVE_MBEDX509=no; fi
if [ "$HAVE_MBEDCRYPTO" = "auto" ]; then HAVE_MBEDCRYPTO=no; fi

if [ "$HAVE_SSL" = "auto" ]; then HAVE_SSL=$SSL_BACKEND_CHOSEN; fi
if [ "$HAVE_SSL" = "yes" ] && [ "$SSL_BACKEND_CHOSEN" = "no" ]; then die 1 "error: SSL enabled, but all backends disabled"; fi


check_enabled THREADS LIBUSB libusb 'Threads are' false
check_enabled HID LIBUSB libusb 'HID is' false
check_val '' LIBUSB -lusb-1.0 libusb-1.0 libusb-1.0 1.0.13 '' false

# hidraw brings the HID joypad driver on Linux without libusb, which
# stays as --enable-hid leaves it.
check_platform Linux HIDRAW 'hidraw is' true
check_header '' HIDRAW linux/hidraw.h
if [ "$HAVE_HIDRAW" = 'yes' ]; then
   add_opt HID yes
fi

# WinUSB, loaded when used, brings the HID joypad driver on Windows
# for pads bound to it; libusb stays as --enable-hid leaves it.
check_enabled THREADS WINUSB WinUSB 'Threads are' false
check_platform Win32 WINUSB 'WinUSB is' true
if [ "$HAVE_WINUSB" = 'yes' ]; then
   add_opt HID yes
   # Xbox pads' triggers and rumble, where the header is
   check_header '' WGI windows.gaming.input.h
else
   HAVE_WGI=no
fi

# Windows' own Bluetooth stack, loaded when used: the menu's pairing,
# Wii controllers' too, which Windows' settings often cannot pair
if [ "$OS" = 'Win32' ] && [ "$HAVE_BLUETOOTH" = 'no' ] \
      && [ "${USER_BLUETOOTH:-auto}" = 'auto' ] && [ "$HAVE_THREADS" != 'no' ]; then
   HAVE_BLUETOOTH=yes
fi

check_lib '' DINPUT -ldinput8
check_lib '' D3D9 -ld3d9
check_lib '' DSOUND -ldsound

check_enabled DINPUT XINPUT xinput 'Dinput is' true

check_platform Win32 D3D8  'Direct3D 8 is'  true
check_platform Win32 D3D10 'Direct3D 10 is' true
check_platform Win32 D3D11 'Direct3D 11 is' true
check_platform Win32 D3D12 'Direct3D 12 is' true
check_platform Win32 WASAPI 'WASAPI is' true
check_platform Win32 XAUDIO 'XAudio is' true
check_platform Win32 WINMM 'WinMM is' true
check_platform Win32 ASIO 'ASIO is' true
check_platform Win32 WDMKS 'WDM-KS is' true

if [ "$HAVE_BLISSBOX" != 'no' ]; then
   # Linux resolves the pad type through hidraw and only falls back to
   # libusb, so it does not need libusb to be present.
   if [ "$HAVE_LIBUSB" != 'no' ] || [ "$OS" = 'Win32' ] || [ "$OS" = 'Linux' ]; then
      add_opt BLISSBOX yes
   else
      add_opt BLISSBOX no
   fi
fi

# Detect the desktop OpenGL libraries whenever OpenGL is enabled, even if
# OpenGLES is also enabled. Both can be requested together (e.g. distro
# packaging that wants a feature-complete build), and the desktop GL driver
# still needs to link against -lGL. Previously this block was skipped as soon
# as HAVE_OPENGLES=yes, so OPENGL_LIBS was left empty while HAVE_OPENGL stayed
# 'yes' (when forced via --enable-opengl), causing a link failure that only
# went away by adding -lGL by hand. check_lib disables OpenGL on its own if
# the library is not present, so GLES-only systems without desktop GL are
# unaffected.
if [ "$HAVE_OPENGL" != 'no' ]; then
   if [ "$OS" = 'Darwin' ]; then
      check_header '' OPENGL "OpenGL/gl.h"
      check_lib '' OPENGL "-framework OpenGL"
   elif [ "$OS" = 'Win32' ]; then
      check_header '' OPENGL "GL/gl.h"
      check_lib '' OPENGL -lopengl32
   elif [ "$HAVE_GLX" = 'no' ]; then
      # Use vendor-neutral OpenGL implementation instead of GLX
      check_header '' OPENGL "GL/gl.h"
      check_lib '' OPENGL -lOpenGL
   else
      check_header '' OPENGL "GL/gl.h"
      check_lib '' OPENGL -lGL
   fi

   if [ "$HAVE_OPENGL" = 'yes' ]; then
      if [ "$OS" = 'Darwin' ]; then
         check_lib '' CG '-framework Cg' cgCreateContext
      elif [ "$OS" = 'Win32' ]; then
         check_lib cxx CG '-lcg -lcgGL' cgCreateContext
      else
         # On some distros, -lCg doesn't link against -lstdc++ it seems ...
         check_lib cxx CG '-lCg -lCgGL' cgCreateContext
      fi

      check_pkgconf OSMESA osmesa
   fi
else
   add_opt OPENGL no
fi

check_enabled EGL OPENGLES OpenGLES 'EGL is' false
check_enabled EGL OPENGLES3 OpenGLES3 'EGL is' false
check_enabled EGL VG OpenVG 'EGL is' false
check_enabled OPENGL CG Cg 'OpenGL is' false
check_enabled OPENGL OSMESA osmesa 'OpenGL is' false
check_enabled OPENGL OPENGL1 OpenGL1 'OpenGL is' false

if [ "$HAVE_OPENGL" = 'no' ] && [ "$HAVE_OPENGLES3" = 'no' ]; then
   die : 'Notice: OpenGL and OpenGLES3 are disabled. Disabling OpenGL core.'
   HAVE_OPENGL_CORE='no'
elif [ "$HAVE_OPENGLES" != 'no' ] && [ "$HAVE_OPENGLES3" != 'yes' ]; then
   die : 'Notice: OpenGLES2 is enabled. Disabling the OpenGL core driver.'
   HAVE_OPENGL_CORE='no'
fi

check_enabled 'OPENGL OPENGLES OPENGLES3' GLSL GLSL \
   'OpenGL and OpenGLES are' false

check_val '' ZLIB '-lz' '' zlib '' '' false
check_val '' MPV -lmpv '' mpv '' '' false

check_header '' DRMINGW exchndl.h
check_lib '' DRMINGW -lexchndl

check_enabled THREADS FFMPEG FFmpeg 'Threads are' false

if [ "$HAVE_FFMPEG" != 'no' ]; then
   # FFmpeg 3.1's libraries: the recorder and the media player use the
   # send/receive codec API (avcodec_send_frame, libavcodec 57.37).
   check_val '' AVCODEC -lavcodec '' libavcodec 57.48.101 '' false
   check_val '' AVFORMAT -lavformat '' libavformat 57.41.100 '' false
   check_val '' AVDEVICE -lavdevice '' libavdevice 57.0.101 '' false
   check_val '' SWRESAMPLE -lswresample '' libswresample 2.1.100 '' false
   check_val '' AVUTIL -lavutil '' libavutil 55.28.100 '' false
   check_val '' SWSCALE -lswscale '' libswscale 4.1.100 '' false

   check_header '' AV_CHANNEL_LAYOUT libavutil/channel_layout.h

   HAVE_FFMPEG='yes'
   if [ "$HAVE_AVCODEC" = 'no' ] || [ "$HAVE_SWRESAMPLE" = 'no' ] || [ "$HAVE_AVFORMAT" = 'no' ] || [ "$HAVE_AVUTIL" = 'no' ] || [ "$HAVE_SWSCALE" = 'no' ]; then
      HAVE_FFMPEG='no'
      die : 'Notice: FFmpeg built-in support disabled due to missing or unsuitable packages.'
   fi
else
   HAVE_FFMPEG='no'
fi
check_enabled FFMPEG FFMPEG_CORE 'the built-in FFmpeg core' 'FFmpeg is' false

if [ "$OS" != 'Win32' ]; then
   check_lib '' DYNAMIC "$DYLIB" dlopen
fi

if [ "$HAVE_KMS" != "no" ]; then
   check_val '' GBM -lgbm '' gbm 9.0 '' false
   check_val '' DRM -ldrm libdrm libdrm '' '' false
fi

check_enabled DRM KMS KMS 'DRM is' true
check_enabled GBM KMS KMS 'GBM is' true
check_enabled EGL KMS KMS 'EGL is' true

if [ "$HAVE_EGL" = "yes" ]; then
   if [ "$HAVE_OPENGLES" != "no" ]; then
      if [ "$OPENGLES_LIBS" ] || [ "$OPENGLES_CFLAGS" ]; then
         die : "Notice: Using custom OpenGLES CFLAGS ($OPENGLES_CFLAGS) and LDFLAGS ($OPENGLES_LIBS)."
         add_define MAKEFILE OPENGLES_LIBS "$OPENGLES_LIBS"
         add_define MAKEFILE OPENGLES_CFLAGS "$OPENGLES_CFLAGS"
      else
         check_val '' OPENGLES "-l${VC_PREFIX}GLESv2 $EXTRA_GL_LIBS" '' "${VC_PREFIX}glesv2" '' '' true
      fi
   fi
   check_val '' VG "-l${VC_PREFIX}OpenVG $EXTRA_GL_LIBS" '' "${VC_PREFIX}vg" '' '' false
fi

check_pkgconf DBUS dbus-1 '' '' '' nopkg
check_nopkg '' DBUS -ldbus-1 'dbus-1.0 dbus-1.0/include' \
   '#include <dbus/dbus.h>
int main(void) { return dbus_bus_get(DBUS_BUS_SESSION, NULL) != NULL; }'
check_val '' UDEV "-ludev" '' libudev '' '' false
check_val '' V4L2 -lv4l2 '' libv4l2 '' '' false
# libv4l2.pc can be installed without the kernel headers the sources
# include (FreeBSD: libv4l is a package, linux/videodev2.h is v4l_compat).
if [ "$HAVE_V4L2" = 'yes' ]; then
   check_header '' V4L2 linux/videodev2.h
fi
check_val '' FREETYPE -lfreetype freetype2 freetype2 '' '' false
check_val '' FONTCONFIG -lfontconfig fontconfig fontconfig '' '' false
check_val '' X11 -lX11 '' x11 '' '' false

if [ "$HAVE_X11" != 'no' ]; then
   check_val '' XCB -lxcb '' xcb '' '' false

   # XCB support needs X11/Xlib-xcb.h and libX11-xcb (XGetXCBConnection),
   # which ship separately from libxcb on many distros.
   if [ "$HAVE_XCB" != 'no' ]; then
      check_val '' X11_XCB -lX11-xcb '' x11-xcb '' '' false
      if [ "$HAVE_X11_XCB" = 'no' ]; then
         die : 'Notice: x11-xcb not present. Skipping XCB code paths.'
         HAVE_XCB=no
      fi
   fi

   check_val '' XEXT -lXext '' xext '' '' false
   check_val '' XF86VM -lXxf86vm '' xxf86vm '' '' false
   check_val '' XI2 -lXi '' xi '' '' false
else
   die : 'Notice: X11 not present. Skipping X11 code paths.'
fi

check_enabled X11 XSCRNSAVER XScrnSaver 'X11 is' true
check_enabled DYLIB XSCRNSAVER XScrnSaver 'Dynamic loading is' true
check_enabled X11 XINERAMA Xinerama 'Xinerama is' false
check_enabled X11 XSHM XShm 'XShm is' false
check_enabled X11 XRANDR Xrandr 'Xrandr is' false
check_enabled X11 XVIDEO XVideo 'Xvideo is' false
check_enabled XEXT XVIDEO XVideo 'Xext is' false
check_enabled XF86VM XVIDEO XVideo 'XF86vm is' false

check_val '' XVIDEO -lXv '' xv '' '' false
check_val '' XINERAMA -lXinerama '' xinerama '' '' false
check_lib '' XRANDR -lXrandr
check_header '' XSHM X11/Xlib.h X11/extensions/XShm.h
check_val '' XKBCOMMON -lxkbcommon '' xkbcommon 0.3.2 '' false
check_val '' WAYLAND '-lwayland-egl -lwayland-client' '' wayland-egl 10.1.0 '' false
check_val '' WAYLAND_CURSOR -lwayland-cursor '' wayland-cursor 1.12 '' false
check_pkgconf WAYLAND_PROTOS wayland-protocols 1.43
check_pkgconf WAYLAND_SCANNER wayland-scanner '1.15 1.12' '' '' nopkg

# Without pkg-config the scanner still answers for its own version, and
# the protocol generator falls back to deps/wayland-protocols.
if [ "$PKG_CONF_PATH" = 'none' ] && [ "$TMP_WAYLAND_SCANNER" != 'no' ]; then
   printf %s 'Checking for WAYLAND_SCANNER without pkg-config ... '
   _wayscan="$(exists wayland-scanner || :)"
   _wayscan_ver=''
   [ "$_wayscan" ] && _wayscan_ver="$("$_wayscan" --version 2>&1 |
      sed -n 's/.*wayland-scanner \([0-9][0-9.]*\).*/\1/p' | head -n 1)"
   for _want in 1.15 1.12; do
      if [ "$_wayscan_ver" ] && nopkg_version_ge "$_wayscan_ver" "$_want"; then
         HAVE_WAYLAND_SCANNER='yes'
         WAYLAND_SCANNER_VERSION="$_want"
         break
      fi
   done
   printf %s\\n "$HAVE_WAYLAND_SCANNER${_wayscan_ver:+ ($_wayscan_ver)}"
   if [ "$HAVE_WAYLAND_SCANNER" != 'yes' ] && [ "${USER_WAYLAND_SCANNER:-}" = 'yes' ]; then
      die 1 'Forced to build with WAYLAND_SCANNER, but it cannot be found without pkg-config. Exiting ...'
   fi
fi

if [ "$HAVE_WAYLAND_SCANNER" = yes ] &&
   [ "$HAVE_WAYLAND_CURSOR" = yes ] &&
   [ "$HAVE_WAYLAND" = yes ]; then
      [ "$QB_DRY" ] || ./gfx/common/wayland/generate_wayland_protos.sh \
         -c "$WAYLAND_SCANNER_VERSION" \
         -p "$HAVE_WAYLAND_PROTOS" \
         -s "$SHARE_DIR" ||
         die 1 'Error: Failed generating wayland protocols.'

      check_pkgconf LIBDECOR libdecor-0 '' '' '' nopkg
      check_nopkg '' LIBDECOR -ldecor-0 libdecor-0 \
         '#include <libdecor.h>
int main(void) { return libdecor_new(NULL, NULL) != NULL; }'
else
    [ "${USER_WAYLAND:-}" = 'yes' ] &&
       die 1 'Error: Forced to build with wayland, but its libraries or wayland-scanner were not found. Exiting ...'
    die : 'Notice: wayland libraries not found, disabling wayland support.'
    HAVE_WAYLAND='no'
fi

check_header '' PARPORT linux/parport.h
check_header '' PARPORT linux/ppdev.h

if [ "$OS" != 'Win32' ] && [ "$OS" != 'Linux' ]; then
   check_lib '' STRL "$CLIB" strlcpy
fi

# strcasestr: not probed - compat_strcasestr is used by name on every
# platform, so whether the C library has one is irrelevant.
check_lib '' MMAP "$CLIB" mmap
check_lib '' MEMFD_CREATE "$CLIB" memfd_create

check_enabled CXX VULKAN vulkan 'The C++ compiler is' false
check_enabled CXX OPENGL_CORE 'OpenGL core' 'The C++ compiler is' false
check_enabled THREADS VULKAN vulkan 'Threads are' false

if [ "$HAVE_VULKAN" != "no" ] && [ "$OS" = 'Win32' ]; then
   HAVE_VULKAN=yes
elif [ "$HAVE_VULKAN" != "no" ] && [ "$OS" = 'Darwin' ]; then
   # macOS: Vulkan is provided by MoltenVK and is loaded dynamically at
   # runtime via gfx/common/vulkan_common.c (see vksym.h). Link-time
   # presence of libvulkan is not required, mirroring the Win32 path above
   # and matching what pkg/apple/Metal.xcconfig does for the Xcode build.
   HAVE_VULKAN=yes
else
   check_lib '' VULKAN -lvulkan vkCreateInstance
fi

check_platform Linux VAAPI 'VA-API' true
check_enabled VULKAN VAAPI 'VA-API' 'Vulkan is' false
check_enabled RMP4 VAAPI 'VA-API' 'RMP4 is' false
check_enabled THREADS VAAPI 'VA-API' 'Threads are' false
check_enabled 'DYLIB DYNAMIC' VAAPI 'VA-API' 'Dynamic loading is' false
check_header '' VAAPI va/va.h va/va_dec_hevc.h va/va_drmcommon.h
check_macro VAAPI VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2 va/va_drmcommon.h

# Built by default where it has a runtime to talk to; elsewhere it is
# left out unless asked for, and asking for it is the error below.
case "$OS" in
   Linux|Win32) ;;
   *) [ "$HAVE_OPENXR" = 'yes' ] || HAVE_OPENXR=no ;;
esac
check_platform 'Linux Win32' OPENXR 'OpenXR is' true
if [ "$OS" = 'Win32' ]; then
   check_enabled VULKAN OPENXR OpenXR 'Vulkan is' false
else
   check_enabled 'VULKAN OPENGL OPENGL_CORE' OPENXR OpenXR 'Vulkan and OpenGL are' false
fi
check_enabled THREADS OPENXR OpenXR 'Threads are' false
check_enabled 'DYLIB DYNAMIC' OPENXR OpenXR 'Dynamic loading is' false

if [ "$HAVE_MENU" != 'no' ]; then
   if [ "$HAVE_OPENGL" = 'no' ]      &&
      [ "$HAVE_OPENGL1" = 'no' ]     &&
      [ "$HAVE_OPENGLES" = 'no' ]    &&
      [ "$HAVE_OPENGL_CORE" = 'no' ] &&
      [ "$HAVE_VULKAN" = 'no' ]      &&
      [ "$HAVE_D3D10" = 'no' ]       &&
      [ "$HAVE_D3D11" = 'no' ]       &&
      [ "$HAVE_D3D12" = 'no' ]       &&
      [ "$HAVE_METAL" = 'no' ]; then
      if [ "$OS" = 'Win32' ]; then
         HAVE_SHADERPIPELINE=no
         HAVE_VULKAN=no
      else
         if [ "$HAVE_CACA" != 'yes' ] && [ "$HAVE_SIXEL" != 'yes' ] &&
            [ "$HAVE_SDL" != 'yes' ] && [ "$HAVE_SDL2" != 'yes' ]; then
            add_opt RGUI no
            add_opt PIX16 no
         fi
         add_opt MATERIALUI no
         add_opt OZONE no
         add_opt XMB no
         add_opt STRIPES no
      fi
      die : 'Notice: Hardware rendering context not available.'
   fi
fi

if [ "$HAVE_STEAM" = 'yes' ]; then
   add_opt CORE_INFO_CACHE no
   add_opt ONLINE_UPDATER no
   add_opt UPDATE_CORES no
   die : 'Notice: Steam build enabled, disabling:'
   die : '* Core info cache.'
   die : '* Core updater.'
   die : '* Online updater.'

   # Keep base directory relative to installation on Linux just like it is on Windows
   if [ "$OS" = "Linux" ]; then
      add_define MAKEFILE UNIX_CWD_ENV 1
   fi
fi

if [ "$HAVE_MIST" = 'yes' ]; then
   if [ "$HAVE_STEAM" != 'yes' ]; then
      die 1 'Error: mist builds requires steam to be enabled'
   fi

   if [ ! -d "$MIST_PATH" ]; then
      die 1 'Error: MIST_PATH must be pointing to the location of mist artifacts'
   fi

   add_define MAKEFILE MIST_PATH "$MIST_PATH"
fi

check_enabled 'CXX RSLC' SLANG slang 'The C++ compiler is' false
check_enabled CXX GLSLANG glslang 'The C++ compiler is' false
check_enabled CXX SPIRV_CROSS SPIRV-Cross 'The C++ compiler is' false

# glslang and SPIRV-Cross are the system's, and only when asked for
# (--enable-glslang --enable-spirv_cross): what is found is built in
# next to rslc, what is not is left out with a notice.
if [ "$HAVE_SPIRV_CROSS" != no ]; then
   # The slang stack uses the SPIRV-Cross C API, so only the
   # spirv-cross-c-shared package can satisfy it; the C++ libraries
   # carry no spvc_* symbols.
   HAVE_SPIRV_CROSS=auto
   USER_SPIRV_CROSS=
   check_pkgconf SPIRV_CROSS spirv-cross-c-shared
   if [ "$HAVE_SPIRV_CROSS" = no ]; then
      die : 'Notice: System SPIRV-Cross (spirv-cross-c-shared) not found, disabling SPIRV-Cross support.'
   fi
fi

if [ "$HAVE_GLSLANG" != no ]; then
   HAVE_GLSLANG=auto
   USER_GLSLANG=
   check_header cxx GLSLANG \
      glslang/Public/ShaderLang.h \
      glslang/SPIRV/GlslangToSpv.h

   check_lib cxx GLSLANG_OSDEPENDENT -lOSDependent
   check_lib cxx GLSLANG_OGLCOMPILER -lOGLCompiler
   check_lib cxx GLSLANG_MACHINEINDEPENDENT -lMachineIndependent
   check_lib cxx GLSLANG_GENERICCODEGEN -lGenericCodeGen
   check_lib cxx GLSLANG_HLSL -lHLSL '' '-lglslang -lSPIRV'
   check_lib cxx GLSLANG_SPIRV -lSPIRV
   check_lib cxx GLSLANG_SPIRV_TOOLS_OPT -lSPIRV-Tools-opt
   check_lib cxx GLSLANG_SPIRV_TOOLS -lSPIRV-Tools
   check_lib cxx GLSLANG -lglslang '' "$GLSLANG_SPIRV_LIBS"

   # newer glslang carries HLSL, OSDependent, OGLCompiler,
   # MachineIndependent and SPIRV in libglslang itself: those link
   # when present
   if [ "$HAVE_GLSLANG" = no ] ||
      [ "$HAVE_GLSLANG_SPIRV_TOOLS_OPT" = no ] ||
      [ "$HAVE_GLSLANG_SPIRV_TOOLS" = no ]; then
      die : 'Notice: System glslang libraries not found, disabling glslang support.'
      HAVE_GLSLANG=no
   else
      HAVE_GLSLANG=yes
   fi
fi

# glslang compiles and SPIRV-Cross reflects and prints, so one is no
# use without the other
if [ "$HAVE_GLSLANG" != "$HAVE_SPIRV_CROSS" ]; then
   die : 'Notice: glslang and SPIRV-Cross are built in together, leaving both out; rslc compiles slang.'
   HAVE_GLSLANG=no
   HAVE_SPIRV_CROSS=no
   USER_GLSLANG=
   USER_SPIRV_CROSS=
fi

# The modeline engine is C89 with no libraries of its own, so it is on
# unless turned off; --disable-crtswitchres, the old name, still turns
# it off, and the alias follows the real switch either way.
if [ "$HAVE_CRTSWITCHRES" = no ]; then
   HAVE_MODELINE=no
fi
HAVE_CRTSWITCHRES="$HAVE_MODELINE"

check_enabled SLANG GLSLANG glslang 'slang is' false
check_enabled SLANG SPIRV_CROSS SPIRV-Cross 'slang is' false
check_enabled 'SLANG GLSL' OPENGL_CORE 'OpenGL core' 'slang and GLSL are' false
check_enabled SLANG VULKAN vulkan 'slang is' false
check_enabled SLANG METAL metal 'slang is' false

check_enabled 'GLSLANG RSLC' SLANG slang 'glslang is' false
check_enabled GLSLANG SPIRV_CROSS SPIRV-Cross 'glslang is' false
check_enabled 'GLSLANG RSLC GLSL' OPENGL_CORE 'OpenGL core' 'glslang and GLSL are' false
check_enabled 'GLSLANG RSLC' VULKAN vulkan 'glslang is' false
check_enabled 'GLSLANG RSLC' METAL metal 'glslang is' false

check_enabled 'SPIRV_CROSS RSLC' SLANG slang 'SPIRV-Cross is' false
check_enabled SPIRV_CROSS GLSLANG glslang 'SPIRV-Cross is' false
check_enabled 'SPIRV_CROSS RSLC GLSL' OPENGL_CORE 'OpenGL core' 'SPIRV-Cross and GLSL are' false
check_enabled 'SPIRV_CROSS RSLC' VULKAN vulkan 'SPIRV-Cross is' false
check_enabled 'SPIRV_CROSS RSLC' METAL metal 'SPIRV-Cross is' false

check_platform 'Linux Win32 Darwin' VULKAN_CUSTOM_DRIVER 'Custom Vulkan drivers are' true
check_enabled VULKAN VULKAN_CUSTOM_DRIVER 'custom Vulkan drivers' 'Vulkan is' false
check_enabled DYLIB VULKAN_CUSTOM_DRIVER 'custom Vulkan drivers' 'Dynamic loading is' false

# Direct3D 10 to 12 stay at their default where they can't be built
if [ "$OS" = 'Win32' ]; then
   check_enabled 'OPENGL_CORE METAL VULKAN D3D10 D3D11 D3D12' SLANG slang '' user
else
   check_enabled 'OPENGL_CORE METAL VULKAN' SLANG slang '' user
fi
check_enabled 'OPENGL_CORE METAL VULKAN' GLSLANG glslang '' user
check_enabled 'OPENGL_CORE METAL VULKAN' SPIRV_CROSS SPIRV-Cross '' user

check_macro NEON __ARM_NEON__

add_define MAKEFILE OS "$OS"

if [ "$ARCHITECTURE_NAME" = 'Power Macintosh' ]; then
   HAVE_LANGEXTRA='no'
fi

# glcore needs a GL 3.2 core context, which no PowerPC Mac OS X has
# (Leopard stops at GL 2.1). Without slang it was dropped before GLSL
# could keep it; this keeps it off there, native or cross-built.
case "$ARCHITECTURE_NAME:${CROSS_COMPILE:-}" in
   'Power Macintosh:'*|*:powerpc*-apple-darwin*)
      HAVE_OPENGL_CORE='no'
      # pix16 pushes the binary past the range of PowerPC branches
      HAVE_PIX16='no'
      ;;
esac

if [ "$HAVE_DEBUG" = 'yes' ]; then
   add_define MAKEFILE DEBUG 1
   if [ "$HAVE_OPENGL" = 'yes' ] ||
      [ "$HAVE_OPENGL1" = 'yes' ] ||
      [ "$HAVE_OPENGLES" = 'yes' ] ||
      [ "$HAVE_OPENGLES3" = 'yes' ]; then
      add_define MAKEFILE GL_DEBUG 1
   fi
   if [ "$HAVE_VULKAN" = 'yes' ]; then
      add_define MAKEFILE VULKAN_DEBUG 1
   fi
fi

check_enabled V4L2 VIDEOPROCESSOR 'video processor' 'Video4linux2 is' true

if [ "$HAVE_CXX11" = 'yes' ]; then
   if [ "$OS" = 'Linux' ]; then
      check_enabled 'VIDEOCORE X11' SR2 'CRT modeswitching' 'CRT is' true
   else
      check_platform Win32 SR2 'CRT modeswitching is' true
   fi
fi

check_enabled NETWORKING RETRONFS 'built-in NFS client' 'Networking is' false
if [ "$HAVE_RETRONFS" = 'auto' ]; then HAVE_RETRONFS=yes; fi

# Native recording is optional; Vulkan device admission still requires the
# encode extensions and a separate queue, without changing renderer fallback.
check_platform 'Linux Win32' RECORD_VULKAN 'Vulkan recording is' true
case "$OS" in
   Linux|Win32) ;;
   *) HAVE_RECORD_VULKAN=no ;;
esac
check_enabled VULKAN RECORD_VULKAN 'Vulkan recording' 'Vulkan is' false
check_enabled THREADS RECORD_VULKAN 'Vulkan recording' 'Threads are' false
check_enabled CONFIGFILE RECORD_VULKAN 'Vulkan recording' 'Configuration files are' false
check_enabled RMP4 RECORD_VULKAN 'Vulkan recording' 'RMP4 is' false
check_enabled RSLC RECORD_VULKAN 'Vulkan recording' 'RSLC is' false
if [ "$HAVE_RECORD_VULKAN" = 'auto' ]; then
   HAVE_RECORD_VULKAN=yes
fi

check_enabled NETWORKING RTMP 'RTMP publishing' 'Networking is' false
check_enabled CRYPTO RTMP 'RTMP publishing' 'crypto is' false
if [ "$HAVE_RTMP" = 'auto' ]; then
   HAVE_RTMP=no
   if [ "$OS" = 'Darwin' ] && [ "$HAVE_METAL" = 'yes' ] && \
      [ "$HAVE_AVF" = 'yes' ] && [ "$HAVE_THREADS" = 'yes' ] && \
      [ "$HAVE_CONFIGFILE" = 'yes' ]; then
      HAVE_RTMP=yes
   fi
fi
if [ "$HAVE_RFLV" = 'auto' ]; then
   HAVE_RFLV=no
   [ "$HAVE_RTMP" = 'yes' ] && HAVE_RFLV=yes
fi

# The built-in client is used unless a system libsmb2 was asked for
# (--enable-libsmb, or --enable-smbclient); nothing is bundled any more,
# so libsmb2 asked for and not found is an error.
check_enabled NETWORKING RETROSMB 'built-in SMB client' 'Networking is' false
check_enabled CRYPTO RETROSMB 'built-in SMB client' 'crypto is' false

# RVZ hashing reads the groups with Zstandard
check_enabled CHEEVOS CHEEVOS_RVZ 'RVZ hashing for RetroAchievements' 'cheevos is' false
check_enabled RZSTD CHEEVOS_RVZ 'RVZ hashing for RetroAchievements' 'RZSTD is' false
if [ "$HAVE_RETROSMB" = 'auto' ]; then
   if [ "$HAVE_SMBCLIENT" = 'yes' ] || [ "$HAVE_LIBSMB" = 'yes' ]; then
      HAVE_RETROSMB=no
   else
      HAVE_RETROSMB=yes
   fi
fi
if [ "$HAVE_RETROSMB" = 'yes' ]; then
   HAVE_SMBCLIENT=no
   HAVE_LIBSMB=no
   echo "SMB support enabled (built-in client)"
else
   if [ "$HAVE_LIBSMB" = 'yes' ]; then
      check_enabled NETWORKING LIBSMB libsmb2 'Networking is' false
      HAVE_SMBCLIENT=yes
   fi
   check_pkgconf SMBCLIENT libsmb2 0.0
   check_enabled NETWORKING SMBCLIENT libsmb2 'SMB client support is' false
   if [ "$HAVE_LIBSMB" = 'yes' ] && [ "$HAVE_SMBCLIENT" != 'yes' ]; then
      die 1 'Error: --enable-libsmb requires a system libsmb2, and none was found.'
   fi
   if [ "$HAVE_SMBCLIENT" = 'yes' ]; then
      echo "SMB support enabled (system libsmb2)"
   fi
fi

# The screens' own windows need a desktop window system to make them
# in: X11, Wayland or SDL (not SDL under Cocoa), or Win32's own.
if [ "$HAVE_VIDEO_WINDOWS" != 'no' ] && [ "$OS" != 'Win32' ]; then
   if [ "$OS" = 'Darwin' ] || [ "$OS" = 'Haiku' ]; then
      HAVE_VIDEO_WINDOWS=no
   else
      check_enabled 'X11 WAYLAND SDL2 SDL3' VIDEO_WINDOWS \
         "screens' own windows" 'X11, Wayland and SDL are' false
   fi
fi
