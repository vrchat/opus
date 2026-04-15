/* Perceptual audio quality metric and WAV I/O.
   Port of VRC.AudioStack.Generic.SpectralSimilarityMetric.cs to C.
   Pipeline: cross-correlation alignment -> STFT -> mel filterbank -> log power ->
   per-frame NSIM -> mean -> polynomial MOS mapping. */

#include "audio_quality.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define AQ_FFT_SIZE     2048
#define AQ_WINDOW_SIZE  1024
#define AQ_HOP_SIZE     512
#define AQ_NUM_MEL      32
#define AQ_MEL_FLOOR_HZ 50.0
#define AQ_MEL_CEIL_HZ  20000.0
#define AQ_LOG_FLOOR    1e-10
#define AQ_NSIM_C1      1e-4
#define AQ_NSIM_C2      9e-4
#define AQ_NUM_BINS     (AQ_FFT_SIZE / 2 + 1)

/* ---- WAV I/O helpers ---- */

static void write_u16_le(FILE *f, uint16_t v)
{
    unsigned char b[2] = { v & 0xFF, (v >> 8) & 0xFF };
    fwrite(b, 1, 2, f);
}

static void write_u32_le(FILE *f, uint32_t v)
{
    unsigned char b[4] = { v & 0xFF, (v >> 8) & 0xFF, (v >> 16) & 0xFF, (v >> 24) & 0xFF };
    fwrite(b, 1, 4, f);
}

static uint16_t read_u16_le(FILE *f)
{
    unsigned char b[2];
    if (fread(b, 1, 2, f) < 2) return 0;
    return b[0] | ((uint16_t)b[1] << 8);
}

static uint32_t read_u32_le(FILE *f)
{
    unsigned char b[4];
    if (fread(b, 1, 4, f) < 4) return 0;
    return b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

int wav_write_f32(const char *path, const float *samples, int num_samples,
                  int sample_rate)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;

    int bits = 16;
    uint32_t data_size = (uint32_t)(num_samples * (bits / 8));
    uint32_t file_size = 36 + data_size;

    fwrite("RIFF", 1, 4, f);
    write_u32_le(f, file_size);
    fwrite("WAVE", 1, 4, f);

    fwrite("fmt ", 1, 4, f);
    write_u32_le(f, 16);
    write_u16_le(f, 1);                                    /* PCM */
    write_u16_le(f, 1);                                    /* mono */
    write_u32_le(f, (uint32_t)sample_rate);
    write_u32_le(f, (uint32_t)(sample_rate * bits / 8));   /* byte rate */
    write_u16_le(f, (uint16_t)(bits / 8));                 /* block align */
    write_u16_le(f, (uint16_t)bits);

    fwrite("data", 1, 4, f);
    write_u32_le(f, data_size);

    for (int i = 0; i < num_samples; i++) {
        float s = samples[i];
        if (s > 1.0f) s = 1.0f;
        if (s < -1.0f) s = -1.0f;
        int16_t val = (int16_t)(s * 32767.0f);
        write_u16_le(f, (uint16_t)val);
    }

    fclose(f);
    return 0;
}

