/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef __INPUT_DRIVER__H
#define __INPUT_DRIVER__H

#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <stddef.h>
#include <sys/types.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_atomic.h>
#include <retro_inline.h>
#include <libretro.h>
#include <retro_miscellaneous.h>
#include <streams/interface_stream.h>
#include "../tasks/task_notify.h"
#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif /* HAVE_CONFIG_H */

#include "input_defines.h"
#include "../gfx/video_defines.h"
#include "input_types.h"
#include "input_sensor_snap.h"
#ifdef HAVE_OVERLAY
#include "input_overlay.h"
#endif
#include "input_osk.h"

#include "../msg_hash.h"
#ifdef HAVE_HID
#include "include/hid_types.h"
#include "include/hid_driver.h"
#endif
#include "include/gamepad.h"
#include "../configuration.h"
#include "../performance_counters.h"

#ifdef HAVE_COMMAND
#include "../command.h"
#endif

#ifdef HAVE_BSV_MOVIE
#include "bsv/uint32s_index.h"
#endif

#if defined(ANDROID)
#define DEFAULT_MAX_PADS 8
#define ANDROID_KEYBOARD_PORT DEFAULT_MAX_PADS
#elif defined(_3DS)
#define DEFAULT_MAX_PADS 1
#elif defined(SWITCH) || defined(HAVE_LIBNX)
#define DEFAULT_MAX_PADS 8
#elif defined(WIIU)
#ifdef WIIU_HID
#define DEFAULT_MAX_PADS 16
#else
#define DEFAULT_MAX_PADS 5
#endif /* WIIU_HID */
#elif defined(DJGPP)
#define DEFAULT_MAX_PADS 1
#define DOS_KEYBOARD_PORT DEFAULT_MAX_PADS
#elif defined(XENON)
#define DEFAULT_MAX_PADS 4
#elif defined(VITA) || defined(SN_TARGET_PSP2) || defined(ORBIS)
#define DEFAULT_MAX_PADS 4
#elif defined(PSP)
#define DEFAULT_MAX_PADS 1
#elif defined(PS2)
#define DEFAULT_MAX_PADS 8
#elif defined(GEKKO) || defined(HW_RVL)
#define DEFAULT_MAX_PADS 4
#elif defined(HAVE_ODROIDGO2)
#define DEFAULT_MAX_PADS 8
#elif (defined(BSD) && !defined(__MACH__))
#define DEFAULT_MAX_PADS 8
#elif defined(__QNX__)
#define DEFAULT_MAX_PADS 8
#elif defined(__PS3__)
#define DEFAULT_MAX_PADS 7
#elif defined(_XBOX)
#define DEFAULT_MAX_PADS 4
#elif defined(HAVE_XINPUT) && !defined(HAVE_DINPUT)
#define DEFAULT_MAX_PADS 4
#elif defined(DINGUX)
#define DEFAULT_MAX_PADS 2
#elif defined(__EMSCRIPTEN__)
#define DEFAULT_MAX_PADS 4
#else
#define DEFAULT_MAX_PADS 16
#endif /* defined(ANDROID) */

#define MAPPER_GET_KEY(state, key) (((state)->keys[(key) / 32] >> ((key) % 32)) & 1)
#define MAPPER_SET_KEY(state, key) (state)->keys[(key) / 32] |= 1 << ((key) % 32)
#define MAPPER_UNSET_KEY(state, key) (state)->keys[(key) / 32] &= ~(1 << ((key) % 32))

/*
  INVALID: should never arise.
  REGULAR: just key and button inputs, nothing else
  CHECKPOINT: an 8-byte size and serialized raw state follow the actions.
  CHECKPOINT2: a state follows the actions, but it is encoded and/or
               compressed in some way. The next two bytes are the compression
               type and the encoding type, followed by the 4-byte uncompressed,
               unencoded size; the 4-byte uncompressed, encoded size; the 4-byte
               compressed, encoeded, size; and the compressed, encoded data.
               If either the encoding or the compression codec are not supported,
               the checkpoint will be skipped.
 */
#define REPLAY_TOKEN_INVALID          '\0'
#define REPLAY_TOKEN_REGULAR_FRAME     'f'
#define REPLAY_TOKEN_CHECKPOINT_FRAME  'c'
#define REPLAY_TOKEN_CHECKPOINT2_FRAME 'C'

/* Which compression codec to use. */
#define REPLAY_CHECKPOINT2_COMPRESSION_NONE 0
#define REPLAY_CHECKPOINT2_COMPRESSION_ZLIB 1
#define REPLAY_CHECKPOINT2_COMPRESSION_ZSTD 2

/* Which encoding to use.
   RAW: Just raw checkpoint data, possibly compressed.
   STATESTREAM: Incremental, block-deduplicated encoding per
             https://github.com/sumitshetye2/v86_savestreams
*/
#define REPLAY_CHECKPOINT2_ENCODING_RAW 0
#define REPLAY_CHECKPOINT2_ENCODING_STATESTREAM 1

RETRO_BEGIN_DECLS

enum rarch_movie_type
{
   RARCH_MOVIE_PLAYBACK = 0,
   RARCH_MOVIE_RECORD
};

enum input_driver_state_flags
{
   INP_FLAG_NONBLOCKING              = (1 << 0),
   INP_FLAG_KB_LINEFEED_ENABLE       = (1 << 1),
   INP_FLAG_KB_MAPPING_BLOCKED       = (1 << 2),
   INP_FLAG_BLOCK_HOTKEY             = (1 << 3),
   INP_FLAG_BLOCK_LIBRETRO_INPUT     = (1 << 4),
   INP_FLAG_BLOCK_POINTER_INPUT      = (1 << 5),
   INP_FLAG_GRAB_MOUSE_STATE         = (1 << 6),
   INP_FLAG_REMAPPING_CACHE_ACTIVE   = (1 << 7),
   INP_FLAG_DEFERRED_WAIT_KEYS       = (1 << 8),
   INP_FLAG_WAIT_INPUT_RELEASE       = (1 << 9),
   INP_FLAG_MENU_PRESS_PENDING       = (1 << 10),
   INP_FLAG_MENU_PRESS_CANCEL        = (1 << 11),
   /* A system-provided keyboard panel is on screen and owns text
    * entry. Set and cleared by whichever input driver put it there,
    * once per poll; read through input_osk_native_active(). */
   INP_FLAG_NATIVE_KB_SHOWN          = (1 << 12),
   /* This device has a native keyboard panel the frontend could use
    * in place of the built-in OSK. Published the same way; read
    * through input_osk_native_available(). */
   INP_FLAG_NATIVE_KB_AVAIL          = (1 << 13),
   /* Background controller input is off and the window is not
    * focused: the joypad read paths see an idle controller. Set once
    * per poll; read through input_driver_joypad_for_read(). */
   INP_FLAG_JOYPAD_UNFOCUSED         = (1 << 14),
   /* led_driver is "overlay": the overlay shows the LEDs'
    * state (overlay_leds_lit). */
   INP_FLAG_OVERLAY_LEDS             = (1 << 15)
};

#ifdef HAVE_BSV_MOVIE
enum bsv_flags
{
   BSV_FLAG_MOVIE_START_RECORDING    = (1 << 0),
   BSV_FLAG_MOVIE_START_PLAYBACK     = (1 << 1),
   BSV_FLAG_MOVIE_PLAYBACK           = (1 << 2),
   BSV_FLAG_MOVIE_RECORDING          = (1 << 3),
   BSV_FLAG_MOVIE_END                = (1 << 4),
   BSV_FLAG_MOVIE_EOF_EXIT           = (1 << 5),
   BSV_FLAG_MOVIE_FORCE_CHECKPOINT   = (1 << 6),
   BSV_FLAG_MOVIE_PREV_CHECKPOINT    = (1 << 7),
   BSV_FLAG_MOVIE_NEXT_CHECKPOINT    = (1 << 8),
   BSV_FLAG_MOVIE_SEEK_TO_FRAME      = (1 << 9),
   BSV_FLAG_MOVIE_SEEKING            = (1 << 10)
};

struct bsv_state
{
   uint16_t flags;
   /* Movie playback/recording support. */
   char movie_auto_path[PATH_MAX_LENGTH];
   /* Immediate playback/recording. */
   char movie_start_path[PATH_MAX_LENGTH];
   /* Target frame/position to seek to next iteration. */
   int64_t seek_target_frame, seek_target_pos;
};

/* These data are always little-endian. */
struct bsv_key_data
{
   uint8_t down;
   uint8_t _padding;
   uint16_t mod;
   uint32_t code;
   uint32_t character;
};
typedef struct bsv_key_data bsv_key_data_t;

struct bsv_input_data
{
   uint8_t port;
   uint8_t device;
   uint8_t idx;
   uint8_t _padding;
   /* little-endian numbers */
   uint16_t id;
   int16_t value;
};
typedef struct bsv_input_data bsv_input_data_t;

#define BSV_MOVIE_MAX_INPUT_EVENTS 512

enum bsv_netplay_flags
{
   BSV_NETPLAY_FLAG_ACTIVE    = (1 << 0),
   BSV_NETPLAY_FLAG_ARMED     = (1 << 1),
   BSV_NETPLAY_FLAG_COMMITTED = (1 << 2)
};

#define BSV_MOVIE_IS_NETPLAY(m) (((m)->netplay_flags & BSV_NETPLAY_FLAG_ACTIVE) != 0)

struct bsv_movie
{
   intfstream_t *file;
   int64_t identifier;
   uint32_t version;
   size_t min_file_pos;

   /* A ring buffer keeping track of positions
    * in the file for each frame. */
   size_t *frame_pos;
   size_t frame_mask;
   uint64_t frame_counter;

   /* Staging variables for events */
   uint8_t key_event_count;
   uint16_t input_event_count;
   bsv_key_data_t key_events[128];
   bsv_input_data_t input_events[BSV_MOVIE_MAX_INPUT_EVENTS];

   /* Rewind state */
   bool playback;
   bool first_rewind;
   bool did_rewind;
   bool checkpoint_ready;

   /* Netplay stages frames until their inputs have been confirmed. */
   const char *netplay_error;
   size_t netplay_next_ptr;
   uint32_t netplay_start_frame;
   uint32_t netplay_next_frame;
   uint8_t netplay_flags; /* enum bsv_netplay_flags */

#ifdef HAVE_STATESTREAM
   /* Block index and superblock index for incremental checkpoints */
   uint32s_index_t *superblocks;
   uint32s_index_t *blocks;
   uint32_t *superblock_seq;
   size_t superblock_seq_len;
   /* The checkpoint encoder's [0] and decoder's [1] streams, kept for
    * the movie's life and pointed at each checkpoint's buffer */
   intfstream_t *mem_stream[2];
   /* What the encoder and decoder have done over the movie's life,
    * logged once when it is freed */
   uint64_t enc_bytes_in, enc_bytes_out;
   uint32_t enc_checkpoints, enc_blocks, enc_reused_blocks;
   uint32_t enc_skipped_blocks, enc_memcmps, enc_hashes;
   uint32_t enc_superblocks, enc_reused_superblocks, dec_checkpoints;
   uint8_t commit_interval, commit_threshold;
#endif

   uint8_t checkpoint_compression, checkpoint_encoding;

   /* The two newest checkpoint states: each buffer's capacity and the
    * size of the state it holds */
   uint8_t *last_save, *cur_save;
   size_t last_save_cap, cur_save_cap;
   size_t last_save_size, cur_save_size;
   /* How far the file is known to reach while recording; UINT64_MAX
    * when it is not known, after a write from somewhere else */
   uint64_t write_end;
   /* Where the stream lends the raw state of the checkpoint that is
    * ready, while ckpt_lent: the core takes it from there */
   int64_t ckpt_lent_pos;
   size_t ckpt_lent_size;

   /* A checkpoint's encoding [0] and compression [1] buffers, and the
    * statestream encoder's superblock list and padded tail block [2],
    * kept from one checkpoint to the next: see bsv_movie_scratch() */
   uint8_t *ckpt_scratch[3];
   size_t ckpt_scratch_cap[3];

   /* superblock_seq describes the state held in cur_save (playback
    * decodes into it) or in last_save (recording compares against
    * it): unchanged superblocks are then reused without copying,
    * rescanning or comparing their blocks. */
   bool cur_save_valid;
   bool last_save_valid;
   bool ckpt_lent;
   /* A recording's file did not take all it was given: a full disk */
   bool write_failed;
};

typedef struct bsv_movie bsv_movie_t;

enum replay_checkpoint_behavior_ {
   REPLAY_CPBEHAVIOR_SKIP,
   REPLAY_CPBEHAVIOR_UPDATE,
   REPLAY_CPBEHAVIOR_DESERIALIZE
};

typedef enum replay_checkpoint_behavior_ replay_checkpoint_behavior;

#endif

/**
 * line_complete callback (when carriage return is pressed)
 *
 * @param userdata User data which will be passed to subsequent callbacks.
 * @param line      the line of input, which can be NULL.
 **/
#ifndef INPUT_KEYBOARD_LINE_COMPLETE_T_DEFINED
#define INPUT_KEYBOARD_LINE_COMPLETE_T_DEFINED
typedef void (*input_keyboard_line_complete_t)(void *userdata,
      const char *line);
#endif

struct input_keyboard_line
{
   char *buffer;
   void *userdata;
   /** Line complete callback.
    * Calls back after return is
    * pressed with the completed line.
    * Line can be NULL.
    **/
   input_keyboard_line_complete_t cb;
   size_t ptr;
   size_t size;
   size_t capacity;  /* Allocated size of buffer (excluding NUL) */
   bool enabled;
   bool select_all;
   bool fixed;       /* a native keyboard owns the buffer: it cannot move */
   bool rtl;         /* holds Hebrew or Arabic */
};

/* The buffer a native (Android, iOS) keyboard puts under the line */
#define INPUT_NATIVE_KEYBOARD_BUFFER_SIZE 512

struct rarch_joypad_info
{
   const struct retro_keybind *auto_binds;
   float axis_threshold;
   uint16_t joy_idx;
};

typedef struct
{
   unsigned name_index;
   /* the controller's own identity and its tag (input_pad_tag.h), 0
    * and "" for none */
   uint32_t ident;
   uint16_t vid;
   uint16_t pid;
   char tag[7];
   /* What follows its name where another connected controller shows
    * the same one (input_config_get_device_tag()), "" for a name of
    * its own: kept by input_config_retag_devices() as they connect,
    * go and change, so a row that shows it only copies it. */
   char shown_tag[16];
   char joypad_driver[32];
   char name[128];
   char display_name[128];
   char phys[NAME_MAX_LENGTH];
   char config_name[NAME_MAX_LENGTH]; /* Base name of the RetroArch config file */
   /* The controller's own deadzones, from its profile, in hundredths
    * plus one: 0 is none of its own - the global setting goes - so
    * that a cleared entry has none. [0] the sticks', [1] the analog
    * buttons'. */
   uint8_t deadzone[2];
   bool autoconfigured;
} input_device_info_t;

#include "remote_retropad.h"

#if defined(HAVE_MENU) && defined(HAVE_NETWORKING) && defined(HAVE_NETWORKGAMEPAD)
#define HAVE_REMOTE_RETROPAD
#if defined(HAVE_GFX_WIDGETS) && defined(HAVE_OVERLAY)
uint8_t input_remote_pad_bar(void);
#endif
bool input_remote_pad_start(const char *target);
bool input_remote_pad_find(void);
void input_remote_pad_reconnect(void);
const char *input_remote_pad_found_name(unsigned index);
void input_remote_pad_find_close(void);
void input_remote_pad_find_poll(retro_time_t now, bool idle);
const char *input_remote_pad_found(unsigned index, unsigned *player);
bool input_remote_pad_toggle_player(unsigned user);
bool input_remote_pad_active(void);
void input_remote_pad_frame(void);
enum input_switch_preview_button
{
   INPUT_SWITCH_HOME    = 1,
   INPUT_SWITCH_CAPTURE = 2,
   INPUT_SWITCH_CHAT    = 4
};
unsigned input_switch_preview(unsigned pad);
/* Low four bits are clicked touch quadrants, left to right, top to bottom. */
#define INPUT_PREVIEW_PS 0x10u
uint16_t input_pad_preview(unsigned port, int16_t axes[4], uint16_t triggers[2], unsigned *ps_buttons);
void input_remote_pad_stop(bool restore);
#else
#define input_remote_pad_active() false
#endif

