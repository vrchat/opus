/* Copyright (c) 2026 VRChat Inc.
   Band-split dual quality encoding for CELT.

   Encodes enhancement data (PVQ spectral coefficients for bands above the
   base stream's codedBands threshold) as a separate bitstream. The base
   decoder noise-fills those bands; the enhancement stream replaces that
   noise with properly quantized spectral data.

   NOT Opus-standard-compatible. Requires CUSTOM_MODES. */

#ifndef CELT_DUAL_H
#define CELT_DUAL_H

#include "opus_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Opaque handle for the enhancement encoder state. */
typedef struct CeltDualEnhEncoder CeltDualEnhEncoder;

/** Opaque handle for the enhancement decoder state. */
typedef struct CeltDualEnhDecoder CeltDualEnhDecoder;

/*--- Enhancement Encoder ---*/

/** Create an enhancement encoder for the given mode/channels.
 *  @param Fs        Sample rate (must match base encoder)
 *  @param channels  1 or 2
 *  @param error     Output error code (OPUS_OK on success)
 *  @returns Encoder handle, or NULL on failure.
 */
CeltDualEnhEncoder *celt_dual_enh_encoder_create(opus_int32 Fs, int channels, int *error);

/** Destroy an enhancement encoder. */
void celt_dual_enh_encoder_destroy(CeltDualEnhEncoder *st);

/** Link the enhancement encoder to a base encoder.
 *  Must be called once before the first base encode.
 *  This installs a save hook so the base encoder captures state
 *  needed for enhancement encoding.
 *
 *  @param st             Enhancement encoder state
 *  @param base_encoder   The base CELTEncoder to link to
 */
void celt_dual_enh_link(CeltDualEnhEncoder *st, void *base_encoder);

/** Encode the enhancement stream for the most recent frame.
 *  Must be called immediately after opus_custom_encode_float() on the
 *  corresponding base encoder, which populates the saved state.
 *
 *  @param st             Enhancement encoder state
 *  @param max_data_bytes Maximum output size
 *  @param data           Output buffer for enhancement bitstream
 *  @returns Number of bytes written to data, or negative error code.
 */
int celt_dual_enh_encode(
    CeltDualEnhEncoder *st,
    unsigned char *data,
    int max_data_bytes);

/*--- Enhancement Decoder ---*/

/** Create an enhancement decoder for the given mode/channels.
 *  @param Fs        Sample rate (must match base decoder)
 *  @param channels  1 or 2
 *  @param error     Output error code (OPUS_OK on success)
 *  @returns Decoder handle, or NULL on failure.
 */
CeltDualEnhDecoder *celt_dual_enh_decoder_create(opus_int32 Fs, int channels, int *error);

/** Destroy an enhancement decoder. */
void celt_dual_enh_decoder_destroy(CeltDualEnhDecoder *st);

/** Set enhancement data to be applied during the next decode call.
 *  After calling this, the next opus_custom_decode_float() on the
 *  corresponding base decoder will overlay the enhancement bands.
 *
 *  @param base_decoder   The base CELTDecoder to apply enhancement to
 *  @param enh_data       Enhancement bitstream (from celt_dual_enh_encode)
 *  @param enh_len        Length of enhancement data in bytes
 *  @returns OPUS_OK or negative error code.
 */
int celt_dual_enh_set(
    void *base_decoder,
    const unsigned char *enh_data,
    int enh_len);

/** Clear any pending enhancement data from the decoder.
 *  If no enhancement is set, the decoder behaves normally (noise fill). */
void celt_dual_enh_clear(void *base_decoder);

#ifdef __cplusplus
}
#endif

#endif /* CELT_DUAL_H */
