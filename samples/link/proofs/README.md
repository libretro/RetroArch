# Real-game proofs

The scenarios here run real cores, games and saves in the link harness.
Nothing in this folder is a ROM, a save or a core, and no scenario names a
file on any machine: every name a scenario uses is bound on the command
line. So they are not part of `make check`; each one is run with
`make proof`.

## Running a proof

1. Extract each ROM the proof names from your own copy, to a file of its
   own. The section for its system names the dump and its SHA-1.
2. Build the core with link support, and have ready any save the proof
   binds. The harness reads cores, ROMs and saves and never writes them:
   each console's save RAM is filled from a copy in its output folder.
3. From the repository root, bind each name the scenario uses, core, ROM
   and save alike, to an absolute path:

   ```sh
   make -C samples/link/harness proof \
      PROOF=$PWD/samples/link/proofs/<system>/<scenario>.scn \
      BIND='<name>=/abs/path/core_libretro.so <name>=/abs/path/game.rom'
   ```

   `PROOF` is an absolute path. Each `BIND` word, `NAME=FILE` with no
   spaces in it, binds one name.

`make proof` builds the harness, then runs the scenario six times, as
`make check` runs each scenario in `../scenarios/` (see `../README.md`), and
stops at the first run that fails; `PROOF_RUNS` makes only the runs it
names, of the six below, beginning with `first`, which the others are
compared with. The runs go to `proof/<scenario>/<run>/` under
`BUILD_DIR`, which is `samples/link/harness/build` unless you set it.

The six runs show:

- `first`: the scenario reaches its `end` line, every `expect` line holds,
  every bus count is the one the scenario expects and no core logs an error;
- `again`: a second run gives the same trace, frame by frame, so nothing
  outside the scenario, such as the host's clock, changes it;
- `reversed` and `shuffled`: the same trace when the consoles run in
  another order, so what they exchange does not depend on which runs first;
- `from`: a new process loads the state saved at the scenario's `save mid`
  line and continues the same trace, so a state holds the link as well as
  the game;
- `rewound`: the session that has run to the scenario's last frame loads
  that state, each core in place, and gives the same trace again from the
  `save mid` line, so, for a load at that frame, nothing of the session it
  replaces reaches the trace.

Right after the load, before any core runs, the `from` and `rewound` runs
save every core's state again. It must be the state the core loaded, and
saving it must not call `send_msg`, `recv_msg`, `peek`, `advance` or
`advance_multi` (`attach`, `detach` and `peers` on its own handle are not
checked): a person can load a state and save another while paused, and a
core whose load leaves something stale that only a save reads shows it
there.

The trace has, for each console and frame, a hash of its picture, its audio
and its save state, and each run's `messages.log`, the messages sent, must
match the first run's too. Each `checkpoint` line leaves `c<n>.png`, the
picture of each console, for a person to look at.

## Game Boy

The Game Boy proofs need Gambatte with support for the link interface,
which is not yet merged upstream. They run it built with link support
(`HAVE_NETWORK`, on by default on desktop platforms), with Game Link Mode
set to Link Cable on every console.

`gb/tetris.scn` binds `gambatte`, the core, and `tetris`, Tetris (World)
(Rev 1), whose `.gb` has the SHA-1
74591cc9501af93873f9a5d3eb12da12c0723bbc. Extract it from your copy of
the No-Intro zip; `bsdtar` also reads zips compressed with zstd, which
`unzip` may not:

```sh
bsdtar -xOf 'Tetris (World) (Rev 1).zip' 'Tetris (World) (Rev 1).gb' > tetris.gb
```

Two consoles play Tetris against each other over the cable. Both choose
2PLAYER on the title screen, console 0 presses START first and starts the
game, and then each moves its own pieces. `menu` shows both on the
two-player menu, `in_flight` the start of the game with messages in flight
on the cable, and `game` both fields in play. After `game` the cable is
pulled and plugged back in, then console 1 is reset.

