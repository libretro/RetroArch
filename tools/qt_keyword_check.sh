#!/bin/sh
# Parse the companion's shared C headers with Qt keywords enabled, without Qt.
"${CXX:-g++}" -x c++ -std=c++11 -fsyntax-only - \
   -I. -Ilibretro-common/include -Ideps -Ideps/rcheevos/include -Iinput/include \
   -DRARCH_INTERNAL -DHAVE_AUDIOMIXER -DHAVE_THREADS -DHAVE_CONFIGFILE \
   -DHAVE_MENU -DHAVE_RGUI -Dslots= -Dsignals=public -Demit= <<'EOF'
extern "C" {
#include <retro_common_api.h>
#include <queues/task_queue.h>
#include "setting_list.h"
#include "menu/menu_setting.h"
#include "menu/menu_cbs.h"
#include "gfx/video_shader_parse.h"
#include "configuration.h"
#include "ui/ui_companion_driver.h"
#include "ui/companion/companion_core.h"
#include "ui/companion/companion_thumbs.h"
#include "retroarch.h"
#include <formats/image.h>
}
EOF