typedef struct
{
   char display_name[NAME_MAX_LENGTH];
   /* For the menu's Input Information, where the driver says: which
    * device on the desk this mouse is part of ("" if not known), its
    * USB ids (both 0 if not known), and whether it is one to leave
    * out - an index with no mouse behind it. */
   char device[64];
   uint16_t vid;
   uint16_t pid;
   bool hidden;
} input_mouse_info_t;

/* A keyboard the input driver can tell from the others: its name, for
 * the menu. In the order the driver lists them. */
typedef struct
{
   char display_name[NAME_MAX_LENGTH];
   uint16_t vid; /* 0 with pid 0: not known */
   uint16_t pid;
} input_keyboard_info_t;

typedef struct
{
   int8_t source; /* RETRO_SENSOR_* ID to read from (0-5), -1 = unmapped */
   int8_t sign;   /* +1 or -1 */
} input_sensor_axis_t;

typedef struct
{
   /* indexed by RETRO_SENSOR_ACCELEROMETER_X..RETRO_SENSOR_GYROSCOPE_Z */
   input_sensor_axis_t axes[6];
} input_sensor_map_t;

typedef struct input_remote input_remote_t;

typedef struct input_remote_state
{
   /* This is a bitmask of (1 << key_bind_id). */
   uint64_t buttons[MAX_USERS];
   /* Left X, Left Y, Right X, Right Y */
   int16_t analog[4][MAX_USERS];
} input_remote_state_t;

/**
 * Organizes the functions and data structures of each driver that are accessed
 * by other parts of the input code. The input_driver structs are the "interface"
 * between RetroArch and the input driver.
 *
 * Every driver must establish an input_driver struct with pointers to its own
 * implementations of these functions, and each of those input_driver structs is
 * declared below.
 */
struct input_driver
{
   /**
    * Initializes input driver.
    *
    * @param joypad_driver  Name of the joypad driver associated with the
    *                       input driver
    */
   void *(*init)(const char *joypad_driver);

  /**
    * Called once every frame to poll input. This function pointer can be set
    * to NULL if not supported by the input driver, for example if a joypad
    * driver is responsible for polling on a particular driver/platform.
    *
    * @param data  the input state struct
    */
   void (*poll)(void *data);

   /**
    * Queries state for a specified control on a specified input port. This
    * function pointer can be set to NULL if not supported by the input driver,
    * for example if a joypad driver is responsible for querying state for a
    * particular driver/platform.
    *
    * @param joypad_data      Input state struct, defined by the input driver
    * @param joypad_info      Info struct for the controller to be queried,
    *                         with hardware device ID and autoconfig mapping.
    * @param retro_keybinds   Structure for control mappings for all libretro
    *                         input device abstractions
    * @param port             Which RetroArch port is being polled
    * @param device           Which libretro abstraction is being polled
    *                         (RETRO_DEVICE_ID_RETROPAD, RETRO_DEVICE_ID_MOUSE)
    * @param index            For controls with more than one axis or multiple
    *                         simultaneous inputs, such as an analog joystick
    *                         or touchpad.
    * @param id               Which control is being polled
    *                         (eg RETRO_DEVICE_ID_JOYPAD_START)
    *
    * @return 1 for pressed digital control, 0 for non-pressed digital control.
    *          Values in the range of a signed 16-bit integer,[-0x8000, 0x7fff]
    */
   int16_t (*input_state)(void *data,
         const input_device_driver_t *joypad_data,
         rarch_joypad_info_t *joypad_info,
         const retro_keybind_set *retro_keybinds,
         unsigned port, unsigned device, unsigned index, unsigned id);

   /**
    * Frees the input struct.
    *
    * @param data The input state struct.
    */
   void (*free)(void *data);

   /**
    * Sets the state related for sensors, such as polling rate or to deactivate
    * the sensor entirely, etc. This function pointer may be set to NULL if
    * setting sensor values is not supported.
    *
    * @param data
    * The input state struct
    * @param port
    * The port of the device
    * @param effect
    * Sensor action
    * @param rate
    * Sensor rate update
    *
    * @return true if the operation is successful.
   **/
   bool (*set_sensor_state)(void *data, unsigned port,
         enum retro_sensor_action action, unsigned rate);

   /**
    * Retrieves the sensor state associated with the provided port and ID. This
    * function pointer may be set to NULL if retrieving sensor state is not
    * supported.
    *
    * @param data
    * The input state struct
    * @param port
    * The port of the device
    * @param id
    * Sensor ID
    *
    * @return The current state associated with the port and ID as a float
    **/
   float (*get_sensor_input)(void *data, unsigned port, unsigned id);

   /**
    * The means for an input driver to indicate to RetroArch which libretro
    * input abstractions the driver supports.
    *
    * @param data  The input state struct.
    *
    * @return A unit64_t composed via bitwise operators.
    */
   uint64_t (*get_capabilities)(void *data);

   /**
    * The human-readable name of the input driver.
    */
   const char *ident;

   /**
    * Grab or ungrab the mouse according to the value of `state`. This function
    * pointer can be set to NULL if the driver does not support grabbing the
    * mouse.
    *
    * @param data   The input state struct
    * @param state  True to grab the mouse, false to ungrab
    */
   void (*grab_mouse)(void *data, bool state);

   /**
    * Check to see if the input driver has claimed stdin, and therefore it is
    * not available for other input. This function pointercan be set to NULL if
    * the driver does not support claiming stdin.
    *
    * @param data  The input state struct
    *
    * @return True if the input driver has claimed stdin.
    */
   bool (*grab_stdin)(void *data);

   /**
    * Haptic feedback for touchscreen key presses. This function pointer can be
    * set to NULL if haptic feedback / vibration is not supported.
    */
   void (*keypress_vibrate)(void);

   /**
    * Whether the driver, as it is running now, can be left running while
    * the video driver is restarted: nothing it holds belongs to the video
    * driver, its window or its thread, and it needs no restart to notice
    * anything a restart used to make it notice. The joypad driver in use
    * is kept or restarted with it, and answers for itself
    * (rarch_joypad_driver::survives_video). NULL, which every driver
    * that does not name it has, means no: the driver is freed with the
    * video driver and started again, as it always was. See
    * input_driver_keep_for_video_restart().
    *
    * @param data  The input state struct
    *
    * @return True if the driver can stay.
    */
   bool (*survives_video)(void *data);

   /**
    * Which of some keys are down on a port's keyboard.
    *
    * A driver that has this no longer works out the controls bound to
    * keys itself: the frontend keeps the keys a port's binds name,
    * compiled when the binds change, asks for them all at once, once a
    * poll, and answers every RetroPad button and hotkey from that. A
    * driver without it (NULL) is asked for each bind as before. A driver that has it also publishes its mice
    * (input_driver_publish_pointers()): binds to mouse buttons are
    * read from those, from the mouse a port has.
    *
    * @param data   The input state struct
    * @param port   The port whose keyboard is asked
    * @param keys   @count key codes (enum retro_key)
    * @param bind   The bind each key is for: a driver whose hotkeys
    *               answer to other keyboards than a port's own needs
    *               to tell them from the port's controls
    *               (RARCH_FIRST_META_KEY and up are hotkeys)
    * @param down   Bit n is set for keys[n] if it is down; the caller
    *               has cleared it
    */
   void (*keys_down)(void *data, unsigned port,
         const uint16_t *keys, const uint8_t *bind, unsigned count,
         uint32_t *down);

   /**
    * The buttons of the mouse a port's controls bound to mouse buttons
    * read, as INPUT_POINTER_* bits.
    *
    * For a driver that has keys_down and does not publish its mice:
    * which mouse a port has, and when it counts, stay the driver's own
    * rule. Asked once a poll, and only of a port with such a bind.
    * NULL - and now the last member - reads the published mice.
    * A driver that has this has its lightgun's bound buttons answered
    * by the frontend as well, with this for the mouse buttons among
    * them.
    *
    * @param data   The input state struct
    * @param port   The port asked for
    */
   unsigned (*bind_mouse_buttons)(void *data, unsigned port);
};

/* A pad's state as a joypad driver keeps it, for a driver whose state
 * changes only in its own poll: lent to the readers between two polls
 * in place of a copy (input_driver.c, the snapshot bridge). What each
 * field holds is what button(), axis() and get_buttons() answer. */
/* sensor sub-devices a core may address (RETRO_SENSOR_SUBDEVICE),
 * after the controller itself */
#define INPUT_SENSOR_SUBDEVICES 4
#define INPUT_PAD_VIEW_AXES 16
#define INPUT_PAD_VIEW_HATS 4
#define INPUT_PAD_VIEW_TOUCHES 2
/* touch_down's bit for the touchpad pressed in, beside its fingers' */
#define INPUT_PAD_TOUCH_PRESS 0x80

typedef struct input_pad_view
{
   input_bits_t buttons;
   /* each axis signed, as axis() gives its two directions */
   int16_t      axes[INPUT_PAD_VIEW_AXES];
   /* four bits a hat, from bit 0: up, down, left, right */
   uint16_t     hats;
   /* A touchpad's fingers where the pointer device puts a place: x in
    * the low half of each word, y in the high, -0x7fff to 0x7fff across
    * the pad. Bit n of touch_down is finger n on it. */
   uint32_t     touch[INPUT_PAD_VIEW_TOUCHES];
   uint8_t      touch_down;
   bool         touchpad;   /* the pad has one */
} input_pad_view_t;

struct rarch_joypad_driver
{
   void *(*init)(void *data);
   bool (*query_pad)(unsigned);
   void (*destroy)(void);
   int32_t (*button)(unsigned, uint16_t);
   /* The RetroPad's sixteen as a mask, from what is behind each on this
    * pad: @joykeys[n] the pad's button for the n-th (NO_BTN for none)
    * and @joyaxes[n] its axis (AXIS_NONE for none), sixteen of each.
    * They are resolved by the frontend - the port's own bind, or its
    * controller's profile's: a driver is not handed binds, and has none
    * to choose between. */
   int16_t (*state)(rarch_joypad_info_t *joypad_info,
         const uint16_t *joykeys, const uint32_t *joyaxes, unsigned port);
   void (*get_buttons)(unsigned, input_bits_t *);
   int16_t (*axis)(unsigned, uint32_t);
   void (*poll)(void);
   bool (*set_rumble)(unsigned, enum retro_rumble_effect, uint16_t);
   bool (*set_rumble_gain)(unsigned, unsigned);
   bool (*set_sensor_state)(unsigned port,
         enum retro_sensor_action action, unsigned rate);
   /* return true if handled; false to fall back to input driver */
   bool (*get_sensor_input)(unsigned port, unsigned id, float *value);
   const char *(*name)(unsigned);

   const char *ident;

   /* The Bluetooth address a pad that keeps one connects to - a
    * DualShock 3, on USB - read and written as shown, most significant
    * byte first. NULL, or false, where the pad has none. */
   bool (*get_bt_host)(unsigned pad, uint8_t *addr);
   bool (*set_bt_host)(unsigned pad, const uint8_t *addr);

   /* Whether the driver, as it runs now, can be left running with the
    * input driver across a video driver restart: it holds nothing of
    * the video driver's. NULL means no, and both are restarted. */
   bool (*survives_video)(void);

   /* The player pad @pad's lights are to show, from 1; 0 for none, no
    * port reading it. Told by the frontend now and then, whether or not
    * it changed; the driver acts on a change. NULL where the driver
    * lights nothing, or lights by its own lights. */
   void (*set_player)(unsigned pad, unsigned player);

   /* Pad @pad's state, unchanged until the driver's next poll; NULL
    * where the driver cannot say that, which then gets copied. Asked
    * once a poll per pad read. */
   const input_pad_view_t *(*view)(unsigned pad);

   /* Pad @pad's touchpad now, into @view's touch and touch_down; false
    * where it has none. For a driver without view(), whose pads are
    * copied; NULL where the driver reads no touchpad. */
   bool (*get_touchpad)(unsigned pad, input_pad_view_t *view);
};

/**
 * Callback for keypress events
 *
 * @param userdata The user data that was passed through from the keyboard press callback.
 * @param code      keycode
 **/
typedef bool (*input_keyboard_press_t)(void *userdata, unsigned code);

struct input_keyboard_ctx_wait
{
   void *userdata;
   input_keyboard_press_t cb;
};

/* input_driver_state_t.held_bits_phase: the hold's phase, and beside it
 * two bits for a hotkey found down while input waits to be let go -
 * found this frame, and found the frame before. The first becomes the
 * second each frame (input_driver_hold_bits()), so the mark lasts as
 * long as the hotkey is found, and one frame more. */
#define INPUT_HELD_PHASE       0x3f
#define INPUT_HELD_HOTKEY      0x80
#define INPUT_HELD_HOTKEY_WAS  0x40