```sh
make -C samples/link/harness proof \
   PROOF=$PWD/samples/link/proofs/gb/tetris.scn \
   BIND='gambatte=/abs/path/gambatte_libretro.so tetris=/abs/path/tetris.gb'
```

`gb/tetris_gbc.scn` binds `gambatte` and `tetrisdx`, Tetris DX (World)
(SGB Enhanced) (GB Compatible), whose `.gbc` has the SHA-1
7183bcb54dd35f3a07d8fe63339b768f13b8168d:

```sh
bsdtar -xOf 'Tetris DX (World) (SGB Enhanced) (GB Compatible).zip' \
   'Tetris DX (World) (SGB Enhanced) (GB Compatible).gbc' > tetrisdx.gbc
```

Two Game Boy Colors play Tetris DX against each other over the cable, with
their infrared ports joined as well, so each console has two ports on two
buses and advances both together. Each enters a player name, both choose
2PLAYER and go through the menus, and then each moves its own pieces.
`menu` shows both on the two-player menu, `in_flight` the game with
messages in flight on the cable, and `game` both fields in play. After
`game` the cable is pulled and plugged back in, then the infrared ports
are turned away from each other and back, then console 1 is reset. Tetris DX
sends nothing over the infrared port: the proof shows that port attached, on
its bus and advanced with the cable's.

```sh
make -C samples/link/harness proof \
   PROOF=$PWD/samples/link/proofs/gb/tetris_gbc.scn \
   BIND='gambatte=/abs/path/gambatte_libretro.so tetrisdx=/abs/path/tetrisdx.gbc'
```

`gb/infrared.scn` binds `gambatte` and `smbdx`, Super Mario Bros. Deluxe
(USA, Europe), whose `.gbc` has the SHA-1
f84f26f22751b58ed57bd332274e18131660729a:

```sh
bsdtar -xOf 'Super Mario Bros. Deluxe (USA, Europe).zip' \
   'Super Mario Bros. Deluxe (USA, Europe).gbc' > smbdx.gbc
```

Two Game Boy Colors trade their rankings over the infrared port, with the
cable plugged in as well. Each opens RECORDS and chooses Trade; console 0
presses A and sends its ranking, and console 1 answers with its own: 2920
changes of the LED each way, a message for each. The game runs the
processor at double speed and times the other console's flashes with its
own instructions, so the trade completes only if every change arrives as
far from the last as it was sent. `ready` shows both waiting to trade,
`in_flight` the trade with a change of console 0's LED in flight, `traded`
the merged ranking each console offers to keep, and `kept` the ranking
after both keep it. The `expect` lines read the second place of each
ranking: PEACH before the trade, the other console's LUIGI after it, in
work RAM and then in the save. After `kept` console 1 is reset.

```sh
make -C samples/link/harness proof \
   PROOF=$PWD/samples/link/proofs/gb/infrared.scn \
   BIND='gambatte=/abs/path/gambatte_libretro.so smbdx=/abs/path/smbdx.gbc'
```

`gb/infrared_in_step.scn` binds `gambatte` and `pinball`, Pokemon Pinball
(USA, Australia) (Rumble Version) (SGB Enhanced) (GB Compatible), whose
`.gbc` has the SHA-1 9402014d14969432142abfde728c6f1a10ee4dac:

```sh
bsdtar -xOf 'Pokemon Pinball (USA, Australia) (Rumble Version) (SGB Enhanced) (GB Compatible).zip' \
   'Pokemon Pinball (USA, Australia) (Rumble Version) (SGB Enhanced) (GB Compatible).gbc' > pinball.gbc
```

