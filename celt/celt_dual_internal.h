/* Internal structures for CELT dual encoding. Not part of the public API. */

#ifndef CELT_DUAL_INTERNAL_H
#define CELT_DUAL_INTERNAL_H

#include "arch.h"

/* Maximum N for 48kHz, LM=3: M*shortMdctSize = 8*120 = 960 */
#define DUAL_MAX_MDCT_SIZE  960
/* Maximum bands (nbEBands for 48kHz) */
#define DUAL_MAX_BANDS      21

/** Saved encoder state for dual enhancement encoding.
 *  Populated by the save hook inside celt_encode_with_ec(). */
struct celt_dual_save {
    celt_norm X[2 * DUAL_MAX_MDCT_SIZE];   /* pre-quant normalized MDCT coefficients */
    celt_ener bandE[2 * DUAL_MAX_BANDS];   /* band energies, per channel */
    celt_glog error[2 * DUAL_MAX_BANDS];   /* remaining energy quantisation error */
    int base_pulses[DUAL_MAX_BANDS];       /* base encoder's per-band PVQ allocation */
    int codedBands;                         /* number of bands the base encoder PVQ-coded */
    int nbEBands;                           /* total number of eBands */
    int N;                                  /* M * shortMdctSize (MDCT size for this frame) */
    int C;                                  /* number of coded channels */
    int LM;                                 /* log2(number of sub-frames) */
    int start;                              /* first band */
    int end;                                /* last band + 1 */
    int valid;                              /* 1 if this contains data from the most recent encode */
};

#endif /* CELT_DUAL_INTERNAL_H */
