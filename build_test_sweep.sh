#!/bin/bash
# Build and run the bitrate split sweep test.
# Run from the opus_custom directory.

set -e

CC="${CC:-gcc}"
CFLAGS="-O2 -g -Wall -DOPUS_BUILD -DCUSTOM_MODES -DUSE_ALLOCA -DENABLE_OPUS_CUSTOM_API"
INCLUDES="-I. -Iinclude -Icelt -Isilk"

CELT_SRCS="
  celt/bands.c
  celt/celt.c
  celt/celt_encoder.c
  celt/celt_decoder.c
  celt/cwrs.c
  celt/entcode.c
  celt/entdec.c
  celt/entenc.c
  celt/kiss_fft.c
  celt/laplace.c
  celt/mathops.c
  celt/mdct.c
  celt/modes.c
  celt/pitch.c
  celt/celt_lpc.c
  celt/quant_bands.c
  celt/rate.c
  celt/vq.c
  celt/celt_dual.c
"

TEST_SRCS="celt/tests/audio_quality.c celt/tests/test_sweep.c"
OUTPUT="test_sweep"

echo "Building test_sweep..."
$CC $CFLAGS $INCLUDES $CELT_SRCS $TEST_SRCS -lm -o $OUTPUT

echo "Build complete: ./$OUTPUT <wav1> [wav2] ... [--total=N]"