typedef struct
{
#if defined(HAVE_NETWORKING) && defined(HAVE_NETWORKGAMEPAD)
   input_remote_state_t remote_st_ptr;        /* uint64_t alignment */
#endif

   /* pointers */
#ifdef HAVE_HID
   const void *hid_data;
#endif
   void *keyboard_press_data;
   input_keyboard_line_t keyboard_line;                  /* ptr alignment */
   input_keyboard_press_t keyboard_press_cb;             /* ptr alignment */
   input_driver_t                *current_driver;
   void                          *current_data;
   const input_device_driver_t   *primary_joypad;        /* ptr alignment */
   /* When the devices were last read, on cpu_features_get_time_usec()'s
    * clock; 0 while nothing asks for it. See input_driver_poll(). */
   retro_time_t poll_time_us;
   /* The run loop's clock reading for the iteration, as input was
    * collected: what is timed in the collection and the hold that
    * follows it go by this, not a clock read of their own. */
   retro_time_t collect_time_us;
   /* The input driver left running across a video driver restart, from
    * the video driver's teardown until its start-up hands it back.
    * input_driver_keep_for_video_restart(). */
   input_driver_t *kept_driver;
   void *kept_data;
   /* The joypad driver setting the joypad driver was started with. */
   char joypad_setting_at_init[32];
   /* The settings that decide which port a controller gets, as they
    * were then (input_driver_detect_settings()). */
   uint32_t detect_settings_at_init;
   /* Something has thrown away what the drivers' start gives - the
    * controllers' configuration - so the next restart is a restart of
    * the input driver too, whatever it says.
    * input_driver_restart_with_next_video_restart(). */
   bool kept_not_next;
#ifdef HAVE_COMMAND
   /* Bumped whenever the command interfaces below are torn down. A
    * command that has them remade - LOAD_CONTENT, when the new
    * session's settings for them differ - frees the very object whose
    * poll dispatched it;
    * the dispatcher compares this before and after and stops when it
    * has changed rather than touch that object again. */
   unsigned command_generation;
   command_t *command[MAX_CMD_DRIVERS];
   /* The settings the interfaces above were made from */
   char command_config[NAME_MAX_LENGTH * 3 + 64];
#endif
#ifdef HAVE_BSV_MOVIE
   bsv_movie_t     *bsv_movie_state_handle;              /* ptr alignment */
   bsv_movie_t     *bsv_movie_state_next_handle;         /* ptr alignment */
   /* told once the checkpoint or seek asked for has run */
   task_notify_t    bsv_movie_op;
#endif
#ifdef HAVE_OVERLAY
   input_overlay_t *overlay_ptr;
   input_overlay_t *overlay_cache_ptr;
   float overlay_eightway_dpad_slopes[2];
   float overlay_eightway_abxy_slopes[2];

   /* Bit n: LED n + 1 is lit, for the overlay LED driver. */
   uint32_t overlay_leds_lit;
#endif
   uint16_t flags;
   /* Read and written every poll; kept beside flags so the per-poll
    * bookkeeping shares a cacheline with the hot pointer block above,
    * rather than sitting past the input_device_info string tables
    * (~17 KB of cold data) as it used to. */
   unsigned input_hotkey_block_counter;
   /* the users the poll's remap work ran for last time, one bit each:
    * what it left in the mapper is cleared when it stops running */
   uint32_t remap_worked;
#ifdef HAVE_ACCESSIBILITY
   unsigned gamepad_input_override;
#endif
#ifdef HAVE_NETWORKGAMEPAD
   input_remote_t *remote;
#endif
#if defined(HAVE_TRANSLATE)
#if defined(HAVE_ACCESSIBILITY)
   /* RetroPad buttons the AI service presses for user 1, one bit each,
    * for the next poll: set by its reply, taken whole by the poll. */
   retro_atomic_int_t ai_press_pending;
#endif
#endif
   bool osk_textbox_focus;
   turbo_buttons_t turbo_btns; /* int32_t alignment */
   hold_buttons_t hold_btns;   /* int32_t alignment */

   input_mapper_t mapper;          /* uint32_t alignment */
   input_remap_cache_t remapping_cache;
   input_device_info_t input_device_info[MAX_INPUT_DEVICES]; /* unsigned alignment */
   /* Each controller's own deadzones, as input_device_info_t.deadzone
    * has them, kept two bytes apiece where a stick read looks them up:
    * the device info's stride is hundreds of bytes. */
   uint8_t device_deadzone[MAX_INPUT_DEVICES][2];
   /* Each user port's deadzones as its reads take them - [0] the
    * sticks', [1] the analog buttons' - worked out by
    * input_driver_deadzones_refresh() when what they come from changes. */
   float port_deadzone[MAX_USERS][2];
   /* the sticks' outer deadzone and anti-deadzone, from the settings */
   float stick_outer[MAX_USERS];
   float stick_anti[MAX_USERS];
   float stick_curve[MAX_USERS];   /* the response curve's power: 1 a straight line */
   input_mouse_info_t input_mouse_info[MAX_INPUT_DEVICES];
   input_keyboard_info_t input_keyboard_info[MAX_INPUT_DEVICES];
   /* the listed keyboards' identities, and what each port reads */
   char     keyboard_identity[MAX_INPUT_DEVICES][64];
   unsigned keyboard_identities;
   int8_t   keyboard_choice[MAX_USERS];
   uint16_t keyboard_absent;         /* a bit a port: pinned, not there */
   /* the same for the mice */
   char     mouse_identity[MAX_INPUT_DEVICES][64];
   unsigned mouse_identities;
   int16_t  mouse_choice[MAX_USERS];
   uint16_t mouse_pinned;            /* a bit a port: mouse_choice holds */
   uint16_t mouse_absent;
   input_sensor_map_t input_sensor_map[MAX_INPUT_DEVICES];

   /**
    * Array of timers, one for each entry in enum input_combo_type.
    * One indexed entry is read per frame, and only while a button
    * combo is bound; cold enough that it has no business occupying
    * the first six cachelines of this struct, which it used to.
    * (rarch_timer_t is int64-aligned; the compiler pads as needed
    * here, which costs at most 4 bytes.)
    */
   rarch_timer_t combo_timers[INPUT_COMBO_LAST];
   /* The hold combinations that have reported for the hold they are
    * in, a bit each: see input_driver_button_combo_hold(). */
   uint16_t combo_hold_reported;

   unsigned osk_last_codepoint;
   unsigned osk_last_codepoint_len;


#ifdef HAVE_BSV_MOVIE
   struct bsv_state bsv_movie_state;            /* char alignment */
#endif

   /* primitives */
   bool analog_requested[MAX_USERS];
   /* the core reads the port's controller touchpad itself */
   bool touchpad_requested[MAX_USERS];

   /* Per-port joypad state bitmask cache.
    * Populated lazily on the first JOYPAD query for each mapped_port
    * within a frame, then reused for subsequent individual button
    * queries to the same port.  Avoids up to 32 indirect
    * joypad->button()/axis() calls per port when cores use the
    * old per-button query pattern instead of JOYPAD_MASK.
    * Invalidated at the start of each input_driver_poll(). */
   int32_t joypad_state_cache[MAX_USERS];

   /* Per-port set of RetroPad buttons (bits 0..RARCH_FIRST_CUSTOM_BIND-1)
    * that INP_FLAG_WAIT_INPUT_RELEASE is still waiting on.  Captured
    * from whatever is held on the frame the wait is armed and pruned
    * as those buttons are released; a button pressed after the wait
    * was armed is never in the set, so it is delivered normally.
    * While the flag is clear it simply tracks what is held, so a wait
    * armed outside input_keys_pressed() starts from the previous
    * frame's held set. */
   uint16_t wait_release_mask[MAX_USERS];
   /* The core's buttons held back after the menu closes: those that
    * were down, each until it is let go (input_driver_hold_held_input()).
    * One bit per RetroPad button, per port; core_hold_armed while any
    * is set. */
   uint16_t core_hold_mask[MAX_USERS];
   /* and the keyboard's keys, one bit per RETROK_ code */
   uint32_t core_hold_keys[(RETROK_LAST + 31) / 32];
   /* and per port, the mouse's buttons and the lightgun's, one bit per
    * RETRO_DEVICE_ID_, and the pointer being pressed (bit 0) */
   uint16_t core_hold_mouse[MAX_USERS];
   uint32_t core_hold_gun[MAX_USERS];
   uint8_t  core_hold_pointer[MAX_USERS];
   bool core_hold_armed;
   /* the enabler's game buttons are withheld or forced (Tap Delay) */
   bool enabler_tap_active;
   /* Tap Delay's idle_mask is set */
   bool enabler_tap_idle;
   /* Any of the three above: the one byte the core's read tests. Set
    * with them by input_core_read_gate_set(). */
   bool core_read_gate;
   /* any of cmd_buttons or cmd_analog is held */
   bool cmd_input;
   /* The same for what the run loop and the menu see - the RetroPad
    * bits and the hotkeys: 1 takes what is down at the next frame, 2
    * holds it back, 0 is no hold. */
   input_bits_t held_bits;
   /* The hold's phase in the low bits (INPUT_HELD_PHASE), and the mark
    * of a hotkey found down while input waited to be let go
    * (INPUT_HELD_HOTKEY): either keeps the wait up, and the one test
    * there is for the phase sees both. */
   uint8_t held_bits_phase;

   /* The frame's view of each port's RetroPad buttons, as a core is
    * given them: after port mapping, remaps, turbo, hold, overlays and
    * analog-to-d-pad.  Compiled when a core asks for the port's mask,
    * or for a second button in the frame; from then on every button
    * and mask query for the port reads this word.  Invalidated by
    * input_driver_poll(), and when the core's first analog request
    * changes analog-to-d-pad for the port. */
   int16_t frame_view_joypad[MAX_USERS];
   /* What SET_INPUT holds for each port: stick axes (left X and Y,
    * right X and Y) standing in for the port's own while not 0, and
    * RetroPad buttons added to its own. */
   int16_t  cmd_analog[MAX_USERS][4];
   uint16_t cmd_buttons[MAX_USERS];
   /* Full-range triggers, per controller, as bits by axis: axes bound
    * to L2 or R2 that were seen resting at the far end from their
    * bind (the pull is counted from there), and axes not to be looked
    * at again because both their directions are bound. */
   uint16_t trigger_rest[MAX_USERS];
   /* Pointer capture: the reasons held (enum input_capture_reason),
    * and whether the cursor was last hidden for them. */
   uint8_t  capture_reasons;
   /* The RetroPad buttons something other than the overlay held when
    * the system's input was last collected: a controller, a key, a
    * command, a network pad. What is pressed and not in here came from
    * the overlay alone. */
   uint16_t system_buttons_not_overlay;
   bool     capture_cursor_hidden;
   uint16_t trigger_two_way[MAX_USERS];
   /* SOCD cleaning, per core port: the D-Pad as it was held when the
    * port's view was last compiled, and for each axis the direction
    * (as its RetroPad button bit) that has the say while both are held. */
   uint8_t socd_held[MAX_USERS];
   uint8_t socd_winner[MAX_USERS][2];

   /* What input_driver_poll() invalidates, a bit per port in each
    * word, kept together so that invalidating all of it is one store:
    *   joypad_cache - joypad_state_cache[port] holds this frame's mask
    *   view         - frame_view_joypad[port] has been compiled
    *   asked        - the port's first button of the frame was read
    *   sticks       - stick_cache[port][n] holds this frame's read of a
    *                  stick; n is the stick (left, right) */
   struct
   {
      uint16_t joypad_cache;
      uint16_t view;
      uint16_t asked;
      uint16_t snapshot;    /* pads snapshotted */
      uint16_t sticks[2];
      uint16_t pad_state;   /* pad_state_cache[port] holds this poll's mask */
      uint16_t pad_state_full; /* ... worked out with full-range triggers on */
      uint16_t dpad;        /* dpad_cache[port] holds this frame's buttons from its sticks */
   } frame_valid;

   /* A port's RetroPad mask as its controller holds it, worked out
    * from the frontend's per-poll copy of the pad: once a poll. It was
    * worked out again for every reader of the port's mask - the
    * hotkeys, the frame's view for the core, the poll's own - three or
    * four times a frame from a copy that does not change between
    * them. By port; the threshold is the one it was worked out with. */
   int16_t pad_state_cache[MAX_USERS];
   float   pad_state_thr[MAX_USERS];

   /* A port's sticks as the core is given them, each read whole once a
    * frame: x and y, for each stick as in
    * frame_valid.sticks. A core asks for an axis at a time, and each
    * axis asked for was its own reads of the pad - six, with a
    * deadzone. The mode is the stick-drives-the-D-pad mode the read was
    * made under: a read under another is made again. */
   int16_t stick_cache[MAX_USERS][2][2];
   uint8_t stick_cache_mode[MAX_USERS];

   /* The RetroPad buttons a port's sticks press in a stick-drives-the-
    * D-pad mode, worked out once a frame (frame_valid.dpad), and the
    * mode they were worked out under. */
   uint16_t dpad_cache[MAX_USERS];
   uint8_t  dpad_cache_mode[MAX_USERS];

   retro_bits_512_t keyboard_mapping_bits;    /* bool alignment */
   input_game_focus_state_t game_focus_state; /* bool alignment */

   /* Accelerometer rest position capture, the main thread's own. */
   float sensor_accelerometer_rest[3];
   float rest_accum[3];
   unsigned rest_sample_count;
   bool rest_capturing;
   /* Live shader readers of sensors: GLSL shaders, slang passes.
    * Counted on the video thread, read by the poll. */
   retro_atomic_int_t shader_sensor_readers;
   /* What the poll publishes for the shader backends, filled and read
    * where it lies (input_sensor_snap.h). */
   input_sensor_snap_t sensor_snap;
   bool frontend_sensors_enabled;
   /* The snapshot shaders read holds noughts and no shader reads
    * sensors: the poll has nothing to publish. The poll's own. */
   bool sensor_snap_quiet;
   /* the platform's own menu button is held
    * (input_driver_set_platform_menu_button()) */
   bool platform_menu_button;
   unsigned core_accel_rate; /* >0 means core wants accel at this rate */
   unsigned core_gyro_rate;  /* >0 means core wants gyro at this rate */
   /* the sub-devices' sensors the core has enabled: bit 2(i-1) the
    * accelerometer of sub-device i, bit 2(i-1)+1 its gyroscope */
   uint8_t core_sub_sensors;
   /* First-press port assignment, see input_first_press_apply():
    * buttons seen released on a user with no core port, the users to
    * map (or a change in who shares a player, to announce) at the
    * next frame boundary, and whether any of it is live. */
   uint32_t first_press_released[MAX_USERS];
   /* Keys held down in a companion window (the desktop menu), which
    * the input driver does not see: a bind being captured reads them
    * with the driver's own. Those let go since the last read go once
    * read, so that a tap pressed and let go between two reads is
    * still seen. On the main thread. */
   uint32_t companion_keys[(RETROK_LAST + 31) / 32];
   uint32_t companion_keys_up[(RETROK_LAST + 31) / 32];
   uint32_t first_press_pending;
   /* users whose core port a press gave them, not the user */
   uint32_t first_press_assigned;
   /* the policy, as it stood when the remap defaults were last set */
   bool     first_press_on;
   bool     first_press_live;
} input_driver_state_t;


/**
 * input_driver_joypad_for_read:
 * @drv                      : primary or secondary joypad driver, or NULL.
 *
 * The joypad driver to read controller state from. While background
 * controller input is off and RetroArch is unfocused this is a stand-in
 * that reports every button released and every axis centred, so the
 * menu, hotkeys and the core all see an idle controller. Rumble,
 * sensors, device names and driver lifetime keep using @drv directly.
 *
 * Returns: @drv, or the idle stand-in; NULL if @drv is NULL.
 **/
const input_device_driver_t *input_driver_joypad_for_read(
      const input_device_driver_t *drv);

void input_driver_init_joypads(void);

/**
 * Get an enumerated list of all input driver names
 *
 * @return string listing of all input driver names, separated by '|'.
 **/
const char* config_get_input_driver_options(void);

/**
 * Sets the rumble state.
 *
 * @param port
 * User number.
 * @param joy_idx
 * TODO/FIXME ???
 * @param effect
 * Rumble effect.
 * @param strength
 * Strength of rumble effect.
 *
 * @return true if the rumble state has been successfully set
 **/
bool input_driver_set_rumble(
         unsigned port, unsigned joy_idx,
         enum retro_rumble_effect effect, uint16_t strength);
/**
 * Sets the rumble gain.
 *
 * @param gain
 * Rumble gain, 0-100 [%]
 * @param input_max_users
 * TODO/FIXME - ???
 *
 * @return true if the rumble gain has been successfully set
 **/
bool input_driver_set_rumble_gain(
         unsigned gain,
         unsigned input_max_users);

/* A shader reader of sensors comes and goes; from the video thread. */
void input_driver_shader_sensors_ref(void);
void input_driver_shader_sensors_unref(void);
/* *@counted readers, counted by the caller, brought to @n */
void input_driver_shader_sensors_sync(unsigned *counted, unsigned n);

/* The sensor snapshot for video frame @frame, nine floats at the
 * INPUT_SENSOR_SNAP_* offsets: the newest at the frame's first borrow,
 * the same for the rest of it, lent until a borrow for another frame.
 * One reader: the video thread. */
const float *input_driver_sensor_snapshot_borrow(uint64_t frame);

/**
 * Sets the sensor state.
 *
 * @param port
 * User number.
 * @param sensors_enable
 * TODO/FIXME - ???
 * @param effect
 * Sensor action
 * @param rate
 * Sensor rate update
 *
 * @return true if the sensor state has been successfully set
 **/
bool input_driver_set_sensor(
         unsigned port, bool sensors_enable,
         enum retro_sensor_action action, unsigned rate);

/**
 * Retrieves the sensor state associated with the provided port and ID.
 *
 * @param port
 * Port of the device
 * @param sensors_enable
 * TODO/FIXME - ???
 * @param id
 * Sensor ID
 *
 * @return The current state associated with the port and ID as a float
 **/
float input_driver_get_sensor(
         unsigned port, bool sensors_enable, unsigned id);

uint64_t input_driver_get_capabilities(void);

/* A port's keyboard, kept by what the keyboard is
 * (input/common/input_device_pins.h).
 *
 * An input driver that lists keyboards tells what it knows each by -
 * its USB ids, or its name where it has none - whenever it has made
 * its list, in the list's order: */
