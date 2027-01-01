LOCAL_PATH := $(call my-dir)

include $(CLEAR_VARS)

RARCH_DIR := ../../../..

HAVE_NEON   := 1
HAVE_LOGGER := 0
HAVE_VULKAN := 1
HAVE_CHEEVOS := 1
HAVE_FILE_LOGGER := 1
HAVE_GFX_WIDGETS := 1
HAVE_SAF := 1
# The cleanroom network stack, as on the desktop builds: the crypto,
# the encrypted keychain, the TLS 1.2/1.3 client and the SMB2/3 client
# with Kerberos. All of it needs nothing
# but sockets; the NFSv3/v4 client and its nfs:// backend likewise.
HAVE_CRYPTO   := 1
HAVE_KEYCHAIN := 1
HAVE_CORE_SIGNATURES := 1
# ndk-build HAVE_CORE_LOAD_CHECK=0 to load cores without the check
HAVE_CORE_LOAD_CHECK := 1
# ndk-build HAVE_CORE_SIGNING_TEST_KEY=1 for test builds only
HAVE_CORE_SIGNING_TEST_KEY := 0
HAVE_RETROSSL := 1
HAVE_RETROSMB := 1
HAVE_RETRONFS := 1
# The video modeline engine, as on the desktop builds. Android drives
# no modelines (its display server does not advertise DISPSERV_CTX_
# MODELINE, so the CRT SwitchRes menu stays hidden); this is for the
# EDID reader behind Information > Display Information > EDID.
HAVE_MODELINE := 1
HAVE_OPENXR ?= 0

INCFLAGS    :=
DEFINES     :=

# Match Makefile.common for multilingual menus without installed fonts.
HAVE_STROKE_FALLBACK ?= 1
ifeq ($(HAVE_STROKE_FALLBACK),1)
   DEFINES += -DHAVE_STROKE_FALLBACK
endif

LIBRETRO_COMM_DIR := $(RARCH_DIR)/libretro-common
DEPS_DIR          := $(RARCH_DIR)/deps

RA_ROOT := $(abspath $(LOCAL_PATH)/$(RARCH_DIR))

# Prefer an explicit build argument. Only use CI metadata for this
# checkout: a parent project may also package RetroArch as a subdirectory.
ifeq ($(GIT_VERSION),)
ifneq ($(strip $(CI_PROJECT_DIR)),)
ifeq ($(abspath $(CI_PROJECT_DIR)),$(RA_ROOT))
   GIT_VERSION := $(strip $(CI_COMMIT_SHORT_SHA))
endif
endif
endif

# A worktree has a .git file, a regular checkout has a directory.
# Do not discover an enclosing repository when building a source copy.
ifeq ($(GIT_VERSION),)
ifneq ($(wildcard $(RA_ROOT)/.git),)
   RA_GIT_NULL := $(if $(filter Windows_NT,$(OS)),NUL,/dev/null)
   GIT_VERSION := $(shell git -C "$(RA_ROOT)" rev-parse --short HEAD 2>$(RA_GIT_NULL))
endif
endif

# Source bundles staged by CI carry the revision in a generated header.
ifeq ($(GIT_VERSION),)
ifneq ($(wildcard $(RA_ROOT)/.git_version.h),)
   GIT_VERSION := $(word 3,$(file <$(RA_ROOT)/.git_version.h))
endif
endif

ifneq ($(GIT_VERSION),)
   DEFINES += -DHAVE_GIT_VERSION -DGIT_VERSION=$(GIT_VERSION)
endif

include $(CLEAR_VARS)
ifeq ($(TARGET_ARCH),arm)
   DEFINES += -DANDROID_ARM -marm
   LOCAL_ARM_MODE := arm
endif

ifeq ($(TARGET_ARCH),x86)
   DEFINES += -DANDROID_X86 -DHAVE_SSSE3
endif

ifeq ($(TARGET_ARCH),x86_64)
   DEFINES += -DANDROID_X64
endif

ifeq ($(TARGET_ARCH_ABI),armeabi-v7a)

ifeq ($(HAVE_NEON),1)
	DEFINES += -D__ARM_NEON__ -DHAVE_NEON
endif
DEFINES += -DANDROID_ARM_V7
endif

ifeq ($(TARGET_ARCH_ABI),arm64-v8a)
   DEFINES += -DANDROID_AARCH64
endif