Two Game Boy Colors exchange their high scores over the infrared port.
Both take the same path to the high scores and choose SEND, console 0
thirty frames before console 1, so the two stay in step, frame for frame,
and each takes its interrupts at the moment the other does. Each calls out
until the other answers, and the one that answers has to catch the
caller's first flash before it ends, so the exchange completes only if a
flash arrives much less than its own length after it was sent. This game
runs the processor at normal speed, where `infrared.scn`'s runs it at
double speed. `menu` shows both on the SEND menu, `in_flight` the exchange
with a change of console 0's LED in flight, and `done` both back on the
high scores; after calling out with no answer the game shows the menu
again. The `expect` lines read the other console's first place as
received, and the game's own error byte: 0 after an exchange, 2 after no
answer.

```sh
make -C samples/link/harness proof \
   PROOF=$PWD/samples/link/proofs/gb/infrared_in_step.scn \
   BIND='gambatte=/abs/path/gambatte_libretro.so pinball=/abs/path/pinball.gbc'
```

## GameCube

The GameCube proofs need libretro Dolphin. In `gc/dolphin_gl.scn` it
draws with OpenGL, into a context the harness makes with no window, in a
harness built with `HAVE_EGL=1`; in `gc/dolphin_vulkan.scn` it draws with
Vulkan, on its own device, with a headless surface the harness makes, in a
harness built with `HAVE_VULKAN=1`. The two differ only in `render=` and
comments, so change both together. Both were run with the libretro
buildbot's Linux x86-64 build of 2026-09-24, whose `dolphin_libretro.so`
has the SHA-1 1615c4fcaf0e7c38ed1b4011c579bf4adb3275e6. Its strings name
commit 7c838eb171 of libretro/dolphin and the version "2606-393", which
that commit does not explain: `git describe` gives 2606-685 there.

Each scenario binds `dolphin`, the core; `disc`, The Legend of
Zelda: Four Swords Adventures (USA), game ID G4SE01, as an RVZ image whose
file (not the disc image inside it) has the SHA-1
580412779170d02daabd8ac43eff9815858d77fa; and `sys`, a folder holding
Dolphin's `dolphin-emu/Sys` folder, which the core reads and never writes.
The core writes its own files, `User/` among them, in each run's save
folder.

The console runs alone for 600 frames, with no input. `boot` shows the
opening animation, Link three times on a purple panel, and `late` the
title screen. Each scenario sets the options a run that repeats needs: the
emulated CPU on the thread that calls `retro_run`
(`dolphin_main_cpu_thread`), no on-screen messages, no cheats imported.

The game takes its clock from the host. Two lines in the `[Core]` section
of `Sys/GameSettings/G4S.ini` in your copy of the Sys folder start it at
2000-01-01 00:00 in every run; no core option reaches them:

```ini
[Core]
EnableCustomRTC = True
CustomRTCValue = 946684800
```

Even so, the S fields of two runs differ, in about 60 bytes of the state.
Most come from the host's clock: the header each memory card slot is given
at start-up, the game's copy of the header of the card in slot A, and the
clock's seconds since boot. One is a padding byte the core never sets. So
each scenario has the line `compare-fresh VA`: `again`, `reversed` and
`shuffled` must give the first run's pictures and audio frame for frame,
and their S fields are not compared.

Dolphin's own state load is not exact, so each proof is `first` and those
three, not `from` and `rewound`. With OpenGL, saved again right after a
load, the state is 90,112,695 bytes against the 92,291,908 loaded, and
differs first at byte 3,164,229. In a `from` run V then differs in the two
frames after the load, and A and S in every frame after it; the `rewound`
run fails the same way. `SaveTextureCacheToState = False` or `SlotA = 255`
(slot A empty) in the same ini file, `dolphin_dsp_hle` off and
`dolphin_call_back_audio_method` 1 or 2 change none of that. With Vulkan a
`from` run fails at the same byte and in the same frames. Dolphin builds
its machine in its first `retro_run` and loads nothing before it, so the
console has `warm=1`, which a `from` run needs to reach its load.