void input_keyboard_pins_set_devices(const char (*base)[64], unsigned n);
/* What a port reads now: 0 for every keyboard as one, a keyboard's
 * number in the list, or -1 for none. Read on the input path. */
int input_keyboard_port_choice(unsigned port);
/* The port's Keyboard Index was changed by hand: the port is pinned
 * to the keyboard that number names, or to none. */
void input_keyboard_pin_from_index(unsigned port);
/* The port is pinned to a keyboard that is not there. */
bool input_keyboard_pin_absent(unsigned port);

/* The same for a port's mouse. An input driver that lists mice tells
 * what it knows each by, in the order of their Mouse Index: */
void input_mouse_pins_set_devices(const char (*base)[64], unsigned n);
/* The mouse a port reads now, as a Mouse Index: the port's own
 * setting, the place its pinned mouse has in the list, or
 * MAX_INPUT_DEVICES for none. Read on the input path, in place of
 * the setting. */
unsigned input_mouse_port_index(unsigned port);
/* The port's Mouse Index was changed by hand: the port is pinned to
 * the mouse that number names. @pin false removes the pin. */
void input_mouse_pin_from_index(unsigned port, bool pin);
bool input_mouse_pin_absent(unsigned port);

/* The running input driver's name ("raw", "udev", "wayland"...), or
 * an empty string when there is none. */
const char *input_driver_get_ident(void);

/* Whether the input driver can make the device vibrate on a key
 * press. */
bool input_driver_has_keypress_vibrate(void);
void input_driver_keypress_vibrate(void);

/* Which input driver a window gets: input_driver_choice.c. */
#if defined(_WIN32) || defined(_XBOX) || defined(__WINRT__)
void input_driver_init_windows(const char *joypad_name,
      input_driver_t **input, void **input_data);
#endif
#ifdef HAVE_X11
void input_driver_init_x11(const char *joypad_name,
      input_driver_t **input, void **input_data);
#endif
void input_driver_init_kms(const char *joypad_name,
      input_driver_t **input, void **input_data);
#ifdef HAVE_WAYLAND
void input_driver_init_wayland(const char *joypad_name, void *window_data,
      input_driver_t **input, void **input_data);
#endif
#if defined(HAVE_SDL) && !defined(HAVE_SDL2) && !defined(HAVE_SDL3)
void input_driver_init_sdl1(const char *joypad_name,
      input_driver_t **input, void **input_data);
#endif
/* The settings a driver reads, by name: a driver does not take the
 * settings (config_get_ptr()) and pick a field out. */
unsigned input_config_get_mouse_index(unsigned port);
unsigned input_config_get_joypad_index(unsigned port);
unsigned input_config_get_rumble_gain(void);
bool input_config_get_nowinkey_enable(void);
bool input_config_get_keyboard_background(void);
bool input_config_get_video_windows_enable(void);
bool input_config_get_winraw_xinput_enable(void);
bool input_config_get_winraw_player_lights(void);
bool input_config_get_sdl3_system_keyboard(void);
bool input_config_overlay_configured(void);
unsigned input_config_get_split_joycon(unsigned port);
bool input_config_get_backtouch_enable(void);
bool input_config_get_backtouch_toggle(void);
bool input_config_get_keyboard_gamepad_enable(void);
bool input_config_get_small_keyboard_enable(void);
unsigned input_config_get_keyboard_gamepad_mapping_type(void);
bool input_config_get_suspend_screensaver_enable(void);
unsigned input_config_get_mouse_scale(void);
bool input_config_get_touch_vmouse_pointer(void);
bool input_config_get_touch_vmouse_mouse(void);
bool input_config_get_touch_vmouse_touchpad(void);
bool input_config_get_touch_vmouse_trackball(void);
bool input_config_get_touch_vmouse_gesture(void);
/* The two things a driver changes in the settings, each by name. */
void input_config_set_joypad_index(unsigned port, unsigned idx);
bool input_driver_first_start_fallback(const char *ident);
bool input_config_get_sensors_enable(void);
unsigned input_config_get_block_timeout(void);
bool input_config_get_device_vibration(void);
bool input_config_get_stylus_enable(void);
bool input_config_get_stylus_require_contact_for_click(void);
bool input_config_get_stylus_hover_moves_pointer(void);
unsigned input_config_get_stylus_pressure_sensitivity(void);

/* This computer's Bluetooth address, most significant byte first, and
 * its adapter's name; false where there is none or it cannot be read. */
bool input_bluetooth_host_address(uint8_t *addr, char *name, size_t len);

/* The Bluetooth address a controller connects to, read and set where
 * its driver can (see input_device_driver_t's get_bt_host). */
/* A device number for a pad of a source beside the joypad driver
 * (input_device_pool.h), or -1; and giving it back. */
int input_driver_device_claim(unsigned source, unsigned slot);
void input_driver_device_release(unsigned source, unsigned slot);

bool input_driver_get_bt_host(unsigned pad, uint8_t *addr);
bool input_driver_set_bt_host(unsigned pad, const uint8_t *addr);
bool input_config_get_android_disconnect_workaround(void);
const char *input_config_get_android_physical_keyboard(void);
const char *input_config_get_joypad_driver(void);
const char *input_config_get_keyboard_layout(void);
const char *input_config_get_autoconfig_dir(void);
const char *input_config_get_test_input_file(bool joypad);

/* What a driver may ask the frontend, and tell it, without taking its
 * state (input_state_get_ptr()): each is one thing, by name. */
void input_driver_set_native_keyboard_available(bool available);
/* What a command holds for a port's RetroPad, over the player's own
 * input: control below 16 is a button, down for any value but 0, and
 * 16 to 19 the sticks' axes at the value. */
void input_driver_command_hold(unsigned port, unsigned control,
      int16_t value);
/* Lets go of what a command holds for a port, or with MAX_USERS for
 * every port. */
void input_driver_command_release(unsigned port);
/* The buttons a command holds for a port, one bit each, and the four
 * axes into analog. */
uint16_t input_driver_command_held(unsigned port, int16_t *analog);

/* Whether a replay is being recorded: what a state restored outside
 * the replay's own data would break. */
bool input_driver_replay_recording(void);
void input_driver_set_native_keyboard_shown(bool shown);
bool input_driver_native_keyboard_shown(void);
bool input_driver_keyboard_mapping_blocked(void);
bool input_driver_keyboard_line_enabled(void);
void input_driver_keyboard_line_set(const char *utf8, size_t len);
/* Text entry, for the menu: a line is opened for a callback and the
 * keys go to it until it is closed; the platform keyboards edit it in
 * place; the on-screen keyboard and the touch keyboards type into it. */
/* What a line of text is for: the platform keyboards show a matching
 * layout. In the order of the menu's own. */
enum input_text_type
{
   INPUT_TEXT_TYPE_TEXT = 0,
   INPUT_TEXT_TYPE_PASSWORD,
   INPUT_TEXT_TYPE_NUMBER
};
const char **input_driver_text_entry_open(void *userdata,
      input_keyboard_line_complete_t cb,
      const char *label, enum input_text_type type, const char *initial_text);
/* The open line's label and type, for a platform's keyboard that shows
 * them; whether a line is open is input_driver_keyboard_line_enabled(). */
const char *input_driver_text_entry_label(void);
enum input_text_type input_driver_text_entry_type(void);
size_t input_driver_keyboard_line_length(void);
void input_driver_keyboard_line_clear(void);
void input_driver_osk_press(enum osk_type *osk_idx, int ptr,
      bool show_symbol_pages, const char *word, size_t len);
void input_driver_keyboard_line_type(const char *word, size_t len);
void input_driver_set_keyboard_textbox_focus(bool focus);
/* The capture of a bind and text entry: keys kept from the binds, a
 * wait for everything to be let go, a callback for each key. */
void input_driver_set_keyboard_mapping_blocked(bool blocked);

/* Who has the keyboard in place of the binds and the hotkeys. Each
 * holds and releases under its own name; the keys are the binds' again
 * when nobody holds. See input_keyboard_capture_hold(). */
enum input_keyboard_capture
{
   /* Game Focus: the keys are the core's alone */
   INPUT_KEYBOARD_CAPTURE_GAME_FOCUS = (1 << 0),
   /* a line of text is being typed */
   INPUT_KEYBOARD_CAPTURE_TEXT       = (1 << 1),
   /* the menu is waiting for the key to bind */
   INPUT_KEYBOARD_CAPTURE_BIND       = (1 << 2),
   INPUT_KEYBOARD_CAPTURE_ALL        = (1 << 3) - 1
};

void input_keyboard_capture_hold(unsigned reasons);
void input_keyboard_capture_release(unsigned reasons);
/* A line of text is being typed (and not merely the keys kept from
 * the binds, which Game Focus does too). */
bool input_driver_text_entry_active(void);
void input_driver_set_wait_input_release(bool wait);
bool input_driver_waiting_input_release(void);
void input_driver_set_keyboard_press_cb(input_keyboard_press_t cb,
      void *data);
bool input_driver_libretro_input_blocked(void);
void input_driver_block_libretro_input(bool block);
bool input_driver_hotkey_blocked(void);
bool input_driver_game_focus_core_requested(void);
bool input_driver_overlay_alive(void);
bool input_driver_overlay_takes_input(void);
bool input_driver_overlay_active_page(void);
/* An overlay page is up and drawn: enabled, not hidden for a pen or a
 * connected controller. */
bool input_driver_overlay_shown(void);
bool input_driver_overlay_target_secondary(bool prefer_touch, bool *any_display);
/* Whatever is down now is held back, control by control, until each is
 * let go: from the core (its buttons, keys, mouse and lightgun buttons
 * and the pointer press) and from what the run loop and the menu see
 * (the RetroPad bits and the hotkeys). Everything else gets through at
 * once. For the menu as it opens and closes, a bind or a text entry
 * ends, or the mouse clicks: the press that did it does nothing more. */
void input_driver_hold_held_input(void);
/* The same for a text entry ending: the key that ended it may reach
 * the poll a frame late, and is held back then too. */
void input_driver_hold_held_input_late(void);

/* The window has changed - fullscreen toggled, the video driver
 * restarted: what is down is not to count again until it has been let
 * go. See the definition. */
void input_driver_hold_over_window_change(void);
/* Nothing is held back any more: for the menu going away. */
void input_driver_hold_clear(void);
/* The run loop's bits for the frame: what the hold holds back is taken
 * out. True while it is holding something back. */
bool input_driver_hold_bits(input_bits_t *bits);
void input_driver_set_nonblocking(bool on);

/* What a platform asks of the frontend through its input driver: the
 * home or power button, a panic combination, the system closing the
 * app, its window going away and coming back, the content paused and
 * resumed. The driver says what happened; the frontend decides what is
 * done. */
enum input_platform_request
{
   INPUT_PLATFORM_QUIT = 0,        /* quit as the Quit hotkey does */
   INPUT_PLATFORM_SHUTDOWN,        /* the system is closing the app */
   INPUT_PLATFORM_MENU_TOGGLE,     /* the platform's menu gesture */
   INPUT_PLATFORM_REINIT_VIDEO,    /* the window's surface was lost */
   INPUT_PLATFORM_FOCUS_LOST,      /* game focus off, mouse let go */
   INPUT_PLATFORM_PAUSE,           /* pause the content */
   INPUT_PLATFORM_UNPAUSE,         /* resume it */
   INPUT_PLATFORM_REQUEST_LAST
};
void input_driver_platform_request(enum input_platform_request req);
void input_driver_set_remapping_cache_active(void);
void input_driver_set_sensor_map(unsigned port, const input_sensor_map_t *map);
#ifdef HAVE_OVERLAY
float *input_driver_overlay_eightway_slopes(bool abxy);
#endif
#if defined(HAVE_TRANSLATE) && defined(HAVE_ACCESSIBILITY)
/* The AI service: presses RetroPad button @id for user 1 for one poll;
 * and the RetroPad buttons user 1 holds now, as bound, for its
 * request. */
void input_driver_ai_gamepad_press(unsigned id);
uint16_t input_driver_ai_gamepad_held(void);
#endif
void input_driver_keyboard_line_append(const char *utf8, size_t len);
/* The line of text being typed, for whoever draws it: its bytes or
 * NULL, and where the cursor stands in them. And whether the text box
 * has the focus, and not the on-screen keyboard. */
const char *input_driver_keyboard_line_view(size_t *cursor);

/* input_driver_keyboard_line_state(): the whole line is selected, and
 * it holds Hebrew or Arabic, which a menu places its caret in as drawn
 * rather than as typed */
#define INPUT_KEYBOARD_LINE_SELECTED 1u
#define INPUT_KEYBOARD_LINE_RTL      2u
unsigned input_driver_keyboard_line_state(void);

/* A native keyboard has written the line's buffer itself */
void input_driver_keyboard_line_changed(void);
bool input_driver_keyboard_line_selected(void);
bool input_driver_keyboard_textbox_focus(void);
void input_driver_keyboard_line_end(void);
bool input_driver_pointer_input_blocked(void);
bool input_driver_game_focus_enabled(void);
bool input_driver_mouse_grabbed(void);
void *input_driver_current_data(void);

/* The platform's own menu button - one that is not a controller's and
 * has no bind - is held, or is not. Held, it counts as the Menu Toggle
 * hotkey held. For the driver that reads the button, on the frontend's
 * thread. */
void input_driver_set_platform_menu_button(bool held);

/* Reads of the input driver for a consumer that is not the core - the
 * menu. It asks here and holds neither the driver nor its data nor a
 * joypad. The two reads are valid only while there is a driver to
 * read, input_driver_has_device_state().
 *
 * input_driver_device_state(): a mouse, a pointer or a key; no binds
 * go to the driver.
 * input_driver_bind_capture_state(): what the capture of a bind reads.
 * A mouse comes from the pointer frame first; where no frame holds it,
 * the driver is asked with the frontend's binds and the pad @joy_idx. */
bool input_driver_has_device_state(void);

/* A device's position in one call, packed with VIDEO_POS_PACK: the X and Y of a mouse
 * (RARCH_DEVICE_MOUSE_SCREEN, RETRO_DEVICE_MOUSE) or a pointer
 * (RETRO_DEVICE_POINTER, RARCH_DEVICE_POINTER_SCREEN). Needs a driver
 * that can be read, as input_driver_device_state() does. */
uint32_t input_driver_device_pos(unsigned port, unsigned device,
      unsigned idx);
int16_t input_driver_device_state(unsigned port,
      unsigned device, unsigned idx, unsigned id);
int16_t input_driver_bind_capture_state(unsigned joy_idx, unsigned port,
      unsigned device, unsigned idx, unsigned id);
/* Every key down, a bit per key in @down, which the caller has cleared
 * and holds RETROK_LAST bits. */
void input_driver_bind_capture_keys(unsigned joy_idx, uint32_t *down);
/* A key pressed or let go in a companion window, which a bind capture
 * reads with the input driver's own; one let go is read once more.
 * On the main thread. */
void input_driver_companion_key(unsigned key, bool down);
/* Every companion window key let go. */
void input_driver_companion_keys_clear(void);

/* Port 0's mouse and first touch, read from the driver once per poll,
 * so every reader in a frame sees one state and a wheel notch once. */
enum input_pointer_view_flags
{
   INPUT_PTR_VIEW_VALID         = (1 << 0), /* there was a driver to read */
   INPUT_PTR_VIEW_MOUSE_LEFT    = (1 << 1),
   INPUT_PTR_VIEW_MOUSE_RIGHT   = (1 << 2),
   INPUT_PTR_VIEW_WHEEL_UP      = (1 << 3),
   INPUT_PTR_VIEW_WHEEL_DOWN    = (1 << 4),
   INPUT_PTR_VIEW_HWHEEL_UP     = (1 << 5),
   INPUT_PTR_VIEW_HWHEEL_DOWN   = (1 << 6),
   INPUT_PTR_VIEW_PTR_PRESSED   = (1 << 7),  /* RETRO_DEVICE_POINTER */
   INPUT_PTR_VIEW_PTR_BACK      = (1 << 8),
   INPUT_PTR_VIEW_SCR_PRESSED   = (1 << 9),  /* RARCH_DEVICE_POINTER_SCREEN */
   INPUT_PTR_VIEW_SCR_BACK      = (1 << 10)
};