int wav_read_f32(const char *path, float **out_samples, int *out_num_samples,
                 int *out_sample_rate)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;

    char id[4];
    if (fread(id, 1, 4, f) < 4 || memcmp(id, "RIFF", 4)) { fclose(f); return -1; }
    read_u32_le(f); /* file size */
    if (fread(id, 1, 4, f) < 4 || memcmp(id, "WAVE", 4)) { fclose(f); return -1; }

    int channels = 0, sr = 0, bits = 0;
    uint32_t data_size = 0;
    int found_data = 0;

    while (!feof(f)) {
        char chunk_id[4];
        if (fread(chunk_id, 1, 4, f) < 4) break;
        uint32_t chunk_size = read_u32_le(f);

        if (memcmp(chunk_id, "fmt ", 4) == 0) {
            /*uint16_t format =*/ read_u16_le(f);
            channels = read_u16_le(f);
            sr = (int)read_u32_le(f);
            read_u32_le(f); /* byte rate */
            read_u16_le(f); /* block align */
            bits = read_u16_le(f);
            if (chunk_size > 16) fseek(f, chunk_size - 16, SEEK_CUR);
        } else if (memcmp(chunk_id, "data", 4) == 0) {
            data_size = chunk_size;
            found_data = 1;
            break;
        } else {
            fseek(f, chunk_size, SEEK_CUR);
        }
    }

    if (!found_data || channels < 1 || bits < 8) { fclose(f); return -1; }

    int total_samples = (int)(data_size / (bits / 8));
    int mono_samples = total_samples / channels;
    float *samples = (float *)malloc(mono_samples * sizeof(float));
    if (!samples) { fclose(f); return -1; }

    for (int i = 0; i < mono_samples; i++) {
        float sum = 0;
        for (int c = 0; c < channels; c++) {
            if (bits == 16) {
                int16_t v = (int16_t)read_u16_le(f);
                sum += v / 32768.0f;
            } else if (bits == 24) {
                unsigned char b[3];
                fread(b, 1, 3, f);
                int32_t v = (int32_t)(b[0] | (b[1] << 8) | (b[2] << 16));
                if (v & 0x800000) v |= ~0xFFFFFF; /* sign extend */
                sum += v / 8388608.0f;
            } else if (bits == 32) {
                float v;
                fread(&v, 4, 1, f);
                sum += v;
            } else {
                /* 8-bit unsigned */
                unsigned char v;
                fread(&v, 1, 1, f);
                sum += (v - 128) / 128.0f;
            }
        }
        samples[i] = sum / channels;
    }

    fclose(f);
    *out_samples = samples;
    *out_num_samples = mono_samples;
    *out_sample_rate = sr;
    return 0;
}

/* ---- FFT (in-place radix-2 Cooley-Tukey) ---- */
/* buf: interleaved [re0, im0, re1, im1, ...], length = 2*n */

static void fft_radix2(double *buf, int n)
{
    int i, j, bit, half, stage, k;

    for (i = 1, j = 0; i < n; i++) {
        bit = n >> 1;
        while (j & bit) {
            j ^= bit;
            bit >>= 1;
        }
        j ^= bit;

        if (i < j) {
            double t;
            t = buf[i * 2];     buf[i * 2] = buf[j * 2];         buf[j * 2] = t;
            t = buf[i * 2 + 1]; buf[i * 2 + 1] = buf[j * 2 + 1]; buf[j * 2 + 1] = t;
        }
    }

    for (stage = 2; stage <= n; stage <<= 1) {
        double angle = -2.0 * M_PI / stage;
        double wRe = cos(angle), wIm = sin(angle);
        half = stage / 2;

        for (i = 0; i < n; i += stage) {
            double curRe = 1.0, curIm = 0.0;
            for (k = 0; k < half; k++) {
                int even = (i + k) * 2;
                int odd = (i + k + half) * 2;
                double tRe = curRe * buf[odd] - curIm * buf[odd + 1];
                double tIm = curRe * buf[odd + 1] + curIm * buf[odd];

                buf[odd]     = buf[even] - tRe;
                buf[odd + 1] = buf[even + 1] - tIm;
                buf[even]     += tRe;
                buf[even + 1] += tIm;

                double nextRe = curRe * wRe - curIm * wIm;
                curIm = curRe * wIm + curIm * wRe;
                curRe = nextRe;
            }
        }
    }
}

/* ---- Mel filterbank ---- */

static double hz_to_mel(double hz) { return 2595.0 * log10(1.0 + hz / 700.0); }
static double mel_to_hz(double mel) { return 700.0 * (pow(10.0, mel / 2595.0) - 1.0); }

