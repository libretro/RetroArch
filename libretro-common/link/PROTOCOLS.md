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
| `doom-net` | Doom engine games (Doom, Doom II, Heretic, Hexen): a lockstep game between consoles running the same game | 249512155200, which every frame rate the core offers divides | libretro/libretro-prboom `src/d_link.c`, below |
| `ethernet` | Ethernet II frames: PlayStation 2 Network Adapter, GameCube Broadband Adapter | PS2: 36864000; Dolphin: 486000000 (GameCube), 729000000 (Wii) | RetroXR/ps2 `pcsx2/DEV9/link_eth.cpp`; RetroXR/dolphin `Source/Core/DolphinLibretro/EthernetLink.cpp` |
| `gb-sio` | Game Boy and Game Boy Color serial port | 8388608 | Gambatte `libgambatte/libretro/link_serial.cpp`, below |
| `gba-joy` | Game Boy Advance link port in JOY Bus mode, the GameCube's GBA cable | mGBA: 16777216; Dolphin: 486000000 (GameCube), 729000000 (Wii) | RetroXR/mgba `src/platform/libretro/sio_netlink.c`; RetroXR/dolphin `Source/Core/DolphinLibretro/GBALink.cpp`, below |
| `gba-rfu` | Game Boy Advance Wireless Adapter | 16777216 | libretro/gpsp `rfu.c`, below |
| `gba-sio` | Game Boy Advance serial port | 16777216 | RetroXR/mgba `src/platform/libretro/sio_netlink.c` |
| `gbc-ir` | Game Boy Color infrared port | 8388608 | Gambatte `libgambatte/libretro/link_infrared.cpp`, below |
| `gg-ext` | Game Gear EXT port | 53693175 (NTSC), 53203424 (PAL) | RetroXR/Genesis-Plus-GX `libretro/gg_link.c` |
| `jag-uart` | Jaguar UART | 1000000000 | RetroXR/virtualjaguar-libretro `src/jerry/jlink_linkbus.c` |
| `lynx-comlynx` | Lynx ComLynx | 16000000 | RetroXR/beetle-lynx-libretro `mednafen/lynx/link.cpp` |
| `ngp-sio` | Neo Geo Pocket serial port | 6144000 | RetroXR/beetle-ngp-libretro `mednafen/ngp/link.c` |
| `ps2-ilink-1394` | PlayStation 2 i.LINK | 36864000 | RetroXR/ps2 `pcsx2/FW.cpp`; libretro/parallel-ps2 `pcsx2/FireWire/fw_cable.c`, below |
| `psp-adhoc` | PlayStation Portable wireless LAN in ad hoc mode | 60000000 | libretro-fork/parallel-psp `libretro/libretro_link.c` and `Core/HLE/adhoc_link.c`, below |
| `psx-sio` | PlayStation serial port | 33868800 | RetroXR/pcsx_rearmed `frontend/sio1_netlink.c` |
| `quake-dgram` | Quake's network datagrams between consoles running the game, in place of a LAN | The console's frame rate | TyrQuake `common/net_link.c`, below |
| `quake3-net` | Quake III Arena engine: its network | 1000 a frame: 60000 at 60 frames per second | libretro/vitaquake3 `code/libretro/net_link.c`, below |
| `saturn-sci` | Saturn Communication Connector | 1746818182 (NTSC), 1734687500 (PAL) | RetroXR/beetle-saturn-libretro `link_sci.c` |
| `vb-comm` | Virtual Boy link port | 20000000 | RetroXR/beetle-vb-libretro `mednafen/vb/comm.c` |
| `vmu-sio` | Dreamcast VMU serial port | 50000 | RetroXR/vemulator-libretro `main.cpp` |
| `ws-sio` | WonderSwan serial port | 3072000 | RetroXR/beetle-wswan-libretro `mednafen/wswan/comm.c` |

## doom-net

Defined by PrBoom (libretro/libretro-prboom, `src/d_link.c`). The port is a
shared medium (`RETRO_LINK_PORT_SHARED_MEDIUM`): a bus joins up to four
consoles that run the core. A frame of the console that owns the port is its
clock rate divided by its frame rate, a whole number of ticks.

Every message goes to every peer (`RETRO_LINK_BROADCAST`) and starts with the
same 8 bytes. Numbers of more than one byte are little-endian. A message of
another length than its kind's is ignored, and so is one of another version,
whose sender is shown as a console that cannot be played with.

