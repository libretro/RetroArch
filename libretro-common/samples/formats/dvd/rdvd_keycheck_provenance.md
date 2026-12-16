# DVD candidate-key content validation

This MIT implementation is new libretro-common code. It validates reuse of
an independently authenticated or recovered CSS title key; it does not claim
a cryptographic MAC, replace drive authentication, or recover keys itself.

Each call probes at most 256 complete sectors through a caller callback, copies
and decrypts only classified CSS sectors, and feeds the program-stream/video
decoders. Acceptance requires a legal DVD geometry/frame rate, a new sequence
header, zero new decoder errors/skipped pictures up to proof,
and a complete frame I picture terminated by a genuine following start
code. Every intra macroblock
must decode in consecutive order from zero through the geometry's last one;
absent or duplicate slices cannot turn concealed output into proof. Field-only
pictures are conservatively excluded. At least 16 coded intra-block bytes of
that same complete I picture must originate in the encrypted part of video
PES payloads. Audio-only encryption, clear I pictures, and encrypted unrelated
P pictures do not prove a candidate. Mixed clear/encrypted video is supported.
Annotations are generic absolute ES intervals; at most 256 ordered ranges are
retained in the decoder. No CSS key or cipher implementation enters the video
codec. Decoder input/planes and sector buffers are reusable heap allocations.

The committed synthetic vectors contain no disc content or real keys. Their
clear stream was independently constructed from MPEG-1 syntax: 352x288 PAL,
25 fps, an I picture of 18 slice rows, 22 macroblocks each. Each macroblock has
address increment 1, intra type 1, four zero-luma-DC blocks and two zero-chroma-DC
blocks, all terminated by EOB. Sequence and picture headers precede the rows;
a genuine sequence-end start code follows. A standard 14-byte MPEG-2 pack and
9-byte video PES header wrap it in a 2048-byte DVD sector. FF fills remaining
payload bytes. The missing-slice control substitutes USER_DATA for the first
slice start code while preserving bytes/packet lengths. Its naive decoder
outputs one frame with zero errors, while strict completeness correctly fails.

An external, separately compiled GPL libdvdcss oracle (same reference described
in formats/dvd/CSS-PROVENANCE.md) encrypted these constructed sectors using the
synthetic key 09:2e:53:78:9d. The oracle's unscrambler supplied the byte keystream;
inverting its byte substitution encrypted the known plaintext at offsets 128
through 2047, with original sector salt bytes 84..88. Only resulting synthetic
ciphertext bytes are committed; no GPL source, tables, or declarations were
copied. The test validates these vectors, five one-bit wrong-key controls,
wrong-key cases which still output a frame with decoder errors, missing-slice
concealment, clear-I/encrypted-audio, clear-I/encrypted-P, mixed clear/video,
context reuse after failures, cancellation, I/O failure, truncation and bounds.
Open-GOP vectors append a valid B-picture header requiring a missing previous
reference: ordinary playback reports one skipped B after the good I; key proof
stops through the real next picture prefix, before its header is consumed.
A second vector splits that prefix across two PES/sector boundaries. These
vectors were encrypted by the same external oracle and contain synthetic data
only. A damaged-future-content regression verifies that a completed protected
I proves a domain key without requiring unrelated future pictures to decode.
An optional independently encrypted ffmpeg DVD fixture expands the test to
multiple MPEG-2 I pictures (first argument ciphertext, second argument clear negative control).

Build/run: make -f rdvd_keycheck_test.mk check-keycheck. Strict C89 Linux with
ASan/UBSan and native MinGW Windows tests exercise the same committed vectors.
