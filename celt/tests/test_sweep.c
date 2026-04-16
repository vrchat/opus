/* Bitrate split sweep: tests multiple base/enhancement splits at a fixed
   total bitrate to map the quality trade-off curve. */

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

#define SAMPLE_RATE  48000
#define FRAME_SIZE   960
#define CHANNELS     1

static void run_single(const float *pcm, int n, int bitrate,
                       double *out_nsim, double *out_snr, long *out_bytes)
{
    OpusCustomMode *mode;
    OpusCustomEncoder *enc;
    OpusCustomDecoder *dec;
    int error, frames = n / FRAME_SIZE;
    float *out = (float *)calloc(n, sizeof(float));
    unsigned char pkt[512];
    long total_bytes = 0;

    mode = opus_custom_mode_create(SAMPLE_RATE, FRAME_SIZE, &error);
    enc = opus_custom_encoder_create(mode, CHANNELS, &error);
    dec = opus_custom_decoder_create(mode, CHANNELS, &error);
    opus_custom_encoder_ctl(enc, OPUS_SET_BITRATE(bitrate));
    opus_custom_encoder_ctl(enc, OPUS_SET_COMPLEXITY(10));
    opus_custom_encoder_ctl(enc, OPUS_SET_VBR(1));
    opus_custom_encoder_ctl(enc, OPUS_SET_VBR_CONSTRAINT(1));

    for (int i = 0; i < frames; i++) {
        int len = opus_custom_encode_float(enc, pcm + i * FRAME_SIZE,
                      FRAME_SIZE, pkt, sizeof(pkt));
        if (len > 0) {
            total_bytes += len;
            opus_custom_decode_float(dec, pkt, len, out + i * FRAME_SIZE, FRAME_SIZE);
        }
    }

    QualityResult q = spectral_quality_evaluate(pcm, n, out, n, SAMPLE_RATE);
    *out_nsim = q.mean_nsim;
    *out_bytes = total_bytes;

    /* TD-SNR */
    int d = q.delay_samples;
    int rs = d < 0 ? -d : 0, ds = d > 0 ? d : 0;
    int alen = n - (rs > ds ? rs : ds);
    double sig = 0, noise = 0;
    for (int i = 0; i < alen; i++) {
        double r = pcm[rs + i], e = r - out[ds + i];
        sig += r * r; noise += e * e;
    }
    *out_snr = noise > 1e-20 ? 10.0 * log10(sig / noise) : 100.0;

    free(out);
    opus_custom_decoder_destroy(dec);
    opus_custom_encoder_destroy(enc);
    opus_custom_mode_destroy(mode);
}

static void run_dual(const float *pcm, int n, int base_bitrate, int frame_bytes,
                     double *out_nsim_base, double *out_nsim_enh,
                     double *out_snr_base, double *out_snr_enh,
                     long *out_base_bytes, long *out_enh_bytes)
{
    OpusCustomMode *mode;
    OpusCustomEncoder *enc;
    OpusCustomDecoder *dec_b, *dec_e;
    CeltDualEnhEncoder *enh_enc;
    int error, frames = n / FRAME_SIZE;
    float *out_b = (float *)calloc(n, sizeof(float));
    float *out_e = (float *)calloc(n, sizeof(float));
    unsigned char bpkt[512], epkt[512];
    long total_base = 0, total_enh = 0;

    mode = opus_custom_mode_create(SAMPLE_RATE, FRAME_SIZE, &error);
    enc = opus_custom_encoder_create(mode, CHANNELS, &error);
    dec_b = opus_custom_decoder_create(mode, CHANNELS, &error);
    dec_e = opus_custom_decoder_create(mode, CHANNELS, &error);
    enh_enc = celt_dual_enh_encoder_create(SAMPLE_RATE, CHANNELS, &error);
    opus_custom_encoder_ctl(enc, OPUS_SET_BITRATE(base_bitrate));
    opus_custom_encoder_ctl(enc, OPUS_SET_COMPLEXITY(10));
    opus_custom_encoder_ctl(enc, OPUS_SET_VBR(1));
    opus_custom_encoder_ctl(enc, OPUS_SET_VBR_CONSTRAINT(1));
    celt_dual_enh_link(enh_enc, enc);

    for (int i = 0; i < frames; i++) {
        int blen = opus_custom_encode_float(enc, pcm + i * FRAME_SIZE,
                       FRAME_SIZE, bpkt, sizeof(bpkt));
        int enh_budget = frame_bytes - (blen > 0 ? blen : 0);
        int elen = enh_budget >= 2
            ? celt_dual_enh_encode(enh_enc, epkt, enh_budget)
            : 0;
        if (blen > 0) {
            total_base += blen;
            opus_custom_decode_float(dec_b, bpkt, blen, out_b + i * FRAME_SIZE, FRAME_SIZE);
            if (elen > 0) {
                total_enh += elen;
                celt_dual_enh_set(dec_e, epkt, elen);
            }
            opus_custom_decode_float(dec_e, bpkt, blen, out_e + i * FRAME_SIZE, FRAME_SIZE);
        }
    }

    QualityResult qb = spectral_quality_evaluate(pcm, n, out_b, n, SAMPLE_RATE);
    QualityResult qe = spectral_quality_evaluate(pcm, n, out_e, n, SAMPLE_RATE);
    *out_nsim_base = qb.mean_nsim;
    *out_nsim_enh = qe.mean_nsim;
    *out_base_bytes = total_base;
    *out_enh_bytes = total_enh;

    /* TD-SNR for both */
    for (int which = 0; which < 2; which++) {
        float *o = which == 0 ? out_b : out_e;
        QualityResult q = which == 0 ? qb : qe;
        int d = q.delay_samples;
        int rs = d < 0 ? -d : 0, ds = d > 0 ? d : 0;
        int alen = n - (rs > ds ? rs : ds);
        double sig = 0, noise = 0;
        for (int i = 0; i < alen; i++) {
            double r = pcm[rs + i], e = r - o[ds + i];
            sig += r * r; noise += e * e;
        }
        double snr = noise > 1e-20 ? 10.0 * log10(sig / noise) : 100.0;
        if (which == 0) *out_snr_base = snr; else *out_snr_enh = snr;
    }

    free(out_b); free(out_e);
    celt_dual_enh_encoder_destroy(enh_enc);
    opus_custom_decoder_destroy(dec_e);
    opus_custom_decoder_destroy(dec_b);
    opus_custom_encoder_destroy(enc);
    opus_custom_mode_destroy(mode);
}

