/* Copyright (c) 2026 VRChat Inc.
   Band-split dual quality encoding for CELT.
   See celt_dual.h for API documentation. */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "celt_dual.h"
#include "celt_dual_internal.h"
#include "celt.h"
#include "modes.h"
#include "bands.h"
#include "vq.h"
#include "rate.h"
#include "entenc.h"
#include "entdec.h"
#include "stack_alloc.h"
#include "os_support.h"
#include "arch.h"
#include "mathops.h"

/* Accessor functions implemented in celt_encoder.c / celt_decoder.c */
void celt_encoder_set_dual_save(void *encoder, struct celt_dual_save *save);
const OpusCustomMode *celt_encoder_get_mode(const void *encoder);
void celt_decoder_set_dual_enh(void *decoder, const unsigned char *data, int len);
void celt_decoder_clear_dual_enh(void *decoder);

/* --- Enhancement Encoder --- */

struct CeltDualEnhEncoder {
    const OpusCustomMode *mode;
    int channels;
    struct celt_dual_save save;
};

CeltDualEnhEncoder *celt_dual_enh_encoder_create(opus_int32 Fs, int channels, int *error)
{
    CeltDualEnhEncoder *st;
    const CELTMode *mode;

    if (channels < 1 || channels > 2) {
        if (error) *error = OPUS_BAD_ARG;
        return NULL;
    }

    mode = opus_custom_mode_create(Fs, Fs / 50, NULL);
    if (mode == NULL) {
        if (error) *error = OPUS_BAD_ARG;
        return NULL;
    }

    st = (CeltDualEnhEncoder *)opus_alloc(sizeof(CeltDualEnhEncoder));
    if (st == NULL) {
        if (error) *error = OPUS_ALLOC_FAIL;
        return NULL;
    }
    OPUS_CLEAR(st, 1);
    st->mode = mode;
    st->channels = channels;
    st->save.valid = 0;

    if (error) *error = OPUS_OK;
    return st;
}

void celt_dual_enh_encoder_destroy(CeltDualEnhEncoder *st)
{
    if (st != NULL)
        opus_free(st);
}

void celt_dual_enh_link(CeltDualEnhEncoder *st, void *base_encoder)
{
    if (st == NULL || base_encoder == NULL)
        return;
    celt_encoder_set_dual_save(base_encoder, &st->save);
}

/* Number of bits per band per channel for fine energy correction.
   4 bits: step=0.0625 ≈ 0.375 dB, cost=84 bits/frame for 21-band mono */
#define ENH_FINE_BITS 4

/* Target PVQ quality: bits per MDCT coefficient in Q3 (1/8-bit units).
   13 = 1.625 bits/coeff, matching quality at 128B with codedBands=15. */
#define ENH_PVQ_QUALITY_Q3  13

int celt_dual_enh_encode(
    CeltDualEnhEncoder *st,
    unsigned char *data,
    int max_data_bytes)
{
    const CELTMode *mode;
    const opus_int16 *eBands;
    struct celt_dual_save *sv;
    ec_enc enc;
    int i, c, M;
    int start, end, actual_bytes;
    opus_int32 total_bits, balance;
    int pulses[DUAL_MAX_BANDS];
    int tf_res[DUAL_MAX_BANDS];
    unsigned char collapse_masks[DUAL_MAX_BANDS];
    opus_uint32 rng = 0;
    SAVE_STACK;

    if (st == NULL || data == NULL || max_data_bytes < 2)
        return OPUS_BAD_ARG;

    sv = &st->save;
    if (!sv->valid)
        return OPUS_INTERNAL_ERROR;

    mode = st->mode;
    eBands = mode->eBands;
    start = sv->codedBands;
    end = sv->end;
    M = 1 << sv->LM;

    /* Base coded all bands — no enhancement needed for this frame.
       Return 0 so the transport layer can skip sending it entirely. */
    if (start >= end) {
        sv->valid = 0;
        RESTORE_STACK;
        return 0;
    }

    /* Compute actual packet size from content: fine energy (fixed) +
       PVQ bytes proportional to uncoded coefficient count.
       Frames with fewer uncoded bands get smaller packets. */
    {
        int fine_bytes = (ENH_FINE_BITS * (end - sv->start) * sv->C + 7) / 8;
        int uncoded_coeffs = 0;
        int pvq_bytes;

        for (i = start; i < end; i++)
            uncoded_coeffs += M * (eBands[i + 1] - eBands[i]);

        pvq_bytes = (uncoded_coeffs * ENH_PVQ_QUALITY_Q3 + 63) / 64;
        actual_bytes = 1 + fine_bytes + pvq_bytes; /* header + fine + PVQ */
        if (actual_bytes > max_data_bytes) actual_bytes = max_data_bytes;
        if (actual_bytes < 2) actual_bytes = 2;
    }

    /* Header byte: PVQ start band (= codedBands) */
    data[0] = (unsigned char)start;

    ec_enc_init(&enc, data + 1, (opus_uint32)(actual_bytes - 1));

    /* Fine energy correction for ALL bands (0..end).
       4-bit uniform quantiser per band per channel.
       Range [-0.5, 0.5), step = 1/16.  Midpoint reconstruction. */
    for (i = sv->start; i < end; i++) {
        c = 0;
        do {
            float e = sv->error[i + c * sv->nbEBands];
            int code = (int)floor((e + 0.5f) * (1 << ENH_FINE_BITS));
            if (code < 0) code = 0;
            if (code > (1 << ENH_FINE_BITS) - 1) code = (1 << ENH_FINE_BITS) - 1;
            ec_enc_bits(&enc, code, ENH_FINE_BITS);
        } while (++c < sv->C);
    }

    /* Remaining bits for PVQ across uncoded bands */
    total_bits = (opus_int32)(actual_bytes - 1) * (8 << BITRES)
               - (opus_int32)ec_tell_frac(&enc);

    {
        int total_coeffs = 0;
        opus_int32 bits_used = 0;

        for (i = start; i < end; i++)
            total_coeffs += M * (eBands[i + 1] - eBands[i]);

        OPUS_CLEAR(pulses, end);
        OPUS_CLEAR(tf_res, end);

        for (i = start; i < end; i++) {
            int band_N = M * (eBands[i + 1] - eBands[i]);
            opus_int32 band_bits = total_coeffs > 0
                ? (opus_int32)((opus_int64)total_bits * band_N / total_coeffs)
                : 0;

            pulses[i] = bits2pulses(mode, i, sv->LM, (int)band_bits);
            bits_used += pulses2bits(mode, i, sv->LM, pulses[i]);
        }

        balance = total_bits - bits_used;
    }

    /* PVQ-encode original (pre-quant) normalized coefficients for uncoded bands.
       Coded bands keep the base encoder's (optimally allocated) PVQ. */
    OPUS_CLEAR(collapse_masks, end);
    quant_all_bands(1, mode, start, end,
          sv->X, sv->C == 2 ? sv->X + sv->N : NULL,
          collapse_masks,
          sv->bandE, pulses, 0, SPREAD_NORMAL,
          0, end, tf_res,
          total_bits, balance, &enc, sv->LM,
          end, &rng, 10, 0, 0
          ARG_QEXT(NULL) ARG_QEXT(NULL)
          ARG_QEXT(0) ARG_QEXT(NULL));

    ec_enc_done(&enc);
    sv->valid = 0;

    RESTORE_STACK;
    return actual_bytes;
}