/* A pointing device's state for one frame. An input driver that keeps
 * its mice says so by publishing each one once a poll
 * (input_driver_publish_pointers()); the frontend then answers for the
 * mouse, the pointer and the lightgun's aim itself - translating to the
 * viewport once a poll, not once a value - and the driver has no code
 * for them. A driver that publishes nothing is asked as before.
 * A wheel bit is set for the one frame its notch came in. */
enum input_pointer_buttons
{
   INPUT_POINTER_LEFT        = (1 << 0),
   INPUT_POINTER_RIGHT       = (1 << 1),
   INPUT_POINTER_MIDDLE      = (1 << 2),
   INPUT_POINTER_BUTTON_4    = (1 << 3),
   INPUT_POINTER_BUTTON_5    = (1 << 4),
   INPUT_POINTER_WHEEL_UP    = (1 << 5),
   INPUT_POINTER_WHEEL_DOWN  = (1 << 6),
   INPUT_POINTER_HWHEEL_UP   = (1 << 7),
   INPUT_POINTER_HWHEEL_DOWN = (1 << 8),
   /* A complete stationary click between polls, for menu gestures only. */
   INPUT_POINTER_MENU_CLICK  = (1 << 9)
};

typedef struct input_pointer_frame
{
   uint32_t pos;       /* in the window: VIDEO_POS_PACK */
   uint32_t rel;       /* motion since the last poll: VIDEO_POS_PACK */
   uint16_t buttons;   /* enum input_pointer_buttons */
} input_pointer_frame_t;

enum input_pointers_flags
{
   /* Read as a pointer with no real touch in a place, a mouse stands
    * for three touches - any button; the right or the middle; the
    * middle. Without this it stands for one: its left button. */
   INPUT_POINTERS_MOUSE_3_TOUCHES = (1 << 0),
   /* A port reads the device at its Mouse Index, or where its pinned
    * mouse is (input_mouse_port_index()). Without this port n reads
    * device n, and one device is every port's. */
   INPUT_POINTERS_BY_MOUSE_INDEX  = (1 << 1),
   /* With BY_MOUSE_INDEX: only the mouse goes by the port's index. The
    * pointer and the lightgun's aim are every port's, from the first
    * device. */
   INPUT_POINTERS_AIM_EVERY_PORT  = (1 << 2),
   /* The lightgun aims where the first touch is, when there is one. */
   INPUT_POINTERS_GUN_AT_TOUCH    = (1 << 3),
   /* The pointer is placed as the lightgun is: -0x8000 outside the
    * viewport, where it is otherwise held to the viewport's edge. */
   INPUT_POINTERS_POINTER_OFFSCREEN = (1 << 4),
   /* A place with a touch reads the touch alone: lifted - a pen in the
    * air - it is not pressed, whatever the mouse's buttons say. */
   INPUT_POINTERS_TOUCH_ALONE     = (1 << 5),
   /* The lightgun's buttons are what they are bound to - a pad's
    * button or axis, a key, a mouse button - and the frontend answers
    * them. Without this the driver answers them itself (the Wayland and
    * SDL1 and 2 drivers give them the mouse's buttons, bound or not). */
   INPUT_POINTERS_GUN_BUTTONS_BOUND = (1 << 6),
   /* ... and one bound to a mouse button reads the one mouse at every
    * port, whatever each port's Mouse Index */
   INPUT_POINTERS_GUN_BUTTONS_EVERY_PORT = (1 << 7),
   /* A touch is pressed only inside what it is read against: as
    * RETRO_DEVICE_POINTER or RARCH_DEVICE_POINTER_SECOND the viewport
    * or its window's screens, as RARCH_DEVICE_POINTER_SCREEN the
    * screen. Android reports no touch outside them. */
   INPUT_POINTERS_PRESSED_INSIDE = (1 << 8),
   /* Touches in a screen's own window are a second list,
    * RARCH_DEVICE_POINTER_SECOND, in the order published, which the
    * frontend reads after the main one; RETRO_DEVICE_POINTER,
    * RARCH_DEVICE_POINTER_SCREEN and the lightgun have the main
    * window's alone. Android's second display. */
   INPUT_POINTERS_WINDOWS_SECOND = (1 << 9),
   /* The driver answers the mouse itself, as RETRO_DEVICE_MOUSE and
    * RARCH_DEVICE_MOUSE_SCREEN, and the lightgun's X and Y and, aimed
    * by the mouse (no GUN_AT_TOUCH), its SCREEN_X and SCREEN_Y; the
    * published mouse is for binds to its buttons. Android: its motion
    * and wheel go with each read. */
   INPUT_POINTERS_MOUSE_BY_DRIVER = (1 << 10),
   /* A touch index is a slot that keeps its place when its finger
    * lifts: an index with no touch reads 0 and no mouse stands for
    * one; IS_OFFSCREEN is the touch's place in the viewport, read
    * either way; the lightgun read at index n has touch n's
    * IS_OFFSCREEN whatever aims it and, with GUN_AT_TOUCH, its aim.
    * Android's. */
   INPUT_POINTERS_TOUCH_SLOTS = (1 << 11),
   /* A pointer id the frontend does not hold - Android's
    * RARCH_DEVICE_ID_POINTER_BACK - is the driver's to answer; without
    * this it reads 0 */
   INPUT_POINTERS_POINTER_IDS_BY_DRIVER = (1 << 12)
};

/* From the driver's poll. @count devices, at most MAX_USERS.
 * @flags: enum input_pointers_flags. */
void input_driver_publish_pointers(const input_pointer_frame_t *frames,
      unsigned count, unsigned flags);

/* The frontend's own MAX_USERS frames: a driver with several mice
 * writes them at its poll and publishes them, and nothing is copied. */
input_pointer_frame_t *input_driver_pointers_lend(void);

/* The window a device or a touch is in: 0 the main window, else a
 * screen's own, with the generation it was made with. */
typedef struct input_video_window
{
   unsigned window;
   unsigned generation;
} input_video_window_t;

#ifdef HAVE_VIDEO_WINDOWS
/* input_driver_publish_pointers() with each device's window. Its place
 * is in that window, through the layout the window last published; a
 * screen's window has no place on the main window's screen, and one
 * that is gone places it off-screen. Motion and buttons are as they
 * were. NULL @windows: all in the main window. */
void input_driver_publish_window_pointers(
      const input_pointer_frame_t *frames,
      const input_video_window_t *windows,
      unsigned count, unsigned flags);

/* The frontend's own MAX_USERS device windows, lent as the frames
 * are: written at the poll and published, nothing is copied. */
input_video_window_t *input_driver_pointer_windows_lend(void);
#endif

/* The viewport as of this poll: asked of the video driver the first
 * time it is wanted after a poll, and that answer given until the
 * next. For a driver that places its own touches or mouse, in its poll
 * or as it is read - on the frontend's thread only. */
bool input_driver_poll_viewport(struct video_viewport *vp);

/* video_driver_translate_coord_viewport_wrap() and its confined twin,
 * with the poll's viewport in place of one asked for each time. */
#define input_driver_translate_coord_viewport_wrap(vp, mouse_x, mouse_y, res_pos, res_screen_pos) \
   (input_driver_poll_viewport(vp) ? video_driver_translate_coord_viewport(vp, mouse_x, mouse_y, res_pos, res_screen_pos, true) : false)

#define input_driver_translate_coord_viewport_confined_wrap(vp, mouse_x, mouse_y, res_pos, res_screen_pos) \
   (input_driver_poll_viewport(vp) ? video_driver_translate_coord_viewport(vp, mouse_x, mouse_y, res_pos, res_screen_pos, false) : false)

/* The kind of device (RETRO_DEVICE_MOUSE, RETRO_DEVICE_POINTER, ...)
 * published device @i was last read as, or 0: for a driver whose
 * handling of a mouse depends on how it is used. */
unsigned input_driver_pointer_read_as(unsigned i);

/* A driver with a touchscreen, with the mice, in its poll. For each of
 * @count places, at most 32: where the contact is in the window, as
 * VIDEO_POS_PACK; a bit in @present if there is a contact there at
 * all; a bit in @down if it is pressed. The three are separate: a
 * contact at 0,0 is a contact, and one that has lifted may keep its
 * place (@present without @down). */
/* Each touch's contact, as the touchscreen reports it, for touch @i
 * of the driver's pointer: @contacts as OVERLAY_CONTACT_PACK(major,
 * minor) in pixels, @angles its orientation in ten-thousandths of a
 * radian, 0 upright and positive clockwise. From the driver's poll;
 * none is had again until the next. For the overlay's D-pad and face
 * buttons (input/common/overlay_contact.h). */
/* @contacts and @angles are read where they are, and stay the driver's:
 * they must last until its next poll. */
void input_driver_publish_touch_contacts(const uint32_t *contacts,
      const int16_t *angles, unsigned count);
/* The frontend's own INPUT_TOUCHES_MAX places: a driver writes them at
 * its poll and publishes them, and nothing is copied. */
uint32_t *input_driver_touches_lend(void);
void input_driver_publish_touches(const uint32_t *pos, unsigned count,
      unsigned present, unsigned down);

#ifdef HAVE_VIDEO_WINDOWS
/* The same with each place's window, as for the devices. */
void input_driver_publish_window_touches(const uint32_t *pos,
      const input_video_window_t *windows, unsigned count,
      unsigned present, unsigned down);

/* The frontend's own INPUT_TOUCHES_MAX touch windows, lent as the
 * places are. */
input_video_window_t *input_driver_touch_windows_lend(void);

/* Touch @idx of those published in window @window (not 0) at this
 * poll: its place over that window's whole client area, as
 * RARCH_DEVICE_POINTER_SCREEN places one over the main window's, and
 * whether it is down. False when there is no such touch, or the window
 * has not shown (video_driver_window_shown()). App thread. */
bool input_driver_window_touch(unsigned window, unsigned idx,
      uint32_t *screen_pos, bool *down);

/* Screen window @window is gone: the buttons, motion and touches
 * published in it are let go until the next poll. App thread. */
void input_driver_release_window(unsigned window);
#endif

typedef struct input_pointer_view
{
   uint32_t mouse_pos;          /* RARCH_DEVICE_MOUSE_SCREEN, VIDEO_POS_PACK */
   uint32_t ptr_pos;            /* RETRO_DEVICE_POINTER */
   uint32_t scr_pos;            /* RARCH_DEVICE_POINTER_SCREEN */
   uint16_t flags;              /* enum input_pointer_view_flags */
} input_pointer_view_t;

#ifdef HAVE_OVERLAY
input_overlay_t *input_driver_editor_overlay(const char *path);
#endif
bool input_driver_additional_touch(unsigned device, uint32_t *pos, bool *has_pos);
const input_pointer_view_t *input_driver_pointer_view(void);

/* NULL for an unnamed slot. Otherwise writes the folded buttons and hats
 * to @held and returns INPUT_PAD_VIEW_AXES signed axes, borrowed from
 * this poll or written to @scratch. Consume before the next pad read. */
const int16_t *input_driver_pad_held(unsigned slot, uint32_t *held,
      int16_t scratch[INPUT_PAD_VIEW_AXES]);

/* A controller as the controller has it, for the capture of a bind:
 * each array that is given is filled - @buttons with whether each is
 * down, @axes with each axis's position, @hats with the directions
 * held OR-ed in. @poll polls the joypad drivers first. */
void input_driver_capture_pad(unsigned pad, bool poll,
      input_bits_t *buttons, unsigned num_buttons,
      int16_t *axes, unsigned num_axes,
      uint16_t *hats, unsigned num_hats);

/* The device drivers are polled and nothing else of a poll is done. */
void input_driver_poll_devices(void);

/* A controller's profile is looked up again, as if just connected. */
void input_driver_autoconfigure_pad(unsigned pad);

/* The RetroPad controls a user's controller and keys hold right now, as
 * bound and before remaps: a bit each for the sixteen buttons, then
 * for the sticks' eight directions (RARCH_ANALOG_LEFT_X_PLUS on).
 * Reads the devices; for the menu while it waits for a press. */
uint32_t input_driver_user_controls_bound(unsigned user);

void input_driver_init_platform(const char *joypad_name,
      input_driver_t **input, void **input_data);
#ifdef HAVE_SDL3
void input_driver_init_sdl3(const char *joypad_name,
      input_driver_t **input, void **input_data);
/* Whether the input driver in use is the SDL 3 one, which reads the
 * SDL window's event queue. For the code that pumps that queue. */
bool input_driver_is_sdl3(void);
#endif

/* Leaving the input driver running across a video driver restart: see
 * input_driver.c. */
void input_driver_keep_for_video_restart(bool restart, const void *video_data);
bool input_driver_take_kept(input_driver_t **input, void **input_data);
void input_driver_drop_kept(void);
void input_driver_restart_with_next_video_restart(void);

/* For the video driver: see input_driver.c. */
retro_time_t input_driver_get_poll_time(void);
uint32_t input_driver_get_flags(void);
input_driver_t *input_driver_get_current(void);
/* For the video driver's start-up, before the driver's init: the
 * window kind is not yet known and no input driver is current. */
void input_driver_video_init_begin(void);
void input_driver_free_with_video(const void *video_data);
/* Why the pointer is captured. It used to be one flag that about ten
 * places toggled or rewrote, each after looking at it, so what it
 * ended up as went by the order they ran in: leaving fullscreen let
 * go of a grab game focus still wanted, and game focus going off let
 * go of one the user had asked for.
 *
 * Now each of them holds or releases its own reason, and the pointer
 * is captured while any is held. INP_FLAG_GRAB_MOUSE_STATE is what
 * that comes to, and is only written by input_pointer_capture_apply().
 * The reasons are kept above the drivers, so a driver that restarts
 * has them applied to it again. */
enum input_capture_reason
{
   /* the hotkey, or a menu's entry */
   INPUT_CAPTURE_USER              = (1 << 0),
   /* "Automatic Mouse Grab", taken when the window gains focus */
   INPUT_CAPTURE_AUTO_FOCUS        = (1 << 1),
   INPUT_CAPTURE_GAME_FOCUS        = (1 << 2),
   /* exclusive fullscreen */
   INPUT_CAPTURE_FULLSCREEN        = (1 << 3),
   /* any fullscreen: this one hides the cursor and grabs nothing */
   INPUT_CAPTURE_FULLSCREEN_CURSOR = (1 << 4)
};

void input_pointer_capture_hold(unsigned reasons);
void input_pointer_capture_release(unsigned reasons);

/* What exclusive fullscreen adds, for the video mode there is now.
 * Nothing is applied: input_pointer_capture_apply() follows. */
void input_pointer_capture_set_fullscreen(bool fullscreen, bool exclusive);

/* The user's toggle: captured, every reason is let go; not captured,
 * the user's is held. False, and nothing changed, if the input driver
 * cannot grab. */
bool input_pointer_capture_toggle(void);

/* Makes the grab and the cursor what the reasons come to. @force is
 * for a driver that has just started and has been told nothing yet. */
void input_pointer_capture_apply(bool force);

/* The reasons held, for the tests. */
unsigned input_pointer_capture_reasons(void);

/* For a combination of RetroPad buttons that opens the menu: buttons
 * held on the overlay alone are taken out of @bits when the overlay
 * shown has a menu button of its own. A thumb resting on two overlay
 * buttons otherwise opens the menu by accident, on an overlay that
 * has a button for that anyway (issue #19472). An overlay with no
 * menu button is left alone: the combination is its only way in.
 * input_overlay_menu_combo_only() names those buttons, read in place;
 * the gate takes them out. */
uint16_t input_overlay_menu_combo_only(const input_bits_t *bits);
void input_driver_menu_combo_source_gate(input_bits_t *bits);