/* Writes AQ_NUM_MEL * AQ_NUM_BINS doubles into flat array filters[m * num_bins + k]. */
static void build_mel_filterbank(double *filters, int sample_rate)
{
    double max_freq = sample_rate / 2.0;
    double mel_low  = hz_to_mel(AQ_MEL_FLOOR_HZ < max_freq ? AQ_MEL_FLOOR_HZ : max_freq);
    double mel_high = hz_to_mel(AQ_MEL_CEIL_HZ < max_freq ? AQ_MEL_CEIL_HZ : max_freq);

    double mel_points[AQ_NUM_MEL + 2];
    double bin_idx[AQ_NUM_MEL + 2];
    int i, m, k;

    for (i = 0; i < AQ_NUM_MEL + 2; i++) {
        mel_points[i] = mel_low + (mel_high - mel_low) * i / (AQ_NUM_MEL + 1);
        double hz = mel_to_hz(mel_points[i]);
        bin_idx[i] = hz / max_freq * (AQ_NUM_BINS - 1);
    }

    memset(filters, 0, AQ_NUM_MEL * AQ_NUM_BINS * sizeof(double));

    for (m = 0; m < AQ_NUM_MEL; m++) {
        double left   = bin_idx[m];
        double center = bin_idx[m + 1];
        double right  = bin_idx[m + 2];

        for (k = 0; k < AQ_NUM_BINS; k++) {
            if (k >= left && k <= center && center > left)
                filters[m * AQ_NUM_BINS + k] = (k - left) / (center - left);
            else if (k > center && k <= right && right > center)
                filters[m * AQ_NUM_BINS + k] = (right - k) / (right - center);
        }
    }
}

/* ---- Log-mel spectrogram ---- */

/* Returns number of frames written. out_spec must hold max_frames * AQ_NUM_MEL doubles. */
static int compute_log_mel_spectrogram(const float *signal, int signal_len,
                                       const double *mel_filters,
                                       double *out_spec, int max_frames)
{
    int num_frames = (signal_len - AQ_WINDOW_SIZE) / AQ_HOP_SIZE + 1;
    if (num_frames <= 0) return 0;
    if (num_frames > max_frames) num_frames = max_frames;

    /* Hann window */
    double window[AQ_WINDOW_SIZE];
    for (int i = 0; i < AQ_WINDOW_SIZE; i++)
        window[i] = 0.5 * (1.0 - cos(2.0 * M_PI * i / (AQ_WINDOW_SIZE - 1)));

    double *fft_buf = (double *)malloc(AQ_FFT_SIZE * 2 * sizeof(double));

    for (int t = 0; t < num_frames; t++) {
        int offset = t * AQ_HOP_SIZE;

        memset(fft_buf, 0, AQ_FFT_SIZE * 2 * sizeof(double));
        for (int i = 0; i < AQ_WINDOW_SIZE; i++)
            fft_buf[i * 2] = signal[offset + i] * window[i];

        fft_radix2(fft_buf, AQ_FFT_SIZE);

        double *mel_frame = out_spec + t * AQ_NUM_MEL;
        for (int m = 0; m < AQ_NUM_MEL; m++) {
            double energy = 0;
            const double *filt = mel_filters + m * AQ_NUM_BINS;
            for (int k = 0; k < AQ_NUM_BINS; k++) {
                if (filt[k] == 0) continue;
                double re = fft_buf[k * 2];
                double im = fft_buf[k * 2 + 1];
                energy += (re * re + im * im) * filt[k];
            }
            mel_frame[m] = 10.0 * log10(energy + AQ_LOG_FLOOR);
        }
    }

    free(fft_buf);
    return num_frames;
}

/* ---- NSIM (structural similarity on mel band vectors) ---- */

static double compute_nsim(const double *ref, const double *deg, int n)
{
    double mu_r = 0, mu_d = 0;
    int i;
    for (i = 0; i < n; i++) { mu_r += ref[i]; mu_d += deg[i]; }
    mu_r /= n;
    mu_d /= n;

    double var_r = 0, var_d = 0, covar = 0;
    for (i = 0; i < n; i++) {
        double dr = ref[i] - mu_r;
        double dd = deg[i] - mu_d;
        var_r += dr * dr;
        var_d += dd * dd;
        covar += dr * dd;
    }
    var_r /= n;
    var_d /= n;
    covar /= n;

    double num = (2.0 * mu_r * mu_d + AQ_NSIM_C1) * (2.0 * covar + AQ_NSIM_C2);
    double den = (mu_r * mu_r + mu_d * mu_d + AQ_NSIM_C1) * (var_r + var_d + AQ_NSIM_C2);
    return den > 0 ? num / den : 0;
}

