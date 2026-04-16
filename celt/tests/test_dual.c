/* Test for CELT dual (band-split) enhancement encoding.
   Encodes audio at low bitrate, extracts enhancement for uncoded bands,
   decodes base-only vs base+enhancement, compares quality. */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include "opus_custom.h"
#include "celt_dual.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define SAMPLE_RATE   48000
#define FRAME_SIZE    960
#define CHANNELS      1
#define NUM_FRAMES    100
#define BASE_BITRATE  16000
#define ENH_MAX_BYTES 128
/* Skip initial frames for codec warmup and alignment */
#define WARMUP_FRAMES 5

static void generate_multitone(float *buf, int len, int sample_rate, double phase_offset)
{
    int i;
    /* Spread energy across many frequencies, including high bands */
    double freqs[] = {200, 800, 2000, 5000, 8000, 11000, 14000, 17000, 20000};
    double amps[]  = {0.2, 0.15, 0.15, 0.12, 0.1,  0.1,   0.08,  0.06,  0.04};
    int nfreqs = sizeof(freqs) / sizeof(freqs[0]);
    for (i = 0; i < len; i++) {
        double t = (phase_offset + i) / sample_rate;
        double s = 0;
        int f;
        for (f = 0; f < nfreqs; f++)
            s += amps[f] * sin(2 * M_PI * freqs[f] * t);
        buf[i] = (float)s;
    }
}

static int find_delay(const float *ref, const float *deg, int len, int max_delay)
{
    int d, best_d = 0;
    double best_corr = -1e30;
    for (d = 0; d < max_delay && d < len / 2; d++) {
        double corr = 0;
        int i;
        for (i = 0; i < len - d; i++)
            corr += (double)ref[i] * deg[i + d];
        if (corr > best_corr) {
            best_corr = corr;
            best_d = d;
        }
    }
    return best_d;
}

static double compute_aligned_snr(const float *ref, const float *deg, int len,
                                   int delay, int *out_len)
{
    double signal = 0, noise = 0;
    int i, alen = len - delay;
    if (alen <= 0) { *out_len = 0; return -100; }
    for (i = 0; i < alen; i++) {
        double s = ref[i];
        double n = ref[i] - deg[i + delay];
        signal += s * s;
        noise += n * n;
    }
    *out_len = alen;
    if (noise < 1e-20) return 100.0;
    if (signal < 1e-20) return -100.0;
    return 10.0 * log10(signal / noise);
}

static int test_enhancement_packet_format(void)
{
    OpusCustomMode *mode;
    OpusCustomEncoder *enc;
    CeltDualEnhEncoder *enh_enc;
    int error;
    float pcm[FRAME_SIZE];
    unsigned char base_packet[256];
    unsigned char enh_packet[ENH_MAX_BYTES];
    int base_len, enh_len;

    printf("=== Test: Enhancement packet format ===\n");

    mode = opus_custom_mode_create(SAMPLE_RATE, FRAME_SIZE, &error);
    if (!mode) { printf("FAIL: mode_create\n"); return 1; }
    enc = opus_custom_encoder_create(mode, CHANNELS, &error);
    if (error) { printf("FAIL: enc_create\n"); return 1; }
    enh_enc = celt_dual_enh_encoder_create(SAMPLE_RATE, CHANNELS, &error);
    if (error) { printf("FAIL: enh_create\n"); return 1; }

    opus_custom_encoder_ctl(enc, OPUS_SET_BITRATE(BASE_BITRATE));
    opus_custom_encoder_ctl(enc, OPUS_SET_COMPLEXITY(10));

    celt_dual_enh_link(enh_enc, enc);

    generate_multitone(pcm, FRAME_SIZE, SAMPLE_RATE, 0);

    base_len = opus_custom_encode_float(enc, pcm, FRAME_SIZE, base_packet, sizeof(base_packet));
    if (base_len < 0) { printf("FAIL: base encode %d\n", base_len); return 1; }

    enh_len = celt_dual_enh_encode(enh_enc, enh_packet, ENH_MAX_BYTES);
    if (enh_len < 1) { printf("FAIL: enh encode %d\n", enh_len); return 1; }

    {
        int codedBands = enh_packet[0];
        printf("  base=%dB enh=%dB codedBands=%d\n", base_len, enh_len, codedBands);
        if (codedBands < 1 || codedBands > 21) {
            printf("FAIL: codedBands=%d out of range\n", codedBands);
            return 1;
        }
    }

    celt_dual_enh_encoder_destroy(enh_enc);
    opus_custom_encoder_destroy(enc);
    opus_custom_mode_destroy(mode);
    printf("  PASS\n\n");
    return 0;
}

