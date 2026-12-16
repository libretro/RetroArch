# Native CSS primitives and authentication

The C implementation in `rdvd_css.c` is original libretro-common code under
MIT. It implements the CSS cipher and MMC key exchange in libretro-common;
it does not link, load or include libdvdcss. It requires a device transport
supplied by the owner, and performs no filesystem access, region setting,
automatic retries or invalidation of another application's AGID.

## Algorithm and protocol facts

- David S. Touretzky, [The CSS Decryption Algorithm, version 2.2](https://www.cs.cmu.edu/~dst/DeCSS/Gallery/plain-english.html),
  July 10, 2000: the key cipher, two register recurrences, content cipher,
  byte substitution and published interoperability key.
- Frank A. Stevenson, [Cryptanalysis of Contents Scrambling System](https://www.cs.cmu.edu/~dst/DeCSS/FrankStevenson/index.html),
  and [Working PlayerKey cracker](https://www.cs.cmu.edu/~dst/DeCSS/FrankStevenson/mail2.txt),
  October 28, 1999: key hierarchy and disc-key verification.
- [CSS academic analysis](https://cs.au.dk/~ivan/DVDrapport.pdf), December
  15, 2006: authentication variants, cipher structure and key hierarchy.
- MMC REPORT KEY, SEND KEY and READ DVD STRUCTURE wire formats; Microsoft's
  [DVD key interface documentation](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntddcdvd/ns-ntddcdvd-_dvd_copy_protect_key).

The publicly available interoperability reference used to verify cipher
facts was [libdvdcss at 2f12236bc1c92f73c21e973363f79eb300de603f](https://github.com/xbmc/libdvdcss/tree/2f12236bc1c92f73c21e973363f79eb300de603f/src).
That implementation is GPL-2.0-or-later. Its source implementation and
table declarations are not included here. This is not a claim that the
development process was a clean-room process: the reference was inspected.

The numerical substitutions are functional cipher constants. The content
substitution is evaluated as 22 Boolean monomials. The authentication
substitutions are combined into three Boolean functions and represented by
their algebraic-normal-form coefficients in `rdvd_css_polynomials.h`.
For a byte input `x`, each function is the XOR of coefficients whose
monomial index `m` satisfies `(x & m) == m`. These are generated mathematical
coefficients, not the reference's lookup-table declarations. The
authentication variant permutations are expressed arithmetically.

`rdvd_css_playerkeys.h` contains the published 31 interoperability-key
values, sorted by reversed-byte value. They are numerical key facts, not
an imported implementation. A caller may supply a different key set.
Failure to find a key matching the disc-key self-check remains an error;
the implementation does not guess that the disc is unencrypted.

`rdvd_css_recover_title_key` implements a bounded known-plaintext attack
using the two register recurrences. It enumerates the current 17-bit state
and the addition carry, reconstructs the 25-bit state from eight known
keystream bytes, reverses both registers to the sector's salt, and verifies
every supplied plaintext byte. At least 16 known bytes and a unique key are
required. The work is bounded by 2^18 register/carry pairs and requires no
allocation or device I/O. It follows the published cryptanalytic principle,
with original register reversal and candidate-verification code.

`rdvd_css_recover_sector_key` first tests whether a periodic clear suffix
immediately preceding byte 128 continues for 16 more bytes. If that fails,
it uses the clear PES length to predict a following padding packet's
six-byte header and ten `ff` bytes, then tests whether the final 16 sector
bytes are padding (`ff`). At most three searches are performed, totaling
at most 3*2^18 register/carry pairs. Periods 1..48 require
at least two repetitions and four repeated bytes before the encryption
boundary. A hypothesis is accepted only when the complete cipher equations
give a unique key. A failed hypothesis returns no key; the source owner
controls how many sectors are examined, validates decoded content, and
never substitutes ciphertext for missing plaintext.

## Independent numerical tests

The test fixtures are numerical outputs from a separately compiled external
reference executable, not from `rdvd_css.c`. That reference and its source
are neither shipped nor linked by the sample or application build.

- `rdvd_css_vectors.h`: all 32 variants for each of key1, key2 and bus key;
  challenge bytes are `00 01 02 03 04 05 06 07 08 09` in cipher order.
- Key-cipher inputs: key `09 2e 53 78 9d`, encrypted value
  `83 27 d1 69 b4`; disc output `ee cc c1 58 e9`, title output
  `42 22 26 77 c3`.
- Sector fixture: input byte `i` is `(i * 29 + 17) & 255`, byte 20 ORed
  with `0x30`, key `09 2e 53 78 9d`. After descrambling and clearing
  scrambling bits, the FNV-1a hash of all 2048 bytes is `33275079`.
- Mocked drive: variant 13, host challenge `00..09`, drive challenge
  `0a..13`; key1 `ad 3b 72 1a 2c`, key2 `70 bc 3e c1 45`, bus key
  `82 19 55 95 fe`. Disc key `92 31 b7 58 0d`, title key
  `26 d4 8b 61 af`. Both the published `51 67 67 c5 e0` player key and
  the distinct `01 af e3 12 80` key are tested.
- Known-plaintext recovery: key `09 2e 53 78 9d`, salt
  `47 21 69 b3 08`, all-`ff` plaintext spans at offsets 128, 512 and
  2016, with ciphertext generated by the external reference. Additional
  helper tests cover a 12-byte period-six hint continuing across byte 128,
  period-24 plaintext across byte 128 (salt
  `04 05 06 07 08`), trailing padding despite a misleading repeated clear
  prefix, short padding requiring its PES header to supply 16 known bytes,
  and damaged ciphertext that satisfies none of the hypotheses.

The transport tests exercise complete authentication, byte order, absolute
title LBA, disc self-check, clear titles, an alternate player key, short
responses, malformed response lengths, errors at each exchange, missing
keys, overlapping image-key ranges and exact owned-AGID cleanup. These
tests do not establish success with a physical encrypted disc.

Run the standalone sample from `samples/formats/dvd`:

```sh
make -f rdvd_css_test.mk CC=cc CFLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' LDFLAGS='-fsanitize=address,undefined' check-css
make -f rdvd_css_test.mk CC=x86_64-w64-mingw32-gcc EXE=.exe rdvd_css_test.exe
```


The Windows transport guards its native DVD session/key IOCTL path with a
raw REPORT RPC request. Factory-default, unknown or unconfigured drives
stay on SCSI pass-through and verified recovery. This matters because
Windows documents automatic region initialization for
[IOCTL_DVD_READ_KEY](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntddcdvd/ni-ntddcdvd-ioctl_dvd_read_key).
The player never calls GET_REGION or sends an RPC setting key. Native
session cleanup tracks only IDs owned by that control handle and skips
explicit invalidation after a media change.


`rdvd_css_check_sector_key` cheaply checks an independently obtained key
against the exact same shared three sixteen-byte plaintext hypotheses as
recovery. It evaluates at most three cipher streams, each advancing no more
than1920 bytes; it never enumerates register states, allocates memory, mutates
input, performs I/O or discovers a new key. Every successful hypothesis matches
all16 plaintext bytes under the supplied key. A failed pool candidate does not
exclude another title key: callers retain the original bounded full recovery
path for new keys. Recovery still performs at most three searches of2^18
register/carry pairs, with full-span verification and uniqueness checking.
Tests reuse independently generated oracle vectors for all three hypotheses,
false prefix hints with valid trailing padding, five one-bit wrong-key controls,
corrupted ciphertext, null arguments and exact input preservation.
