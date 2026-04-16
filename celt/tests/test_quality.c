/* Perceptual quality comparison: single CELT vs dual-quality CELT.
   Encodes a test signal four ways, saves WAV files, computes spectral metrics.

   Configurations (all CBR for fair comparison):
     1. Single 24 kbps  -- low quality baseline
     2. Single 64 kbps  -- high quality reference
     3. Dual base 24 kbps (enhancement dropped) -- server-stripped scenario
     4. Dual 24+40 kbps (base + enhancement)    -- full quality, same upload as #2 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "opus_custom.h"
#include "celt_dual.h"
#include "audio_quality.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define SAMPLE_RATE   48000
#define FRAME_SIZE    960     /* 20ms at 48kHz */
#define CHANNELS      1
#define DURATION_SEC  5
#define TOTAL_SAMPLES (DURATION_SEC * SAMPLE_RATE)
#define NUM_FRAMES    (TOTAL_SAMPLES / FRAME_SIZE)

#define BASE_BITRATE  28000
#define TOTAL_BITRATE 48000
#define FRAME_BYTES   (TOTAL_BITRATE / (50 * 8))  /* per-frame byte budget */

/* ---- Test signal generation ---- */

static void generate_test_signal(float *buf, int len, int sample_rate)
{
    double duration = (double)len / sample_rate;
    int i;

    for (i = 0; i < len; i++) {
        double t = (double)i / sample_rate;
        double s = 0;

        /* Sawtooth waves at musical intervals — each contains ALL harmonics
           of its fundamental, creating dense broadband spectral content
           similar to speech or bowed strings. */
        static const double funds[] = { 100.0, 150.0, 200.0, 250.0, 330.0 };
        int f;
        for (f = 0; f < 5; f++) {
            double phase = fmod(t * funds[f], 1.0);
            s += 0.12 * (2.0 * phase - 1.0);
        }

        /* Explicit high-frequency content (sibilance/cymbal-like, falls in
           uncoded bands at low bitrate -- this is where enhancement helps) */
        s += 0.12 * sin(2.0 * M_PI *  8000.0 * t);
        s += 0.10 * sin(2.0 * M_PI * 11000.0 * t);
        s += 0.08 * sin(2.0 * M_PI * 14000.0 * t);
        s += 0.06 * sin(2.0 * M_PI * 17000.0 * t);
        s += 0.04 * sin(2.0 * M_PI * 20000.0 * t);

        /* Chirp for temporal variation (300 -> 8000 Hz) */
        {
            double f0 = 300.0, f1 = 8000.0;
            double phase = 2.0 * M_PI * (f0 * t + (f1 - f0) * t * t / (2.0 * duration));
            s += 0.10 * sin(phase);
        }

        /* Amplitude modulation at 3 Hz */
        s *= 0.7 + 0.3 * sin(2.0 * M_PI * 3.0 * t);

        buf[i] = (float)(s * 0.4);
    }
}

/* ---- Single CELT encode/decode ---- */

/* Write a framed packet dump: repeated [u16le length][length bytes].
   Returns total bytes written (excluding length headers). */
static long dump_packets_open(const char *path, FILE **out)
{
    *out = path ? fopen(path, "wb") : NULL;
    return 0;
}

static long dump_packet_write(FILE *f, const unsigned char *pkt, int len)
{
    if (!f || len <= 0) return 0;
    unsigned char hdr[2] = { len & 0xFF, (len >> 8) & 0xFF };
    fwrite(hdr, 1, 2, f);
    fwrite(pkt, 1, len, f);
    return len;
}