int main(int argc, char **argv)
{
    const char *files[8];
    int nfiles = 0;
    int total_kbps = 92;
    int base_splits[] = { 12, 16, 20, 24, 28, 32, 40, 48 };
    int nsplits = sizeof(base_splits) / sizeof(base_splits[0]);

    if (argc < 2) {
        printf("Usage: %s <wav1> [wav2] ... [--total=N]\n", argv[0]);
        return 1;
    }
    for (int a = 1; a < argc && nfiles < 8; a++) {
        if (strncmp(argv[a], "--total=", 8) == 0) {
            total_kbps = atoi(argv[a] + 8);
        } else {
            files[nfiles++] = argv[a];
        }
    }

    printf("Bitrate Split Sweep (total %d kbps)\n", total_kbps);
    printf("====================================\n\n");

    for (int f = 0; f < nfiles; f++) {
        float *pcm;
        int n, sr;
        if (wav_read_f32(files[f], &pcm, &n, &sr) != 0 || sr != SAMPLE_RATE) {
            printf("ERROR: cannot read %s (or not 48kHz)\n", files[f]);
            continue;
        }
        n = (n / FRAME_SIZE) * FRAME_SIZE;

        double duration = n / (double)SAMPLE_RATE;

        /* Single reference at total bitrate */
        double ref_nsim, ref_snr;
        long ref_bytes;
        run_single(pcm, n, total_kbps * 1000, &ref_nsim, &ref_snr, &ref_bytes);

        printf("--- %s (%d samples, %.1fs) ---\n", files[f], n, n / 48000.0);
        printf("Single %dk reference: NSIM=%.4f  SNR=%.1f dB  actual=%.1f kbps\n\n",
               total_kbps, ref_nsim, ref_snr, ref_bytes * 8.0 / duration / 1000);

        printf("  %5s  %5s  %5s  | %7s %7s %7s | %7s %7s %7s | %s\n",
               "base", "enh", "total", "base", "enh", "ref", "base", "enh", "ref",
               "actual kbps (base+enh=total)");
        printf("  %5s  %5s  %5s  | %7s %7s %7s | %7s %7s %7s |\n",
               "kbps", "kbps", "kbps", "NSIM", "NSIM", "NSIM", "SNR", "SNR", "SNR");
        printf("  -----  -----  -----  | ------- ------- ------- | ------- ------- ------- | ---\n");

        int frame_bytes = total_kbps * 1000 / (50 * 8);

        for (int s = 0; s < nsplits; s++) {
            int base_kbps = base_splits[s];
            int enh_kbps = total_kbps - base_kbps;
            if (enh_kbps <= 0) continue;

            double nb, ne, sb, se;
            long bb, eb;
            run_dual(pcm, n, base_kbps * 1000, frame_bytes, &nb, &ne, &sb, &se, &bb, &eb);

            double ab = bb * 8.0 / duration / 1000;
            double ae = eb * 8.0 / duration / 1000;
            printf("  %5d  %5d  %5d  | %7.4f %7.4f %7.4f | %5.1f   %5.1f   %5.1f  | %.1f+%.1f=%.1f\n",
                   base_kbps, enh_kbps, total_kbps, nb, ne, ref_nsim, sb, se, ref_snr,
                   ab, ae, ab + ae);
        }
        printf("\n");
        free(pcm);
    }

    return 0;
}
