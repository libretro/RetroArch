The `check` target exercises the native AC-3 and independent E-AC-3 decoder.
FFmpeg supplies ordinary AC-3/E-AC-3 encoder and decoder references when
installed. Synthetic spectral-extension and enhanced-coupling tests run
without FFmpeg.

Enhanced coupling follows **ETSI TS 102 366 V1.4.1**, clauses E.1.3.3 and
E.2.5. It reconstructs channel coefficients using the transmitted amplitude
coordinates. The former phase/chaos bit positions are reserved fields and
are consumed without changing the PCM. ATSC A/52:2018 retains a different
phase/chaos synthesis description; that model is not implemented. See the
[ETSI specification](https://www.etsi.org/deliver/etsi_ts/102300_102399/102366/01.04.01_60/ts_102366v010401p.pdf).

`ecpl_fixture.h` generates valid-CRC stereo frames directly from the syntax,
with one, two, three or six blocks. The tests cover all 32 amplitude codes,
coordinate reuse, reserved fields, low coupling frequencies, zero-BAP dither,
reset and truncated input. Each amplitude is exactly representable by an
ordinary coupling coordinate, so paired frames with identical mantissas must
decode to identical PCM. FFmpeg decodes the equivalent **ordinary-coupling**
frames as a separate oracle; it is not used as an enhanced-coupling decoder.
The table checks independently validate frequency ranges (including SPX
limits), band coverage, amplitudes and the fixture's literal quantizers.

The adjacent `audio_transfer_ac3` sample additionally checks enhanced-coupling
playback, short resident allocations, input relocation, starvation/resume
and seeks against native decoder output. Its encoded buffers remain owned
by the test until the decoder is freed.

Example sanitizer run:

```sh
make -C libretro-common/samples/formats/ac3 check SANITIZER=address,undefined
make -C libretro-common/samples/formats/audio_transfer_ac3 check SANITIZER=address,undefined
```