/* ---- Time alignment via normalised cross-correlation ---- */

static int find_alignment_delay(const float *ref, int ref_len,
                                const float *deg, int deg_len,
                                int max_delay)
{
    int analysis_len = ref_len < deg_len ? ref_len : deg_len;
    if (analysis_len > 96000) analysis_len = 96000;
    if (max_delay > analysis_len / 2) max_delay = analysis_len / 2;

    double ref_energy = 0;
    for (int i = 0; i < analysis_len; i++)
        ref_energy += (double)ref[i] * ref[i];
    if (ref_energy < AQ_LOG_FLOOR) return 0;

    double best_corr = -1e30;
    int best_delay = 0;

    for (int d = -max_delay; d <= max_delay; d++) {
        double cross = 0, deg_energy = 0;
        int count = 0;

        for (int i = 0; i < analysis_len; i++) {
            int di = i + d;
            if (di < 0 || di >= deg_len) continue;
            cross += (double)ref[i] * deg[di];
            deg_energy += (double)deg[di] * deg[di];
            count++;
        }

        if (count == 0 || deg_energy < AQ_LOG_FLOOR) continue;
        double ncc = cross / sqrt(ref_energy * deg_energy);
        if (ncc > best_corr) {
            best_corr = ncc;
            best_delay = d;
        }
    }

    return best_delay;
}

/* ---- Public API ---- */

QualityResult spectral_quality_evaluate(
    const float *reference, int ref_len,
    const float *degraded, int deg_len,
    int sample_rate)
{
    QualityResult bad = { 1.0, 0.0, 0, 0.0 };

    int max_delay = sample_rate / 20; /* +/-50ms */
    int delay = find_alignment_delay(reference, ref_len, degraded, deg_len, max_delay);

    int ref_start = delay < 0 ? -delay : 0;
    int deg_start = delay > 0 ?  delay : 0;
    int len = ref_len - ref_start;
    if (deg_len - deg_start < len) len = deg_len - deg_start;
    if (len < AQ_WINDOW_SIZE) return bad;

    const float *ref_a = reference + ref_start;
    const float *deg_a = degraded + deg_start;

    /* Mel filterbank */
    double *mel_filters = (double *)malloc(AQ_NUM_MEL * AQ_NUM_BINS * sizeof(double));
    build_mel_filterbank(mel_filters, sample_rate);

    /* Spectrograms */
    int max_frames = (len - AQ_WINDOW_SIZE) / AQ_HOP_SIZE + 1;
    double *ref_spec = (double *)malloc(max_frames * AQ_NUM_MEL * sizeof(double));
    double *deg_spec = (double *)malloc(max_frames * AQ_NUM_MEL * sizeof(double));

    int ref_frames = compute_log_mel_spectrogram(ref_a, len, mel_filters, ref_spec, max_frames);
    int deg_frames = compute_log_mel_spectrogram(deg_a, len, mel_filters, deg_spec, max_frames);

    int frames = ref_frames < deg_frames ? ref_frames : deg_frames;
    if (frames == 0) {
        free(mel_filters); free(ref_spec); free(deg_spec);
        return bad;
    }

    double nsim_sum = 0;
    for (int t = 0; t < frames; t++)
        nsim_sum += compute_nsim(ref_spec + t * AQ_NUM_MEL,
                                 deg_spec + t * AQ_NUM_MEL,
                                 AQ_NUM_MEL);
    double mean_nsim = nsim_sum / frames;

    /* NSIM -> MOS polynomial (approximates ViSQOL behaviour) */
    double n = mean_nsim;
    if (n < 0) n = 0;
    if (n > 1) n = 1;
    double mos = 1.0 + 4.0 * (-0.3 * n * n * n + 0.6 * n * n + 0.7 * n);
    if (mos < 1.0) mos = 1.0;
    if (mos > 5.0) mos = 5.0;

    free(mel_filters);
    free(ref_spec);
    free(deg_spec);

    QualityResult r;
    r.mos = mos;
    r.mean_nsim = mean_nsim;
    r.delay_samples = delay;
    r.delay_ms = delay * 1000.0 / sample_rate;
    return r;
}
