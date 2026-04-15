/* Copyright (c) 2026 VRChat Inc.
   Band-split dual quality encoding for CELT.
   See celt_dual.h for API documentation. */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <string.h>
#include <stdlib.h>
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

int celt_dual_enh_encode(
    CeltDualEnhEncoder *st,
    unsigned char *data,
    int max_data_bytes)
{
    const CELTMode *mode;
    const opus_int16 *eBands;
    struct celt_dual_save *sv;
    ec_enc enc;
    int i, M;
    int start, end;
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

    /* Header byte: codedBands tells the decoder where enhancement begins */
    data[0] = (unsigned char)sv->codedBands;

    if (start >= end) {
        /* All bands already coded by base -- nothing to enhance */
        sv->valid = 0;
        RESTORE_STACK;
        return 1;
    }

    ec_enc_init(&enc, data + 1, (opus_uint32)(max_data_bytes - 1));

    total_bits = (opus_int32)(max_data_bytes - 1) * (8 << BITRES);

    /* Distribute bits across uncoded bands proportional to band size */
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

    /* Encode PVQ spectral shape for uncoded bands from original
       (pre-quantization) normalized coefficients.
       Band energies are shared with the base stream. */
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
    return max_data_bytes;
}

/* --- Enhancement Decoder --- */

struct CeltDualEnhDecoder {
    const OpusCustomMode *mode;
    int channels;
};

CeltDualEnhDecoder *celt_dual_enh_decoder_create(opus_int32 Fs, int channels, int *error)
{
    CeltDualEnhDecoder *st;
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

    st = (CeltDualEnhDecoder *)opus_alloc(sizeof(CeltDualEnhDecoder));
    if (st == NULL) {
        if (error) *error = OPUS_ALLOC_FAIL;
        return NULL;
    }
    st->mode = mode;
    st->channels = channels;

    if (error) *error = OPUS_OK;
    return st;
}

void celt_dual_enh_decoder_destroy(CeltDualEnhDecoder *st)
{
    if (st != NULL)
        opus_free(st);
}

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
    const CELTMode *mode, celt_norm *X, int C, int N, int M, int LM,
    int end,
    const unsigned char *enh_data, int enh_len)
{
    const opus_int16 *eBands;
    ec_dec dec;
    int i, start;
    opus_int32 total_bits, balance;
    int pulses[DUAL_MAX_BANDS];
    int tf_res[DUAL_MAX_BANDS];
    unsigned char collapse_masks[DUAL_MAX_BANDS];
    opus_uint32 rng = 0;
    SAVE_STACK;

    if (enh_data == NULL || enh_len < 2)
        return;

    start = enh_data[0]; /* codedBands: bands below this are kept from base */
    if (start >= end || start < 0)
        return;

    eBands = mode->eBands;

    ec_dec_init(&dec, (unsigned char *)(enh_data + 1), (opus_uint32)(enh_len - 1));

    total_bits = (opus_int32)(enh_len - 1) * (8 << BITRES);

    /* Mirror the encoder's bit allocation exactly */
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

            pulses[i] = bits2pulses(mode, i, LM, (int)band_bits);
            bits_used += pulses2bits(mode, i, LM, pulses[i]);
        }

        balance = total_bits - bits_used;
    }

    /* Overlay only uncoded bands — coded bands keep base decoder's PVQ */
    OPUS_CLEAR(collapse_masks, end);
    quant_all_bands(0, mode, start, end,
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