static float *encode_decode_single(
    const float *pcm_in, int num_samples,
    int bitrate, int *out_len, const char *dump_path)
{
    OpusCustomMode *mode;
    OpusCustomEncoder *enc;
    OpusCustomDecoder *dec;
    int error;
    int num_frames = num_samples / FRAME_SIZE;
    float *pcm_out;
    unsigned char pkt[512];
    int i;
    FILE *dump = NULL;
    long total_bytes = 0;

    mode = opus_custom_mode_create(SAMPLE_RATE, FRAME_SIZE, &error);
    enc = opus_custom_encoder_create(mode, CHANNELS, &error);
    dec = opus_custom_decoder_create(mode, CHANNELS, &error);

    opus_custom_encoder_ctl(enc, OPUS_SET_BITRATE(bitrate));
    opus_custom_encoder_ctl(enc, OPUS_SET_COMPLEXITY(10));
    opus_custom_encoder_ctl(enc, OPUS_SET_VBR(1));
    opus_custom_encoder_ctl(enc, OPUS_SET_VBR_CONSTRAINT(1));

    dump_packets_open(dump_path, &dump);
    pcm_out = (float *)calloc(num_frames * FRAME_SIZE, sizeof(float));

    for (i = 0; i < num_frames; i++) {
        int pkt_len = opus_custom_encode_float(enc, pcm_in + i * FRAME_SIZE,
                          FRAME_SIZE, pkt, sizeof(pkt));
        if (pkt_len < 0) {
            printf("  ERROR: single encode frame %d: %d\n", i, pkt_len);
            break;
        }
        total_bytes += dump_packet_write(dump, pkt, pkt_len);
        opus_custom_decode_float(dec, pkt, pkt_len,
                                 pcm_out + i * FRAME_SIZE, FRAME_SIZE);
    }

    if (dump) {
        fclose(dump);
        printf("  Wrote %s (%ld payload bytes, %d frames, avg %ld B/frame)\n",
               dump_path, total_bytes, num_frames,
               num_frames > 0 ? total_bytes / num_frames : 0);
    }

    *out_len = num_frames * FRAME_SIZE;
    opus_custom_decoder_destroy(dec);
    opus_custom_encoder_destroy(enc);
    opus_custom_mode_destroy(mode);
    return pcm_out;
}

/* ---- Dual CELT encode/decode ---- */

static void encode_decode_dual(
    const float *pcm_in, int num_samples,
    int base_bitrate, int frame_bytes,
    float **out_base, float **out_enh, int *out_len,
    const char *base_dump_path, const char *enh_dump_path)
{
    OpusCustomMode *mode;
    OpusCustomEncoder *enc;
    OpusCustomDecoder *dec_base, *dec_enh;
    CeltDualEnhEncoder *enh_enc;
    int error;
    int num_frames = num_samples / FRAME_SIZE;
    unsigned char base_pkt[512];
    unsigned char enh_pkt[256];
    int i;
    FILE *dump_base = NULL, *dump_enh = NULL;
    long total_base = 0, total_enh = 0;

    mode = opus_custom_mode_create(SAMPLE_RATE, FRAME_SIZE, &error);
    enc = opus_custom_encoder_create(mode, CHANNELS, &error);
    dec_base = opus_custom_decoder_create(mode, CHANNELS, &error);
    dec_enh = opus_custom_decoder_create(mode, CHANNELS, &error);
    enh_enc = celt_dual_enh_encoder_create(SAMPLE_RATE, CHANNELS, &error);

    opus_custom_encoder_ctl(enc, OPUS_SET_BITRATE(base_bitrate));
    opus_custom_encoder_ctl(enc, OPUS_SET_COMPLEXITY(10));
    opus_custom_encoder_ctl(enc, OPUS_SET_VBR(1));
    opus_custom_encoder_ctl(enc, OPUS_SET_VBR_CONSTRAINT(1));

    celt_dual_enh_link(enh_enc, enc);

    dump_packets_open(base_dump_path, &dump_base);
    dump_packets_open(enh_dump_path, &dump_enh);

    *out_base = (float *)calloc(num_frames * FRAME_SIZE, sizeof(float));
    *out_enh  = (float *)calloc(num_frames * FRAME_SIZE, sizeof(float));

    for (i = 0; i < num_frames; i++) {
        int base_len = opus_custom_encode_float(enc, pcm_in + i * FRAME_SIZE,
                           FRAME_SIZE, base_pkt, sizeof(base_pkt));
        if (base_len < 0) {
            printf("  ERROR: dual base encode frame %d: %d\n", i, base_len);
            break;
        }

        int enh_budget = frame_bytes - base_len;
        int enh_len = enh_budget >= 2
            ? celt_dual_enh_encode(enh_enc, enh_pkt, enh_budget)
            : 0;

        total_base += dump_packet_write(dump_base, base_pkt, base_len);
        total_enh  += dump_packet_write(dump_enh, enh_pkt, enh_len);

        /* Base-only decode (server stripped enhancement) */
        opus_custom_decode_float(dec_base, base_pkt, base_len,
                                 (*out_base) + i * FRAME_SIZE, FRAME_SIZE);

        /* Enhanced decode */
        if (enh_len > 0) {
            celt_dual_enh_set(dec_enh, enh_pkt, enh_len);
        }
        opus_custom_decode_float(dec_enh, base_pkt, base_len,
                                 (*out_enh) + i * FRAME_SIZE, FRAME_SIZE);
    }

    if (dump_base) {
        fclose(dump_base);
        printf("  Wrote %s (%ld payload bytes, %d frames, avg %ld B/frame)\n",
               base_dump_path, total_base, num_frames,
               num_frames > 0 ? total_base / num_frames : 0);
    }
    if (dump_enh) {
        fclose(dump_enh);
        printf("  Wrote %s (%ld payload bytes, %d frames, avg %ld B/frame)\n",
               enh_dump_path, total_enh, num_frames,
               num_frames > 0 ? total_enh / num_frames : 0);
    }
    if (num_frames > 0) {
        long avg = (total_base + total_enh) / num_frames;
        printf("  Combined: avg %ld B/frame (base %ld + enh %ld), ~%ld kbps\n",
               avg, total_base / num_frames, total_enh / num_frames,
               avg * 8 * 50 / 1000);
    }

    *out_len = num_frames * FRAME_SIZE;
    celt_dual_enh_encoder_destroy(enh_enc);
    opus_custom_decoder_destroy(dec_enh);
    opus_custom_decoder_destroy(dec_base);
    opus_custom_encoder_destroy(enc);
    opus_custom_mode_destroy(mode);
}

