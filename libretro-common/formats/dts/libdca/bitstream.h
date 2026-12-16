/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-2.0-or-later */
/* Bounded reader over borrowed packed DTS input. No alignment reads,
 * sentinel padding or repacking buffer is required. */
static INLINE uint32_t rdts_native_bitstream_get(rdts_native_state_t *state, uint32_t count)
{
    uint32_t value = 0;
    if (count > 32) { state->broken = 1; return 0; }
    while (count--)
    {
        size_t byte;
        unsigned shift;
        if (state->packing == RDTS_PACK_14BE || state->packing == RDTS_PACK_14LE)
        {
            size_t word = state->input_bit / 14;
            shift = 13 - (unsigned)(state->input_bit % 14);
            byte = word * 2 + (shift < 8 ? 1 : 0);
            if (state->packing == RDTS_PACK_14LE) byte ^= 1;
            shift &= 7;
        }
        else
        {
            byte = state->input_bit >> 3;
            if (state->packing == RDTS_PACK_16LE) byte ^= 1;
            shift = 7 - (unsigned)(state->input_bit & 7);
        }
        if (byte >= state->input_size) { state->broken = 1; return 0; }
        value = (value << 1) | ((state->input[byte] >> shift) & 1);
        state->input_bit++;
    }
    return value;
}

static void rdts_native_dca_bitstream_init(rdts_native_state_t *state, const uint8_t *input,
      int word_mode, int bigendian_mode)
{
    (void)word_mode; (void)bigendian_mode;
    state->input = input; state->input_bit = 0; state->broken = 0;
}
