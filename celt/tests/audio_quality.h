/* Perceptual audio quality metric (ViSQOL-inspired NSIM/MOS) and WAV file I/O.
   Port of VRC.AudioStack.Generic.SpectralSimilarityMetric to C.
   For comparative codec testing only -- not a standards-compliant measurement. */

#ifndef AUDIO_QUALITY_H
#define AUDIO_QUALITY_H

#include <stdio.h>

typedef struct {
    double mos;           /* Mean Opinion Score, 1.0 (bad) to 5.0 (transparent) */
    double mean_nsim;     /* Mean NSIM, 0.0 to 1.0 */
    int delay_samples;    /* Alignment delay (positive = degraded is late) */
    double delay_ms;
} QualityResult;

QualityResult spectral_quality_evaluate(
    const float *reference, int ref_len,
    const float *degraded, int deg_len,
    int sample_rate);

/* Write mono float samples as 16-bit PCM WAV. Returns 0 on success. */
int wav_write_f32(const char *path, const float *samples, int num_samples,
                  int sample_rate);

/* Read WAV file to mono float. Caller must free *out_samples. Returns 0 on success. */
int wav_read_f32(const char *path, float **out_samples, int *out_num_samples,
                 int *out_sample_rate);

#endif /* AUDIO_QUALITY_H */