/* ---- Main ---- */

int main(int argc, char **argv)
{
    float *test_signal;
    float *out_single_24, *out_single_64;
    float *out_dual_base, *out_dual_enh;
    int len_s24, len_s64, len_dual;
    QualityResult q_s24, q_s64, q_base, q_enh;

    int total_samples = TOTAL_SAMPLES;
    int num_frames;

    printf("CELT Dual Quality Comparison\n");
    printf("============================\n");

    if (argc > 1) {
        /* Load WAV file */
        int wav_sr;
        if (wav_read_f32(argv[1], &test_signal, &total_samples, &wav_sr) != 0) {
            printf("ERROR: Cannot read %s\n", argv[1]);
            return 1;
        }
        if (wav_sr != SAMPLE_RATE) {
            printf("ERROR: WAV sample rate %d != %d\n", wav_sr, SAMPLE_RATE);
            free(test_signal);
            return 1;
        }
        /* Trim to whole frames */
        total_samples = (total_samples / FRAME_SIZE) * FRAME_SIZE;
        printf("Source: %s (%d samples, %.1fs)\n\n", argv[1],
               total_samples, total_samples / (double)SAMPLE_RATE);
    } else {
        /* Generate synthetic signal */
        test_signal = (float *)malloc(total_samples * sizeof(float));
        generate_test_signal(test_signal, total_samples, SAMPLE_RATE);
        printf("Source: synthetic (%d samples, %ds)\n\n",
               total_samples, DURATION_SEC);
    }

    num_frames = total_samples / FRAME_SIZE;

    wav_write_f32("test-output/original.wav", test_signal, total_samples, SAMPLE_RATE);
    printf("Saved: test-output/original.wav\n");

    printf("Encoding: single %d kbps (base-only reference)...\n", BASE_BITRATE / 1000);
    out_single_24 = encode_decode_single(test_signal, total_samples,
                                          BASE_BITRATE, &len_s24, NULL);
    wav_write_f32("test-output/single_base.wav", out_single_24, len_s24, SAMPLE_RATE);

    printf("Encoding: single %d kbps (total budget reference)...\n", TOTAL_BITRATE / 1000);
    out_single_64 = encode_decode_single(test_signal, total_samples,
                                          TOTAL_BITRATE, &len_s64, NULL);
    wav_write_f32("test-output/single_high.wav", out_single_64, len_s64, SAMPLE_RATE);

    printf("Encoding: dual %d kbps base + enhancement (frame budget %d B)...\n",
           BASE_BITRATE / 1000, FRAME_BYTES);
    encode_decode_dual(test_signal, total_samples,
                       BASE_BITRATE, FRAME_BYTES,
                       &out_dual_base, &out_dual_enh, &len_dual, NULL, NULL);
    wav_write_f32("test-output/dual_base.wav", out_dual_base, len_dual, SAMPLE_RATE);
    wav_write_f32("test-output/dual_enh.wav", out_dual_enh, len_dual, SAMPLE_RATE);

    printf("Saved all WAV files.\n\n");

    /* Perceptual evaluation */
    printf("Computing perceptual quality metrics...\n\n");

    q_s24  = spectral_quality_evaluate(test_signal, total_samples,
                                        out_single_24, len_s24, SAMPLE_RATE);
    q_s64  = spectral_quality_evaluate(test_signal, total_samples,
                                        out_single_64, len_s64, SAMPLE_RATE);
    q_base = spectral_quality_evaluate(test_signal, total_samples,
                                        out_dual_base, len_dual, SAMPLE_RATE);
    q_enh  = spectral_quality_evaluate(test_signal, total_samples,
                                        out_dual_enh, len_dual, SAMPLE_RATE);

    /* Metric sanity check: self-comparison must give NSIM ~1.0 */
    {
        QualityResult q_self = spectral_quality_evaluate(
            test_signal, total_samples, test_signal, total_samples, SAMPLE_RATE);
        printf("Self-check: MOS=%.2f NSIM=%.4f (expect ~5.00 / ~1.0000)\n\n",
               q_self.mos, q_self.mean_nsim);
    }

    /* Time-domain aligned SNR for each config */
    {
        int configs_delay[] = { q_s24.delay_samples, q_s64.delay_samples,
                                q_base.delay_samples, q_enh.delay_samples };
        float *configs_out[] = { out_single_24, out_single_64,
                                 out_dual_base, out_dual_enh };
        int configs_len[] = { len_s24, len_s64, len_dual, len_dual };
        const char *configs_name[] = { "Single base", "Single high",
                                       "Dual base", "Dual enh" };
        int ci;
        for (ci = 0; ci < 4; ci++) {
            int d = configs_delay[ci];
            int rs = d < 0 ? -d : 0;
            int ds = d > 0 ?  d : 0;
            int n = total_samples - rs;
            if (configs_len[ci] - ds < n) n = configs_len[ci] - ds;
            double sig = 0, noise = 0;
            float peak = 0;
            int j;
            for (j = 0; j < n; j++) {
                double r = test_signal[rs + j];
                double e = r - configs_out[ci][ds + j];
                sig += r * r;
                noise += e * e;
                if (fabs(configs_out[ci][ds + j]) > peak)
                    peak = (float)fabs(configs_out[ci][ds + j]);
            }
            double snr = noise > 1e-20 ? 10.0 * log10(sig / noise) : 100.0;
            printf("  %-14s peak=%.4f  TD-SNR=%6.1f dB\n",
                   configs_name[ci], peak, snr);
        }
        printf("\n");
    }

    printf("%-28s  %6s  %6s  %8s  %s\n",
           "Configuration", "MOS", "NSIM", "Delay", "Bitrate");
    printf("%-28s  %6s  %6s  %8s  %s\n",
           "----------------------------", "------", "------", "--------", "-------");
    printf("%-28s  %6.2f  %6.4f  %5.1fms  %d kbps\n",
           "Single (base-only)", q_s24.mos, q_s24.mean_nsim, q_s24.delay_ms, BASE_BITRATE / 1000);
    printf("%-28s  %6.2f  %6.4f  %5.1fms  %d kbps\n",
           "Single (total budget)", q_s64.mos, q_s64.mean_nsim, q_s64.delay_ms, TOTAL_BITRATE / 1000);
    printf("%-28s  %6.2f  %6.4f  %5.1fms  %d kbps\n",
           "Dual base (enh dropped)", q_base.mos, q_base.mean_nsim, q_base.delay_ms, BASE_BITRATE / 1000);
    printf("%-28s  %6.2f  %6.4f  %5.1fms  %d/%d kbps\n",
           "Dual enhanced", q_enh.mos, q_enh.mean_nsim, q_enh.delay_ms,
           BASE_BITRATE / 1000, TOTAL_BITRATE / 1000);

    printf("\n");

    /* Validation */
    int pass = 1;

    if (q_enh.mean_nsim < q_base.mean_nsim) {
        printf("FAIL: Enhancement NSIM (%.4f) < base NSIM (%.4f)\n",
               q_enh.mean_nsim, q_base.mean_nsim);
        pass = 0;
    }

    if (q_s64.mean_nsim < q_s24.mean_nsim - 0.01) {
        printf("FAIL: 64k NSIM (%.4f) < 24k NSIM (%.4f) -- metric may be broken\n",
               q_s64.mean_nsim, q_s24.mean_nsim);
        pass = 0;
    }

    if (q_enh.mos < q_base.mos) {
        printf("FAIL: Enhancement MOS (%.2f) < base MOS (%.2f)\n",
               q_enh.mos, q_base.mos);
        pass = 0;
    }

    if (pass)
        printf("All quality checks passed.\n");

    free(test_signal);
    free(out_single_24);
    free(out_single_64);
    free(out_dual_base);
    free(out_dual_enh);

    return pass ? 0 : 1;
}