The core starts two threads that wait in `poll` for USB events, its own
`libusb thread` and libusb's `libusb_event`, though no port is set to the
GameCube controller adapter; the proof has no input.

With OpenGL the core logs the same 17 warnings in each run, all expected:
environment calls the harness does not answer (rumble, sensors,
microphone, controller info, input descriptors), no shared context for the
shader compiler's threads, the stack base of the cothread the core runs
on, and a `SYSCONF` backup that does not exist yet.

With Vulkan it logs 13 in each run: the same environment calls, stack base
and `SYSCONF` backup; one for each OpenGL context it asks for first
(OpenGL core, 3.0, and OpenGL ES 3.2, 3.1 and 3.0), which the harness
refuses, with a line of its own for each; and one for
`VK_KHR_get_physical_device_properties2`, an instance extension it asks
of the device and drops.

The Vulkan proof runs with `--vk-validate`, synchronization validation
included, and the layer reports nothing. The core asks for Vulkan 1.0 and
calls 1.1's `vkGetPhysicalDeviceProperties2`; as RetroArch does, the
harness makes the instance for 1.1.

`make proof` runs the OpenGL proof on Mesa's llvmpipe and the Vulkan one
on lavapipe, as they were made, unless `GPU_DRIVER=host` is given:

```sh
make -C samples/link/harness proof HAVE_EGL=1 \
   PROOF=$PWD/samples/link/proofs/gc/dolphin_gl.scn \
   PROOF_RUNS='first again reversed shuffled' \
   BIND='dolphin=/abs/path/dolphin_libretro.so disc=/abs/path/fsa.rvz sys=/abs/path/system'

make -C samples/link/harness proof HAVE_EGL=1 HAVE_VULKAN=1 \
   PROOF=$PWD/samples/link/proofs/gc/dolphin_vulkan.scn \
   PROOF_RUNS='first again reversed shuffled' PROOF_ARGS=--vk-validate \
   BIND='dolphin=/abs/path/dolphin_libretro.so disc=/abs/path/fsa.rvz sys=/abs/path/system'
```

`gc/fsa_gba_gl.scn` runs the same game, drawn as `gc/dolphin_gl.scn` draws
it, with a Game Boy Advance cabled to each of the GameCube's four
controller ports: consoles 1-4 run mGBA with no cartridge, from the BIOS.
As on the hardware, each GBA is its player's controller. FSA sends its GBA
client to all four over the JOY bus, and each console's input script
presses the buttons of that GBA. Player 1 makes a file on the memory card
in slot A, which the core keeps in the run's save folder, starts a
four-player Hyrulean Adventure and presses A through the story; then each
player walks their Link about the first level. `upload` shows the four
GBAs running the client, whose boot mode byte the `expect` lines read,
`title` the title screen, and `play` the four Links in the first level.