ifeq ($(TARGET_ARCH),mips)
   DEFINES += -DANDROID_MIPS -D__mips__ -D__MIPSEL__
endif

LOCAL_MODULE := retroarch-activity

LOCAL_SRC_FILES  +=	$(RARCH_DIR)/griffin/griffin.c \
							$(RARCH_DIR)/griffin/griffin_cpp.cpp

HAVE_RQR ?= 1
ifeq ($(HAVE_RQR),1)
   DEFINES += -DHAVE_RQR
   LOCAL_SRC_FILES += $(RARCH_DIR)/libretro-common/formats/qr/rqr.c \
                      $(RARCH_DIR)/libretro-common/formats/qr/rqr_scan.c \
                      $(RARCH_DIR)/gfx/gfx_display_qr.c \
                      $(RARCH_DIR)/menu/menu_qr.c
endif


ifeq ($(HAVE_CRYPTO),1)
   DEFINES += -DHAVE_CRYPTO
   ifeq ($(HAVE_KEYCHAIN),1)
      DEFINES += -DHAVE_KEYCHAIN
   endif
   ifeq ($(HAVE_RETROSMB),1)
      DEFINES += -DHAVE_SMBCLIENT -DHAVE_RETROSMB
   endif
   ifeq ($(HAVE_CORE_SIGNATURES),1)
      DEFINES += -DHAVE_CORE_SIGNATURES
      ifeq ($(HAVE_CORE_LOAD_CHECK),1)
         DEFINES += -DHAVE_CORE_LOAD_CHECK
      endif
      ifeq ($(HAVE_CORE_SIGNING_TEST_KEY),1)
         DEFINES += -DHAVE_CORE_SIGNING_TEST_KEY
      endif
   endif
endif

ifeq ($(HAVE_MODELINE),1)
   DEFINES += -DHAVE_MODELINE
endif

ifeq ($(HAVE_LOGGER), 1)
   DEFINES += -DHAVE_LOGGER
endif
LOGGER_LDLIBS := -llog

ifeq ($(GLES),3)
   GLES_LIB := -lGLESv3
   DEFINES += -DHAVE_OPENGLES3
   # Every OpenXR headset's driver supports OpenGL ES 3.2
   ifeq ($(HAVE_OPENXR),1)
      DEFINES += -DHAVE_OPENGLES3_1 -DHAVE_OPENGLES3_2
   endif
else
   GLES_LIB := -lGLESv2
   DEFINES += -DHAVE_OPENGLES2
endif

DEFINES += -DRARCH_MOBILE \
	   -DHAVE_GRIFFIN \
	   -DHAVE_RVORBIS \
	   -DHAVE_ROPUS \
	   -DHAVE_RAAC \
	   -DHAVE_RMP4 \
	   -DHAVE_RWEBM \
	   -DHAVE_RVP9 \
	   -DHAVE_RAV1 \
	   -DHAVE_LANGEXTRA \
	   -DANDROID \
	   -DHAVE_DYNAMIC \
	   -DHAVE_OPENGL \
	   -DHAVE_OPENGLES \
	   -DGLSL_DEBUG \
	   -DHAVE_DYLIB \
	   -DHAVE_EGL \
	   -DHAVE_GLSL \
	   -DHAVE_MENU \
	   -DHAVE_CONFIGFILE \
	   -DHAVE_PATCH \
	   -DHAVE_DSP_FILTER \
	   -DHAVE_VIDEO_FILTER \
	   -DHAVE_VIDEO_WINDOWS \
	   -DHAVE_SCREENSHOTS \
	   -DHAVE_REWIND \
	   -DHAVE_CHEATS \
	   -DHAVE_BSV_MOVIE \
	   -DHAVE_RZSTD \
	   -DZSTD_DISABLE_ASM \
	   -DHAVE_CHEEVOS_RVZ \
	   -DHAVE_RPNG \
	   -DHAVE_RWEBP \
	   -DHAVE_RDDS \
	   -DHAVE_RJPEG \
	   -DHAVE_RBMP \
	   -DHAVE_RTGA \
	   -DHAVE_RGIF \
	   -DINLINE=inline \
	   -DHAVE_THREADS \
	   -DHAVE_THREAD_STORAGE \
	   -D__LIBRETRO__ \
	   -DHAVE_RSOUND \
	   -DHAVE_NETWORKGAMEPAD \
	   -DHAVE_NETWORKING \
	   -DHAVE_NETWORK_CMD \
	   -DHAVE_COMMAND \
	   -DHAVE_CLOUDSYNC \
	   -DHAVE_IFINFO \
	   -DHAVE_NETPLAYDISCOVERY \
	   -DRARCH_INTERNAL \
	   -DHAVE_FILTERS_BUILTIN \
	   -DHAVE_RGUI \
	   -DHAVE_PIX16 \
	   -DHAVE_MATERIALUI \
	   -DHAVE_XMB \
	   -DHAVE_OZONE \
	   -DHAVE_SHADERPIPELINE \
	   -DHAVE_LIBRETRODB \
	   -DHAVE_STB_FONT \
	   -DHAVE_ONLINE_UPDATER \
	   -DHAVE_UPDATE_ASSETS \
	   -DHAVE_UPDATE_CORES \
	   -DHAVE_UPDATE_CORE_INFO \
	   -DHAVE_CC_RESAMPLER \
	   -DHAVE_KEYMAPPER \
	   -DHAVE_NETWORKGAMEPAD \
	   -DHAVE_RFLAC \
	   -DHAVE_RMP3 \
	   -DHAVE_CHD \
	   -DHAVE_RCHD \
	   -DWANT_SUBCODE \
	   -DWANT_RAW_DATA_SECTOR \
	   -DHAVE_RUNAHEAD \
	   -DHAVE_AUDIOMIXER \
	   -DHAVE_RWAV \
	   -DHAVE_ACCESSIBILITY \
	   -DHAVE_TRANSLATE \
	   -DWANT_IFADDRS \
	   -DHAVE_XDELTA \
	   -DHAVE_CORE_INFO_CACHE \
	   -DHAVE_SSL