/* What kind of window a video driver put up, for the input driver that
 * goes with it. */
enum input_window_kind
{
   INPUT_WINDOW_OTHER = 0,
   /* a Windows window (or UWP, or Xbox): input_driver_init_windows() */
   INPUT_WINDOW_WINDOWS,
   /* an X11 window: input_driver_init_x11() */
   INPUT_WINDOW_X11,
   /* no window system - KMS/DRM, a Vulkan display:
    * input_driver_init_kms() */
   INPUT_WINDOW_KMS,
   /* a Wayland surface, whose seat's state the video context holds
    * and hands over (input_driver_video_window()):
    * input_driver_init_wayland() */
   INPUT_WINDOW_WAYLAND,
   /* an SDL 3 window: input_driver_init_sdl3() */
   INPUT_WINDOW_SDL3,
   /* an SDL 1.2 window: input_driver_init_sdl1() */
   INPUT_WINDOW_SDL1,
   /* a platform with one input driver of its own - a console,
    * Android, the web: input_driver_init_platform() */
   INPUT_WINDOW_PLATFORM
};

/* For a video driver's or a context's start-up: what kind of window it
 * made, so that the frontend starts the input driver that goes with
 * it. A video driver starts no input driver itself and is handed no
 * slots to put one in. @window_data is, for a window system whose
 * input state lives with the window in the video driver's own data
 * (Wayland), that state - what the input driver the frontend starts is
 * given; NULL otherwise. A driver that says nothing gets the input
 * driver the setting names, as ever. */
void input_driver_video_window(enum input_window_kind window,
      void *window_data);

/* Called once the video driver is up. If it brought an input driver of
 * its own, that is the input driver. Otherwise one is started here:
 * the one kept from before the restart; the one that goes with the
 * kind of window the video driver named
 * (input_driver_video_window()); failing those, the one the
 * setting names. */
bool video_driver_init_input(
      input_driver_t *tmp,
      settings_t *settings,
      bool verbosity_enabled);

bool input_driver_grab_mouse(void);

bool input_driver_ungrab_mouse(void);

/**
 * Get an enumerated list of all joypad driver names
 *
 * @return String listing of all joypad driver names, separated by '|'.
 **/
const char* config_get_joypad_driver_options(void);

/**
 * Initialize a joypad driver of name ident. If ident points to NULL or a
 * zero-length string, equivalent to calling input_joypad_init_first().
 *
 * @param ident  identifier of driver to initialize.
 * @param data   joypad state data pointer, which can be NULL and will be
 *               initialized by the new joypad driver, if one is found.
 *
 * @return The joypad driver if found, otherwise NULL.
 **/
const input_device_driver_t *input_joypad_init_driver(
      const char *ident, void *data);

/**
 * Registers a newly connected pad with RetroArch.
 *
 * @param port
 * Joystick number
 * @param driver
 * Handle for joypad driver handling joystick's input
 **/
void input_pad_connect(unsigned port, input_device_driver_t *driver);

/**
 * Called by drivers when keyboard events are fired. Interfaces with the global
 * driver struct and libretro callbacks.
 *
 * @param down
 * Was Keycode pressed down?
 * @param code
 * Keycode.
 * @param character
 * Character inputted.
 * @param mod
 * TODO/FIXME/???
 **/
void input_keyboard_event(bool down, unsigned code, uint32_t character,
      uint16_t mod, unsigned device);

/* Text an IME has committed, for the line being typed, from any thread:
 * input_keyboard_text_claim() gives room for INPUT_TEXT_SLOT_UNITS
 * units of UTF-16 (input_text_slots.h), or NULL if there is none just
 * now; the text is written there and handed over with
 * input_keyboard_text_commit(), as many units as were written - none
 * gives the room back. It goes in the line where the keys typed before
 * it went, in place of any composition shown there. */
uint16_t *input_keyboard_text_claim(unsigned *slot);
void input_keyboard_text_commit(unsigned slot, size_t units);

/* A key for the core's keyboard callback, on the frontend's thread,
 * after the frontend has had it. @replayed is set for a key a replay
 * gives back; while one plays, only those reach the core. */
void input_keyboard_event_core(bool down, unsigned code,
      uint32_t character, uint16_t mod, bool replayed);

/* Keyboard events reported from another thread wait for the poll in a
 * queue (see input_keyboard_event() in input_driver.c); this is how
 * many were dropped because it was full. */
unsigned input_driver_key_events_dropped(void);

input_driver_state_t *input_state_get_ptr(void);

/*************************************/
#ifdef HAVE_HID
/**
 * Get an enumerated list of all HID driver names
 *
 * @return String listing of all HID driver names, separated by '|'.
 **/
const char* config_get_hid_driver_options(void);

/**
 * Finds first suitable HID driver and initializes.
 *
 * @return HID driver if found, otherwise NULL.
 **/
const hid_driver_t *input_hid_init_first(void);

/* The device number a HID driver's pad in @slot is known by: the slot
 * itself where the HID driver is the joypad driver's, a number from
 * the shared pool where it is a source beside it; -1 when there is
 * none. Released when the pad goes. */
int input_driver_hid_claim(const void *hid_data, unsigned slot,
      const char *name, uint16_t vid, uint16_t pid);
int input_driver_hid_number(const void *hid_data, unsigned slot);
void input_driver_hid_release(const void *hid_data, unsigned slot);
/* Whether the HID driver runs beside another joypad driver, which sees
 * every pad Windows' own HID driver has: it takes only the pads nothing
 * else can reach. */
bool input_driver_hid_beside(const void *hid_data);
/* A test's source beside the joypad driver, in place of the platform's. */
void input_driver_beside_override(const hid_driver_t *drv);

/**
 * Get a pointer to the HID driver data structure
 *
 * @return Pointer to hid_data struct
 **/
void *hid_driver_get_data(void);

/**
 * This should be called after we've invoked free() on the HID driver; the
 * memory will have already been freed so we need to reset the pointer.
 */
void hid_driver_reset_data(void);

#endif /* HAVE_HID */
/*************************************/


/**
 * Set the name of the device in the specified port
 *
 * @param port
 * The port of the device to be assigned to
 */
void input_config_set_device_name(unsigned port, const char *name);

/**
 * Set the formatted "display name" of the device in the specified port
 *
 * @param port
 * The port of the device to be assigned to
 */
void input_config_set_device_display_name(unsigned port, const char *name);
/* A controller's own stick and trigger deadzones, from its profile
 * (each 0 to 0.95, or below 0 for none of its own), and what they are:
 * below 0 for none. */
void input_config_set_device_deadzones(unsigned port, float stick, float trigger);
float input_config_get_device_deadzone(unsigned port, unsigned which);
/* Each user port's deadzones worked out again from its controller's
 * own and the settings: called when any of those changes. */
void input_driver_deadzones_refresh(void);
void input_config_set_mouse_display_name(unsigned port, const char *name);

/* The mice, for the menu (Information > Input Information). A mouse is
 * numbered by its Mouse Index, which is the input driver's own index
 * and is not changed by any of this. A driver that knows more says it
 * here: @device is what tells one device on the desk from another,
 * the same for every part of it ("" if not known) - one mouse is
 * often two or three of the system's mice, and they are listed on
 * one line; @hidden is an index nothing on the desk is behind.
 * Cleared, names included, whenever an input driver starts. Main
 * thread. */
void input_config_clear_mouse_info(void);
void input_config_set_mouse_device(unsigned idx, const char *device,
      uint16_t vid, uint16_t pid, bool hidden);
/* Borrow MAX_INPUT_DEVICES records for a main-thread menu scan.
 * The driver may replace their contents when the device list changes. */
const input_mouse_info_t *input_config_get_mouse_info(void);
/* Whether Mouse Index offers this index. Where the input driver
 * lists its mice, the ones on the desk are offered - not an index
 * with no mouse, and not one the driver says to leave out (a keyboard
 * that can send pointer events, a mouse a program made). Under a
 * driver that names no mice every index is offered, as it always
 * was. */
bool input_config_mouse_offered(unsigned idx);
uint16_t input_config_get_mouse_vid(unsigned idx);
uint16_t input_config_get_mouse_pid(unsigned idx);

/* The keyboards the input driver can tell apart, for the menu
 * (Information > Input Information). A driver that lists its
 * keyboards clears the names and sets one for each, in its own order,
 * when it starts and whenever its list changes; a name that would be
 * empty is stored as "N/A". Under a driver that cannot tell keyboards
 * apart there are none. Main thread. */
void input_config_clear_keyboard_display_names(void);
void input_config_set_keyboard_display_name(unsigned idx, const char *name);
/* NULL if there is no keyboard at that index */
const char *input_config_get_keyboard_display_name(unsigned idx);
/* a listed keyboard's USB ids, where the driver knows them; both 0
 * where it does not */
void input_config_set_keyboard_ids(unsigned idx, uint16_t vid, uint16_t pid);
uint16_t input_config_get_keyboard_vid(unsigned idx);
uint16_t input_config_get_keyboard_pid(unsigned idx);

/**
 * Set the configuration name for the device in the specified port
 *
 * @param port
 * The port of the device to be assigned to
 * @param name
 * The name of the config to set.
 */
void input_config_set_device_config_name(unsigned port, const char *name);

/**
 * Set the joypad driver for the device in the specified port
 *
 * @param port
 * The port of the device to be assigned to
 * @param driver
 * The driver to set the given port to.
 */
void input_config_set_device_joypad_driver(unsigned port, const char *driver);

/**
 * Set the physical location of the device in the specified port
 *
 * A NULL or empty location clears the stored one, so that a port
 * whose device reports no location cannot inherit the location of
 * whatever occupied it before.
 *
 * @param port
 * The port of the device to be assigned to
 * @param phys
 * The physical location to set the given port to.
 */
void input_config_set_device_phys(unsigned port, const char *phys);

/* The identity of the controller in @port (input_pad_tag_ident()) and
 * its tag (input_pad_tag_text()): 0 and NULL for none. */
void input_config_set_device_ident(unsigned port, uint32_t ident,
      const char *tag);

/**
 * Set the vendor ID (vid) for the device in the specified port
 *
 * @param port
 * The port of the device to be assigned to
 * @param vid
 * The VID to set the given device port to.
 */
void input_config_set_device_vid(unsigned port, uint16_t vid);

/**
 * Set the pad ID (pid) for the device in the specified port
 *
 * @param port
 * The port of the device to be assigned to
 * @param pid
 * The PID to set the given device port to.
 */
void input_config_set_device_pid(unsigned port, uint16_t pid);

/**
 * Sets the autoconfigured flag for the device in the specified port
 *
 * @param port
 * The port of the device to be assigned to
 * @param autoconfigured
 * Whether or nor the device is configured automatically.
 */
void input_config_set_device_autoconfigured(unsigned port, bool autoconfigured);

/**
 * Sets the name index number for the device in the specified port
 *
 * @param port
 * The port of the device to be assigned to
 * @param name_index
 * The name index to set the device to use.
 */
void input_config_set_device_name_index(unsigned port, unsigned name_index);

/**
 * Sets the device type of the specified port
 *
 * @param port
 * The port of the device to be assigned to
 * @param id
 * The device type (RETRO_DEVICE_JOYPAD, RETRO_DEVICE_MOUSE, etc)
 */
void input_config_set_device(unsigned port, unsigned id);

/* Clear input_device_info */
void input_config_clear_device_name(unsigned port);
void input_config_clear_device_display_name(unsigned port);
void input_config_clear_device_config_name(unsigned port);
void input_config_clear_device_joypad_driver(unsigned port);

unsigned input_config_get_device_count(void);

/**
 * input_config_sanitize_joypad_indices:
 *
 * Puts a player whose pad index is out of range on an index no player
 * holds. Players sharing an index are left as they are.
 *
 * Returns true if the mapping had to be corrected.
 **/
bool input_config_sanitize_joypad_indices(void);

/* A port whose pad index a lower port also holds follows that port:
 * @leader gets, for each of the MAX_USERS ports, the lowest port on
 * its index. Code that moves controllers between ports moves only the
 * leaders and then calls input_config_follow_shared_ports(). Returns
 * how many ports follow another. */
unsigned input_config_shared_ports(uint8_t *leader);
void input_config_follow_shared_ports(const uint8_t *leader);

/* Whether @s, a device as reservations and Plays As name one, starts
 * with a hex "vid:pid" and then a space or its end: then @vid, @pid
 * and, where not NULL, @name (what follows the space) are set. */
bool input_config_parse_vid_pid(const char *s, unsigned long *vid,
      unsigned long *pid, const char **name);

/* Plays As: a controller's own player. MAX_USERS entries, each naming
 * a controller as a reservation does ("vid:pid name") with its player,
 * 0 for Auto; a connected controller takes the first entry naming it
 * that no other has taken. Main thread. */
/* The entry the controller in @slot took, or -1. */
int input_config_plays_as_entry(unsigned slot);
/* The controller in @slot's player: 0 Auto, else 1 and up. */
unsigned input_config_plays_as_player(unsigned slot);
/* Gives the controller in @slot player @player (0 Auto), taking an
 * entry for it if it has none. False, with nothing changed, when it
 * needs one and every entry is taken. */
bool input_config_plays_as_set(unsigned slot, unsigned player);
/* Entry @e's controller name, or NULL for a free entry; its player;
 * whether a connected controller has taken it; and its player set. */
const char *input_config_plays_as_entry_name(unsigned e);
unsigned input_config_plays_as_entry_player(unsigned e);
bool input_config_plays_as_entry_taken(unsigned e);
void input_config_plays_as_set_entry(unsigned e, unsigned player);
/* Whether any entry gives a player, within Max Users or past it, or a
 * headset controller is connected on Auto (player 1). */
bool input_config_plays_as_active(void);
/* Whether any entry gives a player within Max Users, or a headset
 * controller is connected on Auto (player 1). */
bool input_config_plays_as_any_player(void);
/* The player of a controller called @name, which has no vid:pid: the
 * first entry naming it, on Auto 1 for the headset's, else 0. */
unsigned input_config_plays_as_named(const char *name);
/* Moves on whenever an entry's controller or player may have: a cache
 * of input_config_plays_as_named() looks again when it does. */
unsigned input_config_plays_as_generation(void);
/* The controller in @slot takes its port: true when it was placed,
 * false for one the reservations place. Only a connect (@connect)
 * takes an entry, and one reported again keeps the entry it holds, so
 * a controller holding one never moves onto an unplugged twin's. */
bool input_config_plays_as_place(unsigned slot, bool connect);
/* Max Users has changed: @again gets, for each of the MAX_USERS slots,
 * whether its controller is placed again - one with no port below Max
 * Users now, one whose player was above Max Users when controllers
 * were last placed and is within it now, and the headset's. */
void input_config_plays_as_max_users_changed(uint8_t *again);
/* Into @players, by slot, each controller's player as it plays now, 0
 * for none: taken before a config reload, for
 * input_config_plays_as_reread(). */
void input_config_plays_as_players(uint8_t *players);
/* The entries and the ports were read again: @again gets, for each of
 * the MAX_USERS slots, whether its controller is placed again - all of
 * them where the reload read the configured ports over the moves, else
 * those whose player is not @before's and, where Max Users changed,
 * those with no port below it and the headset's; none with no player
 * in effect either side, or while the joypad driver reports them after
 * a restart. */
void input_config_plays_as_reread(const uint8_t *before, uint8_t *again);
/* The controller in @slot is gone. Its entry stays its own for the
 * session, until a connect takes it. */
void input_config_plays_as_release(unsigned slot);
/* The user whose player user @user's controller plays as: the one it
 * shares, else @user (also with no controller). */
