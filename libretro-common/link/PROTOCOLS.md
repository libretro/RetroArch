# Link protocol ids

A link port attaches with a protocol id that names its wire
(`retro_link_attach_t` in libretro.h, which gives the naming rule and a
`RETRO_LINK_PROTOCOL_*` macro for each id below). The bus joins only ports
whose ids match exactly and never reads a payload, so every core that
attaches with an id sends and reads that id's payloads. The first core to ship
an id defines them, and later cores match it. A change to a payload format
takes a new id.

Each port attaches with the clock rate given here; where cores differ, each
gives its own. Repositories named RetroXR/... are on github.com, branch
`retroxr`, and the file named there is the definition.

| Id | System and port | Clock rate (Hz) | Defined in |
| --- | --- | --- | --- |
| `ethernet` | Ethernet II frames: PlayStation 2 Network Adapter, GameCube Broadband Adapter | PS2: 36864000; Dolphin: 486000000 (GameCube), 729000000 (Wii) | RetroXR/ps2 `pcsx2/DEV9/link_eth.cpp`; RetroXR/dolphin `Source/Core/DolphinLibretro/EthernetLink.cpp` |
| `gb-sio` | Game Boy and Game Boy Color serial port | 8388608 | Gambatte `libgambatte/libretro/link_serial.cpp`, below |
| `gba-joy` | Game Boy Advance link port in JOY Bus mode, the GameCube's GBA cable | mGBA: 16777216; Dolphin: 486000000 (GameCube), 729000000 (Wii) | RetroXR/mgba `src/platform/libretro/sio_netlink.c`; RetroXR/dolphin `Source/Core/DolphinLibretro/GBALink.cpp` |
| `gba-sio` | Game Boy Advance serial port | 16777216 | RetroXR/mgba `src/platform/libretro/sio_netlink.c` |
| `gbc-ir` | Game Boy Color infrared port | 8388608 | Gambatte `libgambatte/libretro/link_infrared.cpp`, below |
| `gg-ext` | Game Gear EXT port | 53693175 (NTSC), 53203424 (PAL) | RetroXR/Genesis-Plus-GX `libretro/gg_link.c` |
| `jag-uart` | Jaguar UART | 1000000000 | RetroXR/virtualjaguar-libretro `src/jerry/jlink_linkbus.c` |
| `lynx-comlynx` | Lynx ComLynx | 16000000 | RetroXR/beetle-lynx-libretro `mednafen/lynx/link.cpp` |
| `ngp-sio` | Neo Geo Pocket serial port | 6144000 | RetroXR/beetle-ngp-libretro `mednafen/ngp/link.c` |
| `ps2-ilink-1394` | PlayStation 2 i.LINK | 36864000 | RetroXR/ps2 `pcsx2/FW.cpp` |
| `psx-sio` | PlayStation serial port | 33868800 | RetroXR/pcsx_rearmed `frontend/sio1_netlink.c` |
| `saturn-sci` | Saturn Communication Connector | 1746818182 (NTSC), 1734687500 (PAL) | RetroXR/beetle-saturn-libretro `link_sci.c` |
| `vb-comm` | Virtual Boy link port | 20000000 | RetroXR/beetle-vb-libretro `mednafen/vb/comm.c` |
| `vmu-sio` | Dreamcast VMU serial port | 50000 | RetroXR/vemulator-libretro `main.cpp` |
| `ws-sio` | WonderSwan serial port | 3072000 | RetroXR/beetle-wswan-libretro `mednafen/wswan/comm.c` |

## gb-sio

Defined by Gambatte (libretro/gambatte-libretro#292). A bus joins two ports.
A tick is half a Game Boy CPU cycle at normal speed, 8388608 Hz.

Every message is 8 bytes, sent to every peer (`RETRO_LINK_BROADCAST`) and
stamped at the sender's promise. A message of another length is ignored.

| Byte | STATE | CLOCK |
| --- | --- | --- |
| 0 | 1 | 2 |
| 1 | The sender's index on the bus | The sender's index on the bus |
| 2 | SB if ARMED, else 0xFF | The byte the sender shifts out |
| 3 | Bit 0, ARMED: SC bit 7 is set and no transfer is running | Bit 1, FAST: the Game Boy Color's 262144 Hz rate |
| 4-7 | 0 | 0 |

A port sends STATE when byte 2 or 3 would change. The end on the internal
clock sends CLOCK as it starts a transfer and receives byte 2 of the peer's
last STATE. A peer that is ARMED once its clock reaches the CLOCK's stamp
receives that CLOCK's byte 2. A transfer lasts 8192 ticks, or 256 when FAST,
and a CLOCK not taken within that is dropped.

## gbc-ir

Defined by Gambatte (libretro/gambatte-libretro#292). A bus joins two ports.
Ticks are those of `gb-sio`.

The one message, LEVEL, is 8 bytes, sent to every peer when the sender's LED
(RP bit 0) changes. A message of another length or kind is ignored.

| Byte | LEVEL |
| --- | --- |
| 0 | 1 |
| 1 | The sender's index on the bus |
| 2 | Bit 0: the LED is on |
| 3-7 | 0 |

Every edge of a burst is stamped the same number of ticks after it happened,
and never before the sender's promise, so flashes keep their length. A port's
receiver sees light while its peer's LED is on.