ifneq ($(META_QUEST_BUILD),1)
   DEFINES += -DHAVE_OVERLAY
endif

DEFINES += -DHAVE_LINK

ifeq ($(HAVE_RETROSSL),1)
   DEFINES += -DHAVE_RETROSSL
endif

ifeq ($(HAVE_GFX_WIDGETS),1)
DEFINES += -DHAVE_GFX_WIDGETS
endif

ifeq ($(HAVE_VULKAN),1)
# slang shaders (Vulkan, GLES 3) are compiled by rslc
DEFINES += -DHAVE_VULKAN_GRIFFIN_SEPARATE \
	   -DHAVE_VULKAN \
	   -DHAVE_SLANG \
	   -DHAVE_RSLC \
	   -D__STDC_LIMIT_MACROS
endif

DEFINES += -DHAVE_7ZIP \
	   \
	   -DHAVE_SL \
	   -DHAVE_AAUDIO -DHAVE_MICROPHONE \
	   -DHAVE_RAC3

ifeq ($(HAVE_CHEEVOS),1)
DEFINES += -DHAVE_CHEEVOS \
	   -DRC_DISABLE_LUA
endif

ifeq ($(HAVE_SAF),1)
   DEFINES += -DHAVE_SAF
endif

ifeq ($(HAVE_RETRONFS),1)
   DEFINES += -DHAVE_NFSCLIENT -DHAVE_RETRONFS
endif

ifeq ($(HAVE_OPENXR),1)
DEFINES += -DHAVE_OPENXR -DXR_USE_PLATFORM_ANDROID
endif

# Custom Vulkan driver packages: sideloaded arm64 builds only.
# Play builds pass PLAY_STORE_BUILD=1, Quest passes HAVE_OPENXR=1.
HAVE_VULKAN_CUSTOM_DRIVER := 0
ifeq ($(TARGET_ARCH_ABI),arm64-v8a)
   ifeq ($(HAVE_VULKAN),1)
      ifneq ($(PLAY_STORE_BUILD),1)
         ifneq ($(HAVE_OPENXR),1)
            HAVE_VULKAN_CUSTOM_DRIVER := 1
         endif
      endif
   endif
endif

ifeq ($(HAVE_VULKAN_CUSTOM_DRIVER),1)
DEFINES += -DHAVE_VULKAN_CUSTOM_DRIVER
endif

# Play Store builds take their cores through Play; Quest passes
# PLAY_STORE_BUILD=1 too but uses the buildbot. Mirrors
# play_feature_delivery_enabled().
ifeq ($(PLAY_STORE_BUILD),1)
   ifneq ($(META_QUEST_BUILD),1)
      DEFINES += -DANDROID_PLAY_DELIVERY
   endif
endif