unsigned input_config_user_player(unsigned user);
/* Where a controller plays, as the menu's rows show it. */
enum input_plays_as_where
{
   INPUT_PLAYS_AS_GONE = 0,
   INPUT_PLAYS_AS_NO_PORT,
   INPUT_PLAYS_AS_ABOVE_MAX_USERS,
   INPUT_PLAYS_AS_SHARING,
   INPUT_PLAYS_AS_OWN_PORT
};
/* Where the controller in @slot plays: into @player the player it
 * feeds, into @port the port its binds are on, both from 1, 0 for
 * none. */
enum input_plays_as_where input_config_plays_as_where(unsigned slot,
      unsigned *player, unsigned *port);
/* The lowest user below Max Users reading @slot, or MAX_USERS. */
unsigned input_config_slot_user(unsigned slot);
/* The controller in @slot's own button and axis for hotkey @id,
 * NO_BTN and AXIS_NONE where it has none; set, taking an entry for it
 * at its player if it has none (false when none is free); and hotkey
 * @id taken from every entry. */
void input_config_plays_as_hotkey(unsigned slot, unsigned id,
      uint16_t *joykey, uint32_t *joyaxis);
bool input_config_plays_as_set_hotkey(unsigned slot, unsigned id,
      uint16_t joykey, uint32_t joyaxis);
void input_config_plays_as_clear_hotkey(unsigned id);
/* Hotkey @id's own buttons on the connected controllers that have one,
 * each as MSG_INPUT_PLAYS_AS_OWN_BIND, into @s; the length written. */
size_t input_config_plays_as_hotkey_string(unsigned id, char *s,
      size_t len);
/* The slots of the controllers that fire the hotkeys (on the hotkey
 * port's core port), but user 1's own, as bits: a hotkey being bound
 * listens to these too. */
uint32_t input_config_hotkey_listen_slots(void);
/* The user the hotkeys are read on: user 1, or with Hotkeys Follow
 * Player 1 the first user on core port 1. */
unsigned input_config_hotkey_user(void);
/* Whether a pad's press binding hotkey @id is kept as the own bind of
 * the controller in @slot: it has one for @id already, or it fires
 * the hotkeys as neither user 1's pad nor the hotkey user's. False for
 * any id that is not a hotkey. */
bool input_config_hotkey_bind_own(unsigned slot, unsigned id);

unsigned *input_config_get_device_ptr(unsigned port);

unsigned input_config_get_device(unsigned port);

/* Get input_device_info */
const char *input_config_get_device_name(unsigned port);
const char *input_config_get_device_display_name(unsigned port);
const char *input_config_get_mouse_display_name(unsigned port);
const char *input_config_get_device_config_name(unsigned port);
const char *input_config_get_device_joypad_driver(unsigned port);
const char *input_config_get_device_phys(unsigned port);

/**
 * Retrieves the vendor id (vid) of a connected controller
 *
 * @param port
 * The port of the device
 *
 * @return the vendor id VID of the device
 */
uint16_t input_config_get_device_vid(unsigned port);

/**
 * Retrieves the pad id (pad) of a connected controller
 *
 * @param port
 * The port of the device
 *
 * @return the port id PID of the device
 */
uint16_t input_config_get_device_pid(unsigned port);

/**
 * Returns the value of the autoconfigured flag for the specified device
 *
 * @param port
 * The port of the device
 *
 * @return the autoconfigured flag
 */
bool input_config_get_device_autoconfigured(unsigned port);

/**
 * Get the name index number for the device in this port
 *
 * @param port
 * The port of the device
 *
 * @return the name index for this device
 */
unsigned input_config_get_device_name_index(unsigned port);

uint32_t input_config_get_device_ident(unsigned port);
const char *input_config_get_device_ident_tag(unsigned port);

/* The slots whose input_device_info_t.shown_tag is set, a bit each:
 * non-zero while two connected controllers show one name. Written only
 * by input_driver.c as they connect, go and change; a global so that
 * code run every frame tests it with one load. */
extern uint32_t input_devices_tagged;
#define INPUT_DEVICES_SHARE_NAME() (input_devices_tagged != 0)

/* After the name of the controller in @port when another connected one
 * shows the same name: " [9f2b7e]", its tag; " [9f2b7e #2]" when the
 * other's tag is the same, in identity order; " (#2)", its place among
 * those of that name, with no identity - unless @slot_shown, where the
 * row already numbers the slot and that is what tells them apart. ""
 * for a name of its own. Returns strlcpy()'s. */
size_t input_config_get_device_tag(unsigned port, bool slot_shown,
      char *s, size_t len);


/*****************************************************************************/

/**
 * Retrieve the device name char pointer.
 *
 * @deprecated input_config_get_device_name_ptr is required by linuxraw_joypad
 * and parport_joypad. These drivers should be refactored such that this
 * low-level access is not required.
 *
 * @param port
 * The port of the device
 *
 * @return a pointer to the device name on the specified port
 */
char *input_config_get_device_name_ptr(unsigned port);

/**
 * Get the size of the device name.
 *
 * @deprecated input_config_get_device_name_size is required by linuxraw_joypad
 * and parport_joypad. These drivers should be refactored such that this
 * low-level access is not required.
 *
 * @param port
 * The port of the device
 *
 * @return the size of the device name on the specified port
 */
size_t input_config_get_device_name_size(unsigned port);

unsigned input_driver_lightgun_id_convert(unsigned id);

/* The ports that read slot @a read slot @b, and the other way round,
 * for this run only: the config file keeps what the user set. */
void input_driver_exchange_ports(unsigned a, unsigned b);
/* Whether the ports are as runtime moves left them; and, written
 * directly since (a reserved device's placement), that they still are,
 * so the config file keeps what the user set. */
bool input_driver_ports_runtime(void);
void input_driver_ports_runtime_moved(void);
/* The menu gave @port another controller over runtime moves: the
 * config file keeps it, the moves stay runtime, and no driver restart
 * is owed for it. */
void input_driver_ports_user_set(unsigned port);

bool input_driver_pointer_is_offscreen(int16_t x, int16_t y);

bool input_driver_button_combo(
      unsigned mode,
      retro_time_t current_time,
      input_bits_t* p_input);

bool input_driver_find_driver(
      settings_t *settings,
      const char *prefix,
      bool verbosity_enabled);

void input_keyboard_line_append(
      struct input_keyboard_line *keyboard_line,
      const char *word, size_t len);

void input_keyboard_line_clear(input_driver_state_t *input_st);
void input_keyboard_line_free(input_driver_state_t *input_st);

#if defined(HAVE_COCOATOUCH) || defined(ANDROID)
bool input_keyboard_line_init_native(struct input_keyboard_line *line,
      const char *initial_text);
#endif

#ifdef ANDROID
/* Raise the system IME for a newly opened line if available. */
bool android_keyboard_start(struct input_keyboard_line *line,
      const char *label, const char *initial_text);
bool android_keyboard_active(void);
void android_keyboard_end(void);
#endif

/**
 * input_keyboard_start_line:
 * @userdata                 : Userdata.
 * @cb                       : Line complete callback function.
 *
 * Sets function pointer for keyboard line handle.
 *
 * The underlying buffer can be reallocated at any time
 * (or be NULL), but the pointer to it remains constant
 * throughout the objects lifetime.
 *
 * Returns: underlying buffer of the keyboard line.
 **/
const char **input_keyboard_start_line(
      void *userdata,
      struct input_keyboard_line *keyboard_line,
      input_keyboard_line_complete_t cb);

#if defined(HAVE_NETWORKING) && defined(HAVE_NETWORKGAMEPAD)
input_remote_t *input_driver_init_remote(
      settings_t *settings,
      unsigned num_active_users);

void input_remote_free(input_remote_t *handle, unsigned max_users);

/* For Information > Input Information: whether @user has a Network
 * RetroPad listening, the port it listens on, and the address of the
 * device last heard from it (@heard false while there has been none). */
bool input_remote_info(unsigned user, unsigned *port,
      uint32_t *address, bool *heard);
#endif

void input_game_focus_free(void);

/**
 * Converts a retro_keybind to a human-readable string, optionally allowing a
 * fallback auto_bind to be used as the source for the string.
 *
 * @param buf        A string which will be overwritten with the returned value
 * @param bind       A binding to convert to a string
 * @param auto_bind  A default binding which will be used after `bind`. Can be NULL.
 * @param show_auto  Whether a binding taken from `auto_bind` is tagged "(Auto)".
 * @param size       The maximum length that will be written to `buf`
 */
size_t input_config_get_bind_string(void *settings_data,
      char *s, const struct retro_keybind *bind,
      const struct retro_keybind *auto_bind,
      const struct input_bind_label *label,
      const struct input_bind_label *auto_label, bool show_auto,
      size_t len);

size_t input_config_get_bind_string_joyaxis(
      bool input_descriptor_label_show,
      char *s, const char *prefix,
      const struct retro_keybind *bind,
      const struct input_bind_label *label, size_t len);

size_t input_config_get_bind_string_joykey(
      bool input_descriptor_label_show,
      char *s, const char *prefix,
      const struct retro_keybind *bind,
      const struct input_bind_label *label, size_t len);

/* A bind's button and axis as the config file has them: "8", "h0up";
 * "+1", "-2"; "nul" for none. Read into @joykey or @joyaxis (false,
 * nothing changed, for an "h" with no hat number or direction, or an
 * axis with no sign, or a sign alone), or written into @s. */
bool input_config_parse_joykey(const char *s, uint16_t *joykey);
bool input_config_parse_joyaxis(const char *s, uint32_t *joyaxis);
void input_config_format_joykey(char *s, size_t len, uint16_t joykey);
void input_config_format_joyaxis(char *s, size_t len, uint32_t joyaxis);

bool input_key_pressed(int key, bool keyboard_pressed);

bool input_set_rumble_state(unsigned port,
      enum retro_rumble_effect effect, uint16_t strength);
/* By instance slot (core_instance.h); slot 0's is the function itself. */
extern const retro_set_rumble_state_t input_set_rumble_state_slot[];

/* The device registry (input_registry.h): which controllers there are
 * and which have been here before. It mirrors what the joypad drivers
 * report; nothing is assigned from it yet. Main thread only. */
const struct input_registry *input_driver_get_registry(void);

/* A joypad driver's connect or disconnect has been applied to @slot. */
void input_driver_registry_connect(unsigned slot, const char *provider,
      const char *name, const char *phys, uint16_t vid, uint16_t pid);
void input_driver_registry_disconnect(unsigned slot);

/* The joypad driver is about to start over and report its controllers
 * again. If it reports the ones it had, each goes back to the port it
 * was on. */
void input_driver_registry_restart(void);

/* Read controllers through a snapshot taken once a poll, in place of
 * calls into the joypad driver, whatever the driver. For the harness:
 * drivers are switched over one at a time as each is checked. */
void input_driver_set_snapshot_bridge(bool on);

/* The pad index to write to the config file for @port: what the user
 * configured, which is not what the setting holds while controllers
 * have been put back on their ports after a driver restart. */
unsigned input_config_get_saved_joypad_index(unsigned port);

/* Write the rumble strengths a core's calls left this frame. Main
 * thread, once the core has run. */
void input_driver_flush_rumble(void);

/* Stop every motor now and drop what was waiting to be written. */
void input_driver_stop_rumble(void);

bool input_set_rumble_gain(unsigned gain);

float input_get_sensor_state(unsigned port, unsigned id);

void input_sensor_start_rest_capture(void);

bool input_set_sensor_state(unsigned port,
      enum retro_sensor_action action, unsigned rate);

/* Core-facing sensor callbacks that track core enable/disable state */
bool input_core_set_sensor_state(unsigned port,
      enum retro_sensor_action action, unsigned rate);
float input_core_get_sensor_state(unsigned port, unsigned id);
/* By instance slot (core_instance.h); slot 0's is the function itself. */
extern const retro_set_sensor_state_t input_core_set_sensor_state_slot[];
extern const retro_sensor_get_input_t input_core_get_sensor_state_slot[];

void *input_driver_init_wrap(input_driver_t *input, const char *name);

const struct retro_keybind *input_config_get_bind_auto(unsigned port, unsigned id);

void input_config_reset_autoconfig_binds(unsigned port);

const input_sensor_map_t *input_config_get_sensor_map(unsigned port);

/* The configured binds, every user's, as their defaults. */
void input_config_reset_binds(void);
/* Every connected controller is forgotten, until the joypad driver
 * next starts and finds it again. */
void input_config_forget_controllers(void);

const char *joypad_driver_name(unsigned i);

void joypad_driver_reinit(void *data, const char *joypad_driver_name);

#ifdef HAVE_COMMAND
/* See command_generation in input_driver_state_t. */
unsigned input_driver_command_generation(void);

void input_driver_init_command(
      input_driver_state_t *input_st,
      settings_t *settings);

void input_driver_deinit_command(input_driver_state_t *input_st);

/* Remakes the command interfaces only if their settings changed, so
 * that they, and the replies they owe, outlive a content load. */
void input_driver_refresh_command(input_driver_state_t *input_st,
      settings_t *settings);
#endif

#ifdef HAVE_OVERLAY
void input_overlay_unload(void);
void input_overlay_reload_preset(void);

enum overlay_assignment_scope
{
   OVERLAY_ASSIGN_GAME, OVERLAY_ASSIGN_CORE, OVERLAY_ASSIGN_SYSTEM,
   OVERLAY_ASSIGN_COUNT
};

struct overlay_assignment_info
{
   char target[OVERLAY_ASSIGN_COUNT][256];
   char layout[OVERLAY_ASSIGN_COUNT][256];
   unsigned matching_scopes; /* Exact preset matches for the current context. */
};

bool input_overlay_assignments(struct overlay_assignment_info *info, const char *preset);
bool input_overlay_assign(unsigned scope, const char *preset);
const char *input_overlay_assigned(void);
/* Resolve gameplay independently of transient keyboard and remote pad modes. */
const char *input_overlay_gameplay_path(void);

void input_overlay_init(void);
bool input_overlay_button_style_changed(void);

void input_overlay_check_mouse_cursor(void);
#endif

#ifdef HAVE_BSV_MOVIE
void bsv_movie_frame_rewind(input_driver_state_t *input_st);

/* The replay is over: said by the code that reads it, which is handed
 * the replay and not the input state. */
void bsv_movie_set_end(void);
#ifdef HAVE_NETWORKING
bsv_movie_t *input_driver_netplay_bsv_recording(void);
void input_driver_netplay_bsv_stop(const char *reason, bool checkpoint_failed);
bool input_driver_netplay_bsv_take_checkpoint(void);
bool input_driver_netplay_bsv_next_frame(uint8_t **state, size_t *size,
      bool forced);
bool input_driver_bsv_stop_recording(void);
#endif
/* @checkpoint_interval and @checkpoint_deserialize are the two replay
 * settings, handed over by the run loop, which has them. */
void bsv_movie_next_frame(input_driver_state_t *input_st,
      unsigned checkpoint_interval, bool checkpoint_deserialize);
bool bsv_movie_read_next_events(bsv_movie_t *handle, replay_checkpoint_behavior checkpoint_behavior, bool end_movie_on_eof);
bool bsv_movie_reset_playback(bsv_movie_t *handle);
bool bsv_movie_reset_recording(bsv_movie_t *handle);
void bsv_movie_finish_rewind(input_driver_state_t *input_st);
void bsv_movie_deinit(input_driver_state_t *input_st);
void bsv_movie_deinit_full(input_driver_state_t *input_st);
void bsv_movie_enqueue(input_driver_state_t *input_st, bsv_movie_t *state, enum bsv_flags flags);
void bsv_movie_dequeue_next(input_driver_state_t *input_st);

bool movie_commit_checkpoint(input_driver_state_t *input_st);
bool movie_skip_to_prev_checkpoint(input_driver_state_t *input_st);
bool movie_skip_to_next_checkpoint(input_driver_state_t *input_st);
bool movie_seek_to_frame(input_driver_state_t *input_st, int64_t frame);
bool movie_start_playback(input_driver_state_t *input_st, char *path);
/* @cb, when this returns true, is told once playback has started:
 * task_data is the replay's identifier, as text, and error is set if it
 * did not start. */