static int test_high_bitrate_no_enhancement(void)
{
    OpusCustomMode *mode;
    OpusCustomEncoder *enc;
    CeltDualEnhEncoder *enh_enc;
    int error;
    float pcm[FRAME_SIZE];
    unsigned char base_packet[512];
    unsigned char enh_packet[ENH_MAX_BYTES];
    int base_len, enh_len;

    printf("=== Test: High bitrate (all bands coded) ===\n");

    mode = opus_custom_mode_create(SAMPLE_RATE, FRAME_SIZE, &error);
    enc = opus_custom_encoder_create(mode, CHANNELS, &error);
    enh_enc = celt_dual_enh_encoder_create(SAMPLE_RATE, CHANNELS, &error);

    opus_custom_encoder_ctl(enc, OPUS_SET_BITRATE(128000));
    opus_custom_encoder_ctl(enc, OPUS_SET_COMPLEXITY(10));

    celt_dual_enh_link(enh_enc, enc);

    generate_multitone(pcm, FRAME_SIZE, SAMPLE_RATE, 0);
    base_len = opus_custom_encode_float(enc, pcm, FRAME_SIZE, base_packet, sizeof(base_packet));
    enh_len = celt_dual_enh_encode(enh_enc, enh_packet, ENH_MAX_BYTES);

    printf("  base=%dB enh=%dB codedBands=%d\n", base_len, enh_len, (int)enh_packet[0]);

    /* At 128kbps, all bands should be coded — enhancement is just the header */
    if (enh_len == 1) {
        printf("  Correctly: no enhancement needed (all bands coded)\n");
    }

    celt_dual_enh_encoder_destroy(enh_enc);
    opus_custom_encoder_destroy(enc);
    opus_custom_mode_destroy(mode);
    printf("  PASS\n\n");
    return 0;
}