LOCAL_CFLAGS   += -Wall -std=gnu99 -pthread -Wno-unused-function -fno-stack-protector -funroll-loops $(DEFINES)
LOCAL_CPPFLAGS := -fexceptions -fpermissive -std=gnu++11 -fno-rtti -Wno-reorder $(DEFINES)

# Let ndk-build set the optimization flags but remove -O3 like in cf3c3
LOCAL_CFLAGS := $(subst -O3,-O2,$(LOCAL_CFLAGS))

LOCAL_LDLIBS	 := -landroid -lEGL $(GLES_LIB) $(LOGGER_LDLIBS) -ldl
ifeq ($(HAVE_RQR),1)
   LOCAL_LDLIBS += -ljnigraphics
endif
LOCAL_C_INCLUDES := \
		    $(LOCAL_PATH)/$(RARCH_DIR)/libretro-common/include \
		    $(LOCAL_PATH)/$(RARCH_DIR)/deps \
		    $(LOCAL_PATH)/$(RARCH_DIR)/deps/stb

INCLUDE_DIRS     := \
		    -I$(LOCAL_PATH)/$(DEPS_DIR)/stb/ \
		    -I$(LOCAL_PATH)/$(DEPS_DIR)/7zip/

ifeq ($(HAVE_OPENXR),1)
OPENXR_DIR := $(RARCH_DIR)/deps/openxr
LOCAL_C_INCLUDES += $(LOCAL_PATH)/$(OPENXR_DIR)/include
endif

ifeq ($(HAVE_CHEEVOS),1)
INCLUDE_DIRS += -I$(LOCAL_PATH)/$(DEPS_DIR)/rcheevos/include
endif


LOCAL_CFLAGS     += $(INCLUDE_DIRS)
LOCAL_CPPFLAGS   += $(INCLUDE_DIRS)
LOCAL_CXXFLAGS   += $(INCLUDE_DIRS)

ifeq ($(HAVE_VULKAN),1)
LOCAL_CFLAGS += -DHAVE_RECORD_MEDIACODEC
LOCAL_CPPFLAGS += -DHAVE_RECORD_MEDIACODEC
INCFLAGS         += $(LOCAL_PATH)/$(RARCH_DIR)/gfx/include

LOCAL_C_INCLUDES += $(INCFLAGS)

LOCAL_CFLAGS    += -Wno-sign-compare -Wno-unused-variable -Wno-parentheses
LOCAL_SRC_FILES += $(RARCH_DIR)/griffin/griffin_rslc.c \
                   $(RARCH_DIR)/gfx/drivers/vulkan.c
endif

LOCAL_LDLIBS += -lOpenSLES

ifneq ($(SANITIZER),)
   LOCAL_CFLAGS   += -g -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
   LOCAL_CPPFLAGS += -g -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
   LOCAL_LDFLAGS  += -fsanitize=$(SANITIZER)
else ifeq ($(APP_OPTIM),release)
   # Full debug info for Griffin can exhaust runner memory. Keep source
   # locations for release crash reports without tracking local variables.
   ifneq ($(findstring clang,$(TARGET_CC)),)
      LOCAL_CONLYFLAGS += -gline-tables-only
   endif
endif

ifeq ($(TARGET_ARCH_ABI),arm64-v8a)
   LOCAL_LDFLAGS += -Wl,-z,max-page-size=16384,-z,common-page-size=16384
endif

ifeq ($(TARGET_ARCH_ABI),x86_64)
   LOCAL_LDFLAGS += -Wl,-z,max-page-size=16384,-z,common-page-size=16384
endif

include $(BUILD_SHARED_LIBRARY)

ifeq ($(HAVE_VULKAN_CUSTOM_DRIVER),1)
# Loaded into a private linker namespace in front of a copy of the system
# Vulkan loader, which opens its HAL through it.
include $(CLEAR_VARS)
LOCAL_MODULE    := vulkan_driver_hook
LOCAL_CFLAGS    := -DVULKAN_CUSTOM_DRIVER_HOOK -fvisibility=hidden -Wall
LOCAL_SRC_FILES := $(RARCH_DIR)/gfx/common/vulkan_custom_driver_linker.c
LOCAL_LDFLAGS   := -Wl,-z,global \
                   -Wl,-z,max-page-size=16384,-z,common-page-size=16384
LOCAL_LDLIBS    := -ldl -llog
include $(BUILD_SHARED_LIBRARY)
endif