| Byte | |
| --- | --- |
| 0-1 | `D`, `L` |
| 2 | The version, 1 |
| 3 | The kind, below |
| 4-5 | The number of the game the message belongs to, which its START gave. A HELLO's is not read |
| 6 | ACK: the answer. 0 in every other kind |
| 7 | ACK: in Hexen, the class the sender plays, 1 to 3. 0 otherwise |

| Kind | | Length | After the header |
| --- | --- | --- | --- |
| 1 | HELLO | 16 | The checksum of the sender's WADs (4 bytes); what it is doing: 0 in a game of its own, 1 ready for a link game, 2 in one; 3 bytes of 0 |
| 2 | START | 20 | The checksum (4); the mode, 0 cooperative or 1 deathmatch; the skill, from 0; the episode; the map; the number of players; in Hexen the sender's class, 0 otherwise; 2 bytes of 0 |
| 3 | ACK | 8 | Nothing. The answer is 0 to play, 1 for other WADs, 2 for a console that is busy, 3 for a start it cannot play |
| 4 | GO | 76 | The compatibility level; in Hexen every player's class, two bits each from player 0 in the low bits, 0 otherwise; 2 bytes of 0; the game's 64 option bytes as a PrBoom demo header has them |
| 5 | ABORT | 8 | Nothing: the start is off |
| 6 | CMD | 30 | The tic the command is for (4); the last tic the sender played (4), 0xFFFFFFFF before the first, and a hash of its state after it (4); the command: forward, side, turn (2), 2 bytes of 0, chat, buttons, and Raven's artifact and look/fly bytes |
| 7 | BYE | 8 | Nothing: the sender has left the game |
| 8 | DESYNC | 8 | Nothing: the sender's state hash differed from a peer's, and it has left |

A console sends a HELLO every 8 frames. Its player number is its index on the
bus, so a change in the bus's membership ends a game. The console that sends
a START hosts: every peer answers with an ACK, and when all have answered 0
the host sends the GO and every console begins the same game at tic 0. Of two
STARTs that cross, the one from the lower index goes ahead.

In a game each console sends one CMD for each tic, in order, and plays a tic
only when it has every player's command for it. A console kept from a tic
for five seconds of frames ends the game.

Everything a frame sends is stamped at the end of that frame, and the port
promises a frame ahead, so a message takes one frame to arrive and no advance
waits for a peer of the same frame rate.

## gb-sio

