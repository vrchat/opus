/* Copyright (c) 2026 VRChat Inc.
   Band-split dual quality encoding for CELT.

   Encodes enhancement data as a separate bitstream:
   - Fine energy corrections for all bands (4-bit per band per channel)
   - PVQ spectral coefficients for bands above codedBands

   The base decoder noise-fills uncoded bands; the enhancement replaces
   that noise with properly quantized spectral data.

   NOT Opus-standard-compatible. Requires CUSTOM_MODES. */

#ifndef CELT_DUAL_H
#define CELT_DUAL_H

#include "opus_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Opaque handle for the enhancement encoder state. */
typedef struct CeltDualEnhEncoder CeltDualEnhEncoder;

/*--- Enhancement Encoder ---*/

CeltDualEnhEncoder *celt_dual_enh_encoder_create(opus_int32 Fs, int channels, int *error);
void celt_dual_enh_encoder_destroy(CeltDualEnhEncoder *st);

/** Link the enhancement encoder to a base encoder.
 *  Installs a save hook so the base encoder captures state for enhancement. */
void celt_dual_enh_link(CeltDualEnhEncoder *st, void *base_encoder);

/** Encode the enhancement stream for the most recent frame.
 *  Call immediately after opus_custom_encode_float() on the linked base encoder. */
int celt_dual_enh_encode(CeltDualEnhEncoder *st, unsigned char *data, int max_data_bytes);

/*--- Enhancement Decoder ---*/

/** Set enhancement data to be applied during the next decode call.
 *  @param base_decoder  The base CELTDecoder (opus_custom decoder)
 *  @param enh_data      Enhancement bitstream from celt_dual_enh_encode
 *  @param enh_len       Length of enhancement data in bytes */
int celt_dual_enh_set(void *base_decoder, const unsigned char *enh_data, int enh_len);

/** Clear any pending enhancement data. */
void celt_dual_enh_clear(void *base_decoder);

#ifdef __cplusplus
}
#endif

#endif /* CELT_DUAL_H */