bool movie_start_playback_notify(input_driver_state_t *input_st, char *path,
      retro_task_callback_t cb, void *user_data);

/* True while a playback-start task is pending, i.e. until its
 * callback has installed the replay handle. */
bool movie_playback_start_in_progress(void *data);
bool movie_start_record(input_driver_state_t *input_st, char *path);
/* As movie_start_playback_notify(), told once recording has started:
 * task_data is the replay's path. */
bool movie_start_record_notify(input_driver_state_t *input_st, char *path,
      retro_task_callback_t cb, void *user_data);
bool movie_stop_playback(input_driver_state_t *input_st);
bool movie_stop_record(input_driver_state_t *input_st);
bool movie_stop(input_driver_state_t *input_st);

size_t replay_get_serialize_size(input_driver_state_t *input_st);
bool replay_get_serialized_data(input_driver_state_t *input_st, void* buffer);
bool replay_set_serialized_data(input_driver_state_t *input_st,
      void *buffer, size_t len);
#endif

/**
 * input_poll:
 *
 * Input polling callback function.
 **/
void input_driver_poll(void);
void input_hold_frame_advance(hold_buttons_t *hold);

/**
 * input_state_wrapper:
 * @port                 : user number.
 * @device               : device identifier of user.
 * @idx                  : index value of user.
 * @id                   : identifier of key pressed by user.
 *
 * Input state callback function.
 *
 * Returns: Non-zero if the given key (identified by @id)
 * was pressed by the user (assigned to @port).
 **/
int16_t input_driver_state_wrapper(unsigned port, unsigned device,
      unsigned idx, unsigned id);

void input_driver_collect_system_input(input_driver_state_t *input_st,
      settings_t *settings, input_bits_t *current_bits);

/**
 * input_keyboard_event:
 * @down                     : Keycode was pressed down?
 * @code                     : Keycode.
 * @character                : Character inputted.
 * @mod                      : TODO/FIXME: ???
 *
 * Keyboard event utils. Called by drivers when keyboard events
 * are fired.
 * This interfaces with the global system driver struct
 * and libretro callbacks.
 **/
void input_keyboard_event(bool down, unsigned code,
      uint32_t character, uint16_t mod, unsigned device);

extern const unsigned input_config_bind_order[24];

extern input_device_driver_t *joypad_drivers[];
extern input_driver_t *input_drivers[];
#ifdef HAVE_HID
extern hid_driver_t *hid_drivers[];
#endif

extern input_driver_t input_android;
extern input_driver_t input_sdl1;
extern input_driver_t input_sdl2;
extern input_driver_t input_sdl3;
extern input_driver_t input_sdl_dingux;
extern input_driver_t input_dinput;
#if defined(HAVE_DINPUT) && defined(HAVE_THREADS) && !defined(_XBOX)
void dinput_warmup(void *unused);
#endif
extern input_driver_t input_win32;
extern input_driver_t input_x;
extern input_driver_t input_ps4;
extern input_driver_t input_ps3;
extern input_driver_t input_psp;
extern input_driver_t input_ps2;
extern input_driver_t input_ctr;
extern input_driver_t input_switch;
extern input_driver_t input_xenon360;
extern input_driver_t input_gx;
extern input_driver_t input_wiiu;
extern input_driver_t input_xinput;
extern input_driver_t input_uwp;
extern input_driver_t input_linuxraw;
extern input_driver_t input_udev;
extern input_driver_t input_cocoa;
extern input_driver_t input_qnx;
extern input_driver_t input_rwebinput;
extern input_driver_t input_dos;
extern input_driver_t input_winraw;
extern input_driver_t input_wayland;
extern input_driver_t input_test;

extern input_device_driver_t dinput_joypad;
extern input_device_driver_t winmm_joypad;
extern input_device_driver_t linuxraw_joypad;
extern input_device_driver_t parport_joypad;
extern input_device_driver_t udev_joypad;
extern input_device_driver_t xinput_joypad;
extern input_device_driver_t sdl1_joypad; /** SDL1. @see sdl1_joypad.c */
extern input_device_driver_t sdl2_joypad; /** SDL2. @see sdl2_joypad.c */
extern input_device_driver_t sdl_dingux_joypad;
extern input_device_driver_t sdl3_joypad; /** SDL3. @see sdl3_joypad.c */
extern input_device_driver_t ps4_joypad;
extern input_device_driver_t ps3_joypad;
extern input_device_driver_t psp_joypad;
extern input_device_driver_t ps2_joypad;
extern input_device_driver_t ctr_joypad;
extern input_device_driver_t switch_joypad;
extern input_device_driver_t xdk_joypad;
extern input_device_driver_t gx_joypad;
extern input_device_driver_t wiiu_joypad;
extern input_device_driver_t hid_joypad;
extern input_device_driver_t android_joypad;
extern input_device_driver_t qnx_joypad;
extern input_device_driver_t mfi_joypad;
extern input_device_driver_t dos_joypad;
extern input_device_driver_t rwebpad_joypad;
extern input_device_driver_t winraw_joypad;
extern input_device_driver_t test_joypad;

#ifdef HAVE_HID
extern hid_driver_t iohidmanager_hid;
extern hid_driver_t btstack_hid;
extern hid_driver_t libusb_hid;
extern hid_driver_t hidraw_hid;
extern hid_driver_t winusb_hid;
extern hid_driver_t wiiusb_hid;
extern hid_driver_t gekko_hid;
extern hid_driver_t wiiu_hid;
#endif /* HAVE_HID */

extern struct retro_keybind *input_config_binds[MAX_USERS];
extern struct retro_keybind *input_autoconf_binds[MAX_USERS];

/* What a port's mapping is made from - the users' binds, the binds a
 * pad's autoconfig profile gave it, which pad, mouse and kind of device
 * a port has, the remaps - is counted each time it changes. Anything
 * compiled from them keeps the count it was compiled at, and is made
 * again when the count has moved; nothing has to look at the binds to
 * know. A change that is not counted is a mapping that goes stale, so
 * the ways to change them are few and each counts:
 * - the calls below that hand out a bind to be written;
 * - the input code's own setters, and the configuration's loads;
 * - every frame the menu is open, which covers whatever the menu and
 *   its settings write through pointers they hold.
 * The frontend harness watches for a change the count missed. */
extern retro_atomic_int_t input_binds_generation;
void input_binds_kept_invalidate(void);

/* Entries: a hotkey or a command reached by buttons of the RetroPad
 * and a key held together, read from the configuration's input_combo_N
 * (see input_driver.c). Up to sixteen. */
#define INPUT_ENTRY_ROWS 16
/* Configuration names in menu order, combinations first, then macros. */
extern const char input_entry_keys[2][INPUT_ENTRY_ROWS][sizeof("input_combo_16")];

void input_entries_clear(void);
unsigned input_entries_count(void);
bool input_entry_add(unsigned number, const char *spec);
void input_entries_read(void *conf);
/* An entry by its number: taken out; and as the configuration writes
 * it (its length, 0 for none). input_entry_add() with a number there
 * is an entry of replaces that entry. */
bool input_entry_remove(unsigned number);
/* Entry @number's buttons set by holding them (see input_driver.c).
 * False if there is no such entry. */
bool input_entry_capture_start(unsigned number);
bool input_entry_capture_running(void);
unsigned input_entry_capture_seconds_left(void);
/* The buttons held on a row with no entry, once let go: true once. */
bool input_entry_capture_take_fresh(unsigned *number, unsigned *pad);
/* What an entry can be, | between them; what one is called in the
 * menu; an entry made of buttons and a target; an entry's target
 * changed; and what an entry's target is. */
size_t input_entry_targets(char *s, size_t len);
size_t input_entry_target_desc(const char *target, char *s, size_t len);
bool input_entry_set_from_pad(unsigned number, unsigned pad, const char *target);
bool input_entry_set_target(unsigned number, const char *target);
size_t input_entry_target(unsigned number, char *s, size_t len);
/* How long an entry's buttons must be held first, in tenths of a
 * second (0: at once); and set. */
unsigned input_entry_hold(unsigned number);
bool input_entry_set_hold(unsigned number, unsigned tenths);
unsigned input_entry_depth(unsigned number);
bool input_entry_set_depth(unsigned number, unsigned percent);
size_t input_entry_spec(unsigned number, char *s, size_t len);
/* The entries and macros written into a configuration to be saved. */
void input_entries_write(void *conf);
/* Those that differ from the ones @base has, into an override. */
void input_entries_write_changed(void *conf, void *base);

/* input_plays_as_device_N, input_plays_as_player_N and the entries'
 * own hotkeys, input_plays_as_<hotkey>_btn_N and _axis_N, N from 1:
 * the file's entries in place of the ones there are, and the ones
 * there are written, keys an entry has no value for taken out. */
void input_plays_as_read(void *conf);
void input_plays_as_write(void *conf);
/* A later file's entries over the ones there are, by controller, not
 * by number: the file gives a controller it names all its entries, in
 * its order, an Auto one with no hotkeys of its own taking it back to
 * Auto; one it does not name keeps its own. */
void input_plays_as_merge(void *conf);
/* After the reload of the config and its overrides: a controller keeps
 * or takes an entry it did not hold before the reload only where the
 * reload added it for its model, so never an unplugged twin's. */
void input_plays_as_hand_out(void);
/* A copy of the entries and the claims on them, put back after a load
 * made only to compare against, as the binds' copy is. NULL if there
 * is no memory for it. */
typedef struct input_plays_as_copy input_plays_as_copy_t;
input_plays_as_copy_t *input_plays_as_copy_new(void);
void input_plays_as_copy_restore(const input_plays_as_copy_t *copy);
void input_plays_as_copy_free(input_plays_as_copy_t *copy);
/* Into the override @conf, against the entries there are (the main
 * config's, between the load made to compare against and the
 * restore): all of each controller's entries in @copy where they
 * differ, and Auto for one with entries there and none in @copy. */
void input_plays_as_write_changed(void *conf,
      const input_plays_as_copy_t *copy);

/* The Plays As entries laid out as input_plays_as_write() writes them:
 * each model's in start order at its own entries' places, with an Auto
 * entry for an Auto pad ahead of another of its model. Called once the
 * main configuration is saved, so reading it again gives each its own. */
void input_plays_as_lay_out(void);

/* Macros: buttons of the RetroPad pressed for a user a step at a time,
 * a step lasting a number of the core's frames; read from the
 * configuration's input_macro_N and started by an entry, "macro_N" or
 * "macro_N@user" (see input_driver.c). Up to sixteen, of thirty-two
 * steps at most. */
void input_macros_clear(void);
unsigned input_macros_count(void);
bool input_macro_add(unsigned number, const char *spec);
/* A macro by its number: set, whether or not there was one; taken
 * out; and as the configuration writes it (its length, 0 for none). */
bool input_macro_set(unsigned number, const char *spec);
bool input_macro_remove(unsigned number);
size_t input_macro_spec(unsigned number, char *s, size_t len);
bool input_macro_start(unsigned number, unsigned user);
bool input_macro_playing(unsigned user);

/* A poll made with no frame of the core to follow it: @poll is called,
 * and what goes by the core's frames stands still for it. */
void input_driver_poll_between_frames(void (*poll)(void));

/* One of a user's controls is remapped to @remap. A remap is set
 * through here and not written into the settings directly: it is
 * counted as a change, which is what has the frontend look at the
 * remaps again. */
void input_config_set_remap_id(unsigned user, unsigned id, unsigned remap);

static INLINE void input_config_binds_changed(void)
{
   retro_atomic_fetch_add_int(&input_binds_generation, 1);
   /* what is kept by port and made from the binds is no longer
    * current: a port's keys, its resolved pads, its hotkey facts */
   input_binds_kept_invalidate();
}

static INLINE unsigned input_config_binds_generation(void)
{
   return (unsigned)retro_atomic_load_acquire_int(&input_binds_generation);
}

/* How everything outside input/ gets at a bind: a user's, and the one
 * a pad's autoconfig profile gave it. The arrays are the input code's
 * own, and how the binds are kept is its to change; a check holds that
 * nothing else names them (tools/input_state_grab_check.c). To read
 * one, these; to write one, the _edit calls, which count the change. */
static INLINE const struct retro_keybind *input_config_bind(
      unsigned user, unsigned id)
{
   return &input_config_binds[user][id];
}

static INLINE const struct retro_keybind *input_autoconf_bind(
      unsigned pad, unsigned id)
{
   return &input_autoconf_binds[pad][id];
}

/* What a user's bind starts as (never NULL), what a bind is called,
 * and a bind set to a default. See input_config_bind_def(). */
const struct retro_keybind_def *input_config_bind_def(
      unsigned user, unsigned id);
enum msg_hash_enums input_config_bind_label(unsigned id);
void input_config_bind_from_def(struct retro_keybind *bind,
      const struct retro_keybind_def *def);

/* Writable row access, profile resets and label edits for this user
 * and physical pad. Pass MAX_USERS for a keyboard without a profile. */
unsigned input_config_bind_edits(unsigned user, unsigned pad);

/* A bind to be written, now: counted as a change, and the row it is
 * in becomes the user's or the port's own if it was a shared one (see
 * input_config_binds in input_driver.c). Never NULL. Write through
 * these and not through the arrays, which may be pointing at a row
 * that is shared. */
struct retro_keybind *input_config_bind_edit(unsigned user, unsigned id);
struct retro_keybind *input_autoconf_bind_edit(unsigned pad, unsigned id);
/* Nothing is behind any bind of the controller on @port. */
void input_autoconf_binds_none(unsigned port);

/* Every user's binds, copied out to and back from @sets[MAX_USERS]. */
/* A copy of the configured binds: to compare the binds with, or to
 * put back. The configuration takes one before it loads the defaults
 * or an override over the binds, asks it for a user's bind, and has it
 * put back. What a copy is made of is the input file's business; it
 * was a table the size and shape of the binds', which the callers
 * allocated and indexed for themselves. */
typedef struct input_config_binds_copy input_config_binds_copy_t;

/* A copy of the binds as they are. NULL if there is no memory for it. */
input_config_binds_copy_t *input_config_binds_copy_new(void);
/* The copy is made again, of the binds as they are now. */
void input_config_binds_copy_take(input_config_binds_copy_t *copy);
/* @user's bind @id as the copy has it. */
const struct retro_keybind *input_config_binds_copy_bind(
      const input_config_binds_copy_t *copy, unsigned user, unsigned id);
/* The binds are made what the copy has: a change to every one. */
void input_config_binds_copy_restore(const input_config_binds_copy_t *copy);
void input_config_binds_copy_free(input_config_binds_copy_t *copy);
/* What a bind's button and its axis are called: a user's own bind,
 * and what the profile of the controller on a port calls it. Never
 * NULL; both names are NULL for a bind that is called nothing, which
 * is most. Good until the same user's or port's names are next
 * changed. */
const struct input_bind_label *input_config_bind_names(
      unsigned user, unsigned id);
const struct input_bind_label *input_autoconf_bind_names(
      unsigned port, unsigned id);
/* The profile's borrowed name for the physical button or signed axis,
 * including controls outside the RetroPad's sixteen. */
const char *input_autoconf_physical_label(unsigned port,
      const struct retro_keybind *bind);
/* A bind is given names. Each name @got has - a string from malloc() -
 * replaces the bind's and belongs to the input from here; a name it
 * has not leaves the bind's as it was. @got is left empty. */
void input_config_bind_names_take(unsigned user, unsigned id,
      struct input_bind_label *got);
void input_autoconf_bind_names_take(unsigned port, unsigned id,
      struct input_bind_label *got);
/* One of a user's binds is called nothing again. */
void input_config_bind_names_drop(unsigned user, unsigned id);
/* Nothing of what the controller on @port has is called anything. */
void input_autoconf_bind_names_free(unsigned port);

RETRO_END_DECLS

#endif /* __INPUT_DRIVER__H */