Defined by Gambatte (libretro/gambatte-libretro#292). A bus joins two ports.
A tick is half a Game Boy CPU cycle at normal speed, 8388608 Hz.

Every message is 8 bytes, sent to every peer (`RETRO_LINK_BROADCAST`). A
message of another length or kind is ignored.

| Byte | STATE | CLOCK | REPLY |
| --- | --- | --- | --- |
| 0 | 1 | 2 | 3 |
| 1 | The sender's index on the bus | The sender's index on the bus | The sender's index on the bus |
| 2 | 0 | The byte the sender shifts out | The byte the sender shifts out |
| 3 | Bit 0, ARMED: SC bit 7 is set and no transfer is running | Bit 1, FAST: the Game Boy Color's 262144 Hz rate | 0 |
| 4 | 0 | A sequence number | The sequence number of the CLOCK answered |
| 5-6 | 0 | Ticks from the stamp to the end of the sender's transfer, little-endian | 0 |
| 7 | 0 | 0 | 0 |

A port sends STATE when ARMED changes. The end on the internal clock sends
CLOCK as it starts a transfer. Its transfer ends at the CLOCK's landing tick
plus bytes 5-6. A peer that is ARMED when the CLOCK lands sends REPLY with
its own byte and takes the CLOCK's, if the REPLY's stamp is more than 8
ticks before that end; otherwise it takes no part. The clocking end shifts
in the byte of a REPLY that answers its CLOCK and lands before its transfer
ends, and 0xFF if none does.

## gba-joy

Defined by RetroXR's mGBA and Dolphin, in the files the table names. A bus
joins two ports: a GameCube controller port and a Game Boy Advance's link
port. The GameCube's port counts its CPU's ticks, and the Game Boy
Advance's port its CPU's cycles, 16777216 Hz.

Every message is 12 bytes, sent to every peer (`RETRO_LINK_BROADCAST`). The
GameCube sends CMD, and the Game Boy Advance answers each with one REPLY.
The Game Boy Advance's port sets `RETRO_LINK_PORT_REPLY_ONLY`: it sends only
REPLYs, each to the GameCube and stamped at or after the landing tick of the
CMD it answers. A message of another length or kind is ignored.

| Byte | CMD | REPLY |
| --- | --- | --- |
| 0 | 6 | 7 |
| 1 | 0 | The sender's index on the bus |
| 2-3 | 0 | 0 |
| 4 | The command: 0xFF RESET, 0x00 STATUS, 0x14 READ, 0x15 WRITE | The number of reply bytes, 0-5 |
| 5-9 | WRITE's four data bytes, then 0; 0 for another command | The reply bytes, then 0 |
| 10-11 | 0 | 0 |

The times and promises below are the rules the `link-joy` branch of
Davey-Hughes/mgba and the `link-109` branch of Davey-Hughes/dolphin keep,
proved with Dolphin in single core and in dual core on a GameCube, its port
at 486000000 Hz. They are offered to RetroXR's ports; RetroXR's Dolphin
stamps a CMD, and promises, a microsecond and a tick past its local tick.

The GameCube sends at 200000 bit/s and ends with a 6.5 us stop bit; the Game
Boy Advance sends at 250000 bit/s and ends with a 14 us stop bit. In a time
below, a side's bytes together are one term and its stop bit another, and
each term is rounded down on its own, on the clock it is counted in.

- A CMD is stamped where it has crossed the wire: the transfer's start on the
  GameCube, plus the GameCube's bytes and its stop bit.
- A REPLY is stamped at the CMD's landing tick, as `recv_msg` gives it, plus
  the Game Boy Advance's bytes and its stop bit on the Game Boy Advance's
  clock. A command it does not know gets 0 bytes, 770 cycles after the
  landing.
- The GameCube reads at the transfer's start plus the whole transfer: both
  sides' bytes and both stop bits. It takes the REPLY that has landed by then,
  and drops one that landed before the transfer's start. For a command the
  Game Boy Advance does not know, it reads at the start plus 29403 ticks, and
  the empty REPLY lands at the start plus 44904 or later, after the read.

| Command | GameCube bytes | Game Boy Advance bytes | CMD stamp, ticks after the start | REPLY stamp, cycles after the landing | Read, ticks after the start |
| --- | --- | --- | --- | --- | --- |
| RESET, STATUS | 1 | 3 | 22599 | 1844 | 76059 |
| READ | 1 | 5 | 22599 | 2918 | 107163 |
| WRITE | 5 | 1 | 100359 | 770 | 122715 |

A REPLY to one of these then lands at least 6 ticks before the read. Rounding
a sum once instead adds a cycle, about 29 ticks, and some land after it.

The GameCube's port promises its local tick plus 22599, the soonest CMD
stamp: no transfer starts before its local tick. The Game Boy Advance's
port promises 770 cycles, the shortest REPLY, past the earlier of the port's
latest grant (its local tick while the grant is unbounded) and the landing
of the first CMD it holds unanswered, and never less than its last promise.

## gba-rfu

Defined by gpSP (libretro/gpsp, `rfu.c`). The port is a shared medium
(`RETRO_LINK_PORT_SHARED_MEDIUM`): a bus joins up to 32 Game Boy Advances
with a Wireless Adapter. A frame is 280896 ticks.

It carries what the adapters tell each other, not radio frames. An adapter
that hosts is found by its broadcasts, and up to four clients connect to it,
each in a slot, 0 to 3. A device ID is the 16 bit number a program sees: the
host makes one for itself and one for each client it accepts.

Every message goes to every peer (`RETRO_LINK_BROADCAST`) and starts with the
same 12 bytes. Numbers are big-endian. An adapter ignores a message for
another address, and one of another kind.

| Byte | |
| --- | --- |
| 0-1 | The sender's address |
| 2-3 | The receiver's, or 0xFFFF for every adapter |
| 4-7 | The kind, below |
| 8-11 | A word, below |

An adapter makes its address the first time it sends: any number but 0 and
0xFFFF, its low five bits the port's index on the bus, so that consoles that
run in step differ. The device ID of a host is made in the same way. An
address stays as it is when the indexes change.

| Kind | | The word | After it |
| --- | --- | --- | --- |
| 0 | BROADCAST, to every adapter | The host's device ID | The six words its program gave to broadcast |
| 1 | CONNECT, to a host | The device ID asked for | |
| 2 | ACCEPT, to a client | The client's slot (16 bits), its device ID (16) | |
| 3 | REFUSE, to a client | 0 | |
| 4 | DISCONNECT, from either side | As ACCEPT's | |
| 5 | HOST DATA, to each client | The number of bytes, at most 90 | The bytes |
| 6 | CLIENT DATA, to the host | The number of bytes, at most 16 (8 bits), then the slot (8) and the device ID (16) of the client | The bytes |
| 7 | ACK, to the host, for each HOST DATA | As ACCEPT's | |

The bytes of kinds 5 and 6 are the program's words, least significant byte
first. A host sends a BROADCAST as it starts and every 31 frames. An adapter
forgets one it has not heard again for 255 frames. A host drops a client that
sent neither CLIENT DATA nor ACK for 240 frames, and a client a host it heard
nothing from for 240 frames.

A message is stamped at the port's promise. That is 4096 ticks past the
local tick of an advance, about what a transmission takes, or a frame while
the adapter has not been started.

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

## ps2-ilink-1394

Defined by RetroXR's PCSX2 (RetroXR/ps2, `pcsx2/FW.cpp`) and spoken by
ParaLLEl PS2 (libretro/parallel-ps2, `pcsx2/FireWire/fw_cable.c`). A bus
joins up to 63 consoles. A tick is a cycle of the IOP, 36864000 Hz. A
console's index on the bus is its physical ID, and the highest is the root.

A message is a whole number of 32-bit words, little-endian, and goes to
every peer (`RETRO_LINK_BROADCAST`). The first word is its kind; one of
another kind, or shorter than its kind needs, is ignored.

| Kind | | Words after the kind |
| --- | --- | --- |
| 1 | The sender's link layer | Flags: bit 0, its link is on; bit 1, its PHT1 takes block writes. Then 1 if it has not heard every other console yet, 0 if it has |
| 2 | A bus reset | None. Every node, the sender too, goes into reset at the landing tick |
| 3 | A packet | The speed, 0 to 2 for S100 to S400; the number of quadlets; the quadlets |

A packet is in wire form with its CRCs left out: the destination's ID is in
the upper half of the first quadlet and the source's in that of the second.
It is sent with at most 516 quadlets, a block of 2048 bytes and its header;
RetroXR's core takes at most 160. A node ignores one whose physical ID in
the destination is neither its own nor 63.

No ack crosses the link. The sender knows it: a packet to an ID nobody
holds is missed; a response is complete; a block write is complete if the
receiver's flags say its PHT1 takes them, and pending if not; any other
request is pending. A write acked complete gets no response packet, and a
receiver with no room for it takes it once it has.

A console sends its flags when they change, in answer to a message of kind
1 that asks or is the first it has from that peer, and after each advance
until it has heard every peer. A change in the bus's membership resets the
bus at each console, with no message.

## psp-adhoc

Defined by parallel-psp (libretro-fork/parallel-psp, `libretro/libretro_link.c`
for the header and BEACON, `Core/HLE/adhoc_link.c` for the rest). The port is a
shared medium (`RETRO_LINK_PORT_SHARED_MEDIUM`), attached while the console's
wireless LAN switch is on: a bus joins every console in the air. A frame is
1001000 ticks.

It carries the PSP's ad hoc libraries, not radio frames: groups, datagrams
(PDP) and streams (PTP). Matching and GameMode are datagrams. Numbers of more
than one byte are little-endian. Every message starts with the same 16 bytes,
and one of another version is ignored.

| Byte | |
| --- | --- |
| 0-1 | `P`, `A` |
| 2 | The version, 1 |
| 3 | The kind, below |
| 4-9 | The sender's MAC address |
| 10-15 | The receiver's, or six bytes 0xFF for every console |

A message goes to the receiver's index on the bus once that is known and to
every peer (`RETRO_LINK_BROADCAST`) before, so a console ignores one with
another console's address. Consoles are told apart by their addresses, which
have to differ, and not by their indexes, which can change with the bus's
membership.

| Kind | | After the header |
| --- | --- | --- |
| 1 | BEACON | The console's nickname, 128 bytes, padded with 0 |
| 2 | GROUP | The game's product code (9 bytes); 1 in a group, 0 otherwise; the group's name (8); the group's address, that of the console that made it (6); the frames since the sender joined (4) |
| 3 | PDP | The sender's port (2); the receiver's (2); the datagram's length (2), at most 10240; where in it this piece goes (2); the piece, at most 4072 bytes |
| 4 | PTP | What it is, below; 1 from the end that connected, 0 from the other; 2 bytes of 0; the stream's number (4); the sender's port (2); the receiver's (2); a number (4), 0 where none is given below; DATA's bytes, at most 4064 |

BEACON and GROUP go to every console, each every 30 frames. A BEACON is also
sent when the bus's membership changes, and a GROUP when what it says changes
or a console is heard for the first time. A console not heard for 150 frames
is gone, and so is one that is silent for 10 frames after a change of
membership. Consoles are in the same group if both product code and name
match. Of two that make the same group, the one that joined first gives it
its address, and the lower MAC address does if they joined in the same frame.

The pieces of a datagram follow each other in order.

| PTP | | The number |
| --- | --- | --- |
| 1 | CONNECT: asks for a stream, again every 6 frames until answered. The end that connects gives the stream its number | |
| 2 | ACCEPT: the receiver listens on that port | |
| 3 | DATA | Where in the stream its bytes go |
| 4 | WINDOW: sent as the sender's program reads | How many of the stream's bytes it has read |
| 5 | CLOSE: the stream is over | |

A stream is known by the two addresses, its number and which end connected.
An end has at most 65536 bytes under way that the other has not read. DATA
that does not follow what came before ends the stream.

Everything a frame sends is stamped at the end of that frame, and the port
promises a frame ahead, so a message takes one frame to arrive and no advance
waits for a peer of the same frame rate.

## quake-dgram

Defined by TyrQuake (libretro/tyrquake, `common/net_link.c`). A bus joins up
to eight ports and is not a shared medium. A tick is one frame of the console
that owns the port, so each port attaches with its own frame rate.

A message is a 4-byte header and one datagram as Quake puts it in a UDP
packet, at most 1400 bytes of it. A shorter message is ignored.

| Byte | |
| --- | --- |
| 0-1 | The receiving socket's port, big-endian |
| 2-3 | The sending socket's port, big-endian |
| 4- | The datagram |

A message goes to one peer's index on the bus, or to every peer
(`RETRO_LINK_BROADCAST`) from a console looking for a game. A console that
hosts a game listens on port 26000. A console's address is its index on the
bus, so every connection over a bus ends when its membership changes.

Everything a frame sends is stamped at the end of that frame, and the port
promises a frame ahead, so a datagram takes one frame to arrive and no
advance waits for a peer of the same frame rate.

## quake3-net

Defined by vitaquake3 (libretro/vitaquake3, `code/libretro/net_link.c`). The
port is a shared medium (`RETRO_LINK_PORT_SHARED_MEDIUM`): a bus joins every
console that runs the core, and is their local network. A tick is a thousandth
of a frame of the console that owns the port, so its clock rate is 1000 times
its frame rate.

A message is one packet of the engine as it puts it in a UDP packet, with
nothing before it, to one peer's index on the bus or to every peer
(`RETRO_LINK_BROADCAST`). A packet of more than 4096 bytes is not sent. A
console's address is its index on the bus. That can change with the bus's
membership without ending a connection: a server knows its clients by the
qport in their packets.

Two more connectionless packets (four bytes 0xFF, then text) go to every peer
twice a second, and are not answered:

| Text | Sent while |
| --- | --- |
| `linkHere "<game>" <protocol> "<player>" ""` | The console's Link Play menu is up |
| `linkHost "<game>" <protocol> "<player>" "<map>"` | It runs a match that others can join |

`<game>` and `<protocol>` are the engine's `com_gamename` and `protocol`; one
of another game or protocol is ignored. Of two matches that the menus start at
the same time, the one of the lower index goes ahead, and the other console
joins it.

Everything a frame sends is stamped at the end of that frame, and the port
promises a frame ahead, so a packet takes one frame to arrive and no advance
waits for a peer of the same frame rate.