Neither core's link support is merged upstream. The proof binds
`dolphin`, built from the `link-109` branch of Davey-Hughes/dolphin
(https://github.com/Davey-Hughes/dolphin), and `mgba`, built from the
`link-joy` branch of Davey-Hughes/mgba
(https://github.com/Davey-Hughes/mgba), each from the root of its
checkout:

```sh
cmake -S . -B build -G Ninja -DLIBRETRO=ON -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build --target dolphin_libretro
```

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
   -DBUILD_LIBRETRO=ON -DBUILD_QT=OFF -DBUILD_SDL=OFF -DSKIP_LIBRARY=ON \
   -DUSE_DISCORD_RPC=OFF -DUSE_ZLIB=OFF -DUSE_PNG=OFF -DUSE_LIBZIP=OFF \
   -DUSE_MINIZIP=OFF -DUSE_LZMA=OFF -DUSE_SQLITE3=OFF -DUSE_ELF=OFF \
   -DUSE_FFMPEG=OFF -DUSE_EPOXY=OFF -DUSE_LUA=OFF -DUSE_EDITLINE=OFF
cmake --build build --target mgba_libretro
```

`disc` and `sys` are bound as for `gc/dolphin_gl.scn`, and the `sys`
folder also holds the Game Boy Advance BIOS, `gba_bios.bin`, whose SHA-1
is 300c20df6731a33952ded8c436f7f186d25d3492. A run is 26,560 frames, most
of them the story, and takes about a quarter of an hour on llvmpipe, more
than the watchdog's 600 s, so the line raises its limit:

```sh
make -C samples/link/harness proof HAVE_EGL=1 PROOF_RUN_LIMIT=2400 \
   PROOF=$PWD/samples/link/proofs/gc/fsa_gba_gl.scn \
   PROOF_RUNS='first again reversed shuffled' \
   BIND='dolphin=/abs/path/dolphin_libretro.so mgba=/abs/path/mgba_libretro.so disc=/abs/path/fsa.rvz sys=/abs/path/system'
```

This build of Dolphin logs 7 warnings in each run: the five environment
calls, the stack base and the `SYSCONF` backup. At unload it logs its link
counters; here the line is information, which the harness prints only with
`--log-info` (`PROOF_ARGS=--log-info`). `late_calls` counts the link calls
made after the frame's end tick that would need the bus: a tick, an
advance, or a wait for a GBA's reply that would have to advance. It is 0;
any other count makes the line an error, which fails the run.
`fields_off_span` and `waits_short`, both 0, make it a warning when they
are not. `waits_deferred`, `held_sends` and `overrun_takes` are
information, 0 here: the waits for a GBA's reply due past the frame's end,
which the GameCube makes again in the next frame, and the commands and the
reads of the block the GameCube's CPU finishes after the frame's end.
Those commands go out at the next frame's start, stamped with the ticks
they were made at.

Dolphin runs single core while linked: at `enabled`, the default,
`dolphin_main_cpu_thread` keeps the emulated CPU on the thread that calls
`retro_run` whenever the frontend gives the core a link interface, as this
harness does for every console. Dual core is slower there. On a Steam Deck,
Four Swords Adventures with four GBAs at 1x takes 20.80 ms a frame in
single core and 29.87 ms in dual core, the medians of five runs each, which
span at most 0.18 ms; alone, dual core is 1.04 ms a frame slower. `always`
keeps dual core while linked.

`gc/fsa_gba_gl_dual.scn` is `gc/fsa_gba_gl.scn` with the same inputs and
Dolphin in dual core, set to `always`: the emulated CPU runs on a thread of
its own, which hands each link call it makes to the thread that calls
`retro_run`, and that thread makes it on the bus. Dual core does not
repeat, since the CPU and GPU threads race, so no run is compared with
another: the proof is one `first` run of `make proof` and one rewound run
made with the harness itself. In `first`, as in single core, the `expect`
lines hold, `upload` shows the four GBAs running the client, `play` shows
the four Links in the first level, no core logs an error and the bus counts
nothing; and no video, audio or input callback comes from a thread of
Dolphin's own, nor a link call while a console runs, either of which would
fail the run. Dolphin logs 6 warnings: the five environment calls and the
`SYSCONF` backup, which comes from its CPU thread. The counters line is as
above, with `late_calls` 0; `held_sends` counts a few commands here, made
in the block the CPU thread finishes after the frame's end. At unload
Dolphin also logs, as information, its hand-overs, how long its CPU thread
waited for them and how long the `retro_run` thread spent making them.

```sh
make -C samples/link/harness proof HAVE_EGL=1 PROOF_RUN_LIMIT=2400 \
   PROOF=$PWD/samples/link/proofs/gc/fsa_gba_gl_dual.scn \
   PROOF_RUNS=first PROOF_ARGS=--log-info \
   BIND='dolphin=/abs/path/dolphin_libretro.so mgba=/abs/path/mgba_libretro.so disc=/abs/path/fsa.rvz sys=/abs/path/system'
```

`make proof`'s own `rewound` run compares its trace with `first`'s, so
this proof's rewound run is made with the harness (`../README.md`). It
runs the scenario to its end, loads the state `first` saved at 26000, and
runs to the end again. It reaches the end with the bus counts and
Dolphin's counters as in `first`, and exits 1 on one line only, as a load
does in single core: console 0's state, saved again right after the load,
differs from the one it loaded.

```sh
proof=$PWD/samples/link/harness/build/proof/fsa_gba_gl_dual
env -u DISPLAY -u WAYLAND_DISPLAY LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe \
   samples/link/harness/build/link_harness \
   --scenario $PWD/samples/link/proofs/gc/fsa_gba_gl_dual.scn \
   --path dolphin=/abs/path/dolphin_libretro.so \
   --path mgba=/abs/path/mgba_libretro.so \
   --path disc=/abs/path/fsa.rvz --path sys=/abs/path/system \
   --require-renderer llvmpipe --log-info \
   --rewind $proof/first/mid.state --out $proof/rewound
```

## PlayStation

The PlayStation proof needs Beetle PSX HW with the serial port and the
link cable (`mednafen/psx/sio.c`, protocol `psx-sio`), run with the
software renderer.

`psx/rrr.scn` binds `beetle`, the core; `rrr`, the cue sheet of Ridge
Racer Revolution (USA), whose Track 01 `.bin` has the SHA-1
8d13342e1d203075159a2f5cea141c38dafd1b74 and whose `.cue` has the SHA-1
d2cf2a6d4e281c857d254cf7c21609c1a1633327, with its 20 tracks beside it;
and `sys`, a folder holding `scph5501.bin`, SHA-1
0555c6fae8906f3f09baf5988f00e55f88e9f30b, the BIOS the core takes for an
NTSC-U disc.

The two consoles boot together, through the BIOS and the game played
while it loads, and talk over the cable from the title on, some 30 bytes
a frame each way. `menu` shows the title with 2P LINK GAME, which the game offers
only once the other end has answered; `entry` the entry, console 0
waiting for the other and console 1 asked to press START, both counting
down together; `setup` the race setup on both; `race` the race, console 0
first and console 1 second, each showing the other's car. The save
is taken in the race, with bytes on the wire.

## Saturn

The Saturn proof needs Beetle Saturn with the Link Cable
(`beetle_saturn_link_cable`, on by default), the Japanese Daytona USA Circuit
Edition, whose `LINK BATTLE` the western Championship Circuit Edition lacks,
and a Saturn BIOS. `saturn/daytona_link.scn` binds `saturn`, the core;
`daytona`, Daytona USA - Circuit Edition (Japan), the Redump dump's `.cue`
with its 31 tracks beside it, the `.cue` having the SHA-1
e6e0664da40e7b1a86d651f0ec571bcf9974afa6; and `sys`, a folder holding the
BIOS as `sega_101.bin`. No name may hold a space, so bind a link to the
`.cue` if its name has one.

Two consoles go through the title screen to the main menu and choose LINK
BATTLE, console 1 ninety frames after console 0, as two players do: with
both choosing on the same frame the two call out on the same cycle and
neither answers. Console 1 finds console 0 waiting, and both go through
course, car, delay time, laps and slow car boost together, then race: each
holds the accelerator (B) and taps left through the turns, and both finish
the first lap, the cable busy every other frame. `wait` shows console 0
waiting for a challenger, `cars` the car select shared by both, and
`racing`, `race`, `late` and `lap2` the race from each car. The game sends its packets early in each frame and
every one lands inside it, so no message is in flight at a frame edge.

```sh
make -C samples/link/harness proof \
   PROOF=$PWD/samples/link/proofs/saturn/daytona_link.scn \
   BIND='saturn=/abs/path/mednafen_saturn_libretro.so daytona=/abs/path/daytona_ce.cue sys=/abs/path/system'
```
