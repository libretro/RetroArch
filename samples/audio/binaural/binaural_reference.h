#ifndef AUDIO_BINAURAL_REFERENCE_H
#define AUDIO_BINAURAL_REFERENCE_H

/* Reference for tests that feed interleaved speakers to the renderer
 * one frame at a time. Include after audio_driver.c. */
static void audio_binaural_process(audio_binaural_t *b, float *out, const float *in, size_t frames)
{
   size_t i;
   for (i = 0; i < frames; i++)
   {
      unsigned k;
      for (k = 0; k < b->channels; k++)
         b->delay[k][b->at] = in[i * b->channels + k];
      audio_binaural_render_frame(b, out + 2 * i);
   }
}

#endif