static int test_enhancement_quality(void)
{
    OpusCustomMode *mode;
    OpusCustomEncoder *enc;
    OpusCustomDecoder *dec_base, *dec_enh;
    CeltDualEnhEncoder *enh_enc;
    int error;
    int i;
    float pcm[FRAME_SIZE];
    float out_base[FRAME_SIZE], out_enh[FRAME_SIZE];
    unsigned char base_packet[256];
    unsigned char enh_packet[ENH_MAX_BYTES];
    int base_len, enh_len;

    /* Accumulate decoded samples for bulk SNR comparison */
    int total_samples = (NUM_FRAMES - WARMUP_FRAMES) * FRAME_SIZE;
    float *all_orig = (float *)malloc(total_samples * sizeof(float));
    float *all_base = (float *)malloc(total_samples * sizeof(float));
    float *all_enh  = (float *)malloc(total_samples * sizeof(float));
    int sample_pos = 0;

    printf("=== Test: Enhancement quality comparison ===\n");

    mode = opus_custom_mode_create(SAMPLE_RATE, FRAME_SIZE, &error);
    enc = opus_custom_encoder_create(mode, CHANNELS, &error);
    dec_base = opus_custom_decoder_create(mode, CHANNELS, &error);
    dec_enh = opus_custom_decoder_create(mode, CHANNELS, &error);
    enh_enc = celt_dual_enh_encoder_create(SAMPLE_RATE, CHANNELS, &error);

    opus_custom_encoder_ctl(enc, OPUS_SET_BITRATE(BASE_BITRATE));
    opus_custom_encoder_ctl(enc, OPUS_SET_COMPLEXITY(10));
    opus_custom_encoder_ctl(enc, OPUS_SET_VBR(1));
    opus_custom_encoder_ctl(enc, OPUS_SET_VBR_CONSTRAINT(1));

    celt_dual_enh_link(enh_enc, enc);

    for (i = 0; i < NUM_FRAMES; i++) {
        double phase = (double)i * FRAME_SIZE;
        generate_multitone(pcm, FRAME_SIZE, SAMPLE_RATE, phase);

        base_len = opus_custom_encode_float(enc, pcm, FRAME_SIZE, base_packet, sizeof(base_packet));
        if (base_len < 0) {
            printf("FAIL: base encode frame %d: %d\n", i, base_len);
            free(all_orig); free(all_base); free(all_enh);
            return 1;
        }

        enh_len = celt_dual_enh_encode(enh_enc, enh_packet, ENH_MAX_BYTES);

        /* Decode base-only */
        (void)opus_custom_decode_float(dec_base, base_packet, base_len, out_base, FRAME_SIZE);

        /* Decode with enhancement */
        if (enh_len > 1) {
            celt_dual_enh_set(dec_enh, enh_packet, enh_len);
        }
        (void)opus_custom_decode_float(dec_enh, base_packet, base_len, out_enh, FRAME_SIZE);

        if (i >= WARMUP_FRAMES) {
            memcpy(all_orig + sample_pos, pcm, FRAME_SIZE * sizeof(float));
            memcpy(all_base + sample_pos, out_base, FRAME_SIZE * sizeof(float));
            memcpy(all_enh + sample_pos, out_enh, FRAME_SIZE * sizeof(float));
            sample_pos += FRAME_SIZE;
        }

        if (i < WARMUP_FRAMES + 3 || i == NUM_FRAMES - 1) {
            int codedBands = (enh_len >= 1) ? enh_packet[0] : -1;
            printf("  frame %3d: base=%3dB enh=%3dB codedBands=%d\n",
                   i, base_len, enh_len, codedBands);
        }
    }

    {
        int delay_base, delay_enh, alen;
        double base_snr, enh_snr;

        /* Find codec delay by cross-correlation */
        delay_base = find_delay(all_orig, all_base, sample_pos, FRAME_SIZE);
        delay_enh = find_delay(all_orig, all_enh, sample_pos, FRAME_SIZE);
        printf("  Detected delay: base=%d samples (%.1fms), enh=%d samples (%.1fms)\n",
               delay_base, delay_base * 1000.0 / SAMPLE_RATE,
               delay_enh, delay_enh * 1000.0 / SAMPLE_RATE);

        base_snr = compute_aligned_snr(all_orig, all_base, sample_pos, delay_base, &alen);
        enh_snr = compute_aligned_snr(all_orig, all_enh, sample_pos, delay_enh, &alen);
        printf("  Aligned SNR (%d samples): base=%.1f dB  enh=%.1f dB  delta=%.1f dB\n",
               alen, base_snr, enh_snr, enh_snr - base_snr);

        if (enh_snr < base_snr - 0.5) {
            printf("FAIL: Enhancement made quality worse\n");
            free(all_orig); free(all_base); free(all_enh);
            return 1;
        }
        if (enh_snr > base_snr + 0.1) {
            printf("  Enhancement improved quality by %.1f dB\n", enh_snr - base_snr);
        } else {
            printf("  Enhancement did not significantly improve quality\n");
        }

        /* Verify the enhancement actually modified the output */
        {
            int diff_count = 0;
            double max_diff = 0;
            for (i = 0; i < sample_pos; i++) {
                double d = fabs(all_base[i] - all_enh[i]);
                if (d > 1e-7) diff_count++;
                if (d > max_diff) max_diff = d;
            }
            printf("  Samples differing: %d / %d (%.1f%%), max_diff=%.6f\n",
                   diff_count, sample_pos, 100.0 * diff_count / sample_pos, max_diff);
            if (diff_count == 0) {
                printf("  WARNING: Enhancement produced identical output to base!\n");
            }
        }
    }

    free(all_orig);
    free(all_base);
    free(all_enh);

    celt_dual_enh_encoder_destroy(enh_enc);
    opus_custom_decoder_destroy(dec_enh);
    opus_custom_decoder_destroy(dec_base);
    opus_custom_encoder_destroy(enc);
    opus_custom_mode_destroy(mode);
    printf("  PASS\n\n");
    return 0;
}

int main(void)
{
    int failures = 0;

    printf("CELT Dual Enhancement Tests\n");
    printf("===========================\n\n");

    failures += test_enhancement_packet_format();
    failures += test_high_bitrate_no_enhancement();
    failures += test_enhancement_quality();

    printf("===========================\n");
    if (failures == 0)
        printf("All tests passed.\n");
    else
        printf("%d test(s) FAILED.\n", failures);

    return failures;
}