/* --- Enhancement Decoder --- */

int celt_dual_enh_set(
    void *base_decoder,
    const unsigned char *enh_data,
    int enh_len)
{
    if (base_decoder == NULL || enh_data == NULL || enh_len < 1)
        return OPUS_BAD_ARG;

    celt_decoder_set_dual_enh(base_decoder, enh_data, enh_len);
    return OPUS_OK;
}

void celt_dual_enh_clear(void *base_decoder)
{
    if (base_decoder != NULL)
        celt_decoder_clear_dual_enh(base_decoder);
}

/* --- Enhancement overlay (called from decoder hook in celt_decoder.c) --- */

void celt_dual_overlay_enhancement(
    const CELTMode *mode, celt_norm *X, celt_glog *oldBandE,
    int C, int N, int M, int LM, int start, int end,
    const unsigned char *enh_data, int enh_len)
{
    const opus_int16 *eBands;
    int nbEBands;
    ec_dec dec;
    int i, c, pvq_start;
    opus_int32 total_bits, balance;
    int pulses[DUAL_MAX_BANDS];
    int tf_res[DUAL_MAX_BANDS];
    unsigned char collapse_masks[DUAL_MAX_BANDS];
    opus_uint32 rng = 0;
    SAVE_STACK;

    if (enh_data == NULL || enh_len < 2)
        return;

    pvq_start = enh_data[0]; /* PVQ enhancement start band */
    if (pvq_start < 0) pvq_start = 0;
    if (pvq_start > end) pvq_start = end;

    eBands = mode->eBands;
    nbEBands = mode->nbEBands;

    ec_dec_init(&dec, (unsigned char *)(enh_data + 1), (opus_uint32)(enh_len - 1));

    /* Decode fine energy corrections for ALL bands (start..end) */
    for (i = start; i < end; i++) {
        c = 0;
        do {
            int code = ec_dec_bits(&dec, ENH_FINE_BITS);
            celt_glog correction = (code + 0.5f) / (1 << ENH_FINE_BITS) - 0.5f;
            oldBandE[i + c * nbEBands] += correction;
        } while (++c < C);
    }

    if (pvq_start >= end) {
        RESTORE_STACK;
        return; /* Fine energy only */
    }

    /* Remaining bits for PVQ — mirror the encoder's allocation */
    total_bits = (opus_int32)(enh_len - 1) * (8 << BITRES)
               - (opus_int32)ec_tell_frac(&dec);

    {
        int total_coeffs = 0;
        opus_int32 bits_used = 0;

        for (i = pvq_start; i < end; i++)
            total_coeffs += M * (eBands[i + 1] - eBands[i]);

        OPUS_CLEAR(pulses, end);
        OPUS_CLEAR(tf_res, end);

        for (i = pvq_start; i < end; i++) {
            int band_N = M * (eBands[i + 1] - eBands[i]);
            opus_int32 band_bits = total_coeffs > 0
                ? (opus_int32)((opus_int64)total_bits * band_N / total_coeffs)
                : 0;

            pulses[i] = bits2pulses(mode, i, LM, (int)band_bits);
            bits_used += pulses2bits(mode, i, LM, pulses[i]);
        }

        balance = total_bits - bits_used;
    }

    /* PVQ-decode enhanced bands, replacing base PVQ for those bands */
    OPUS_CLEAR(collapse_masks, end);
    quant_all_bands(0, mode, pvq_start, end,
          X, C == 2 ? X + N : NULL,
          collapse_masks,
          NULL, pulses, 0, SPREAD_NORMAL,
          0, end, tf_res,
          total_bits, balance, &dec, LM,
          end, &rng, 0, 0, 0
          ARG_QEXT(NULL) ARG_QEXT(NULL)
          ARG_QEXT(0) ARG_QEXT(NULL));

    RESTORE_STACK;
}
