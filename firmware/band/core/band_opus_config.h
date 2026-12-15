/*
 * band_opus_config.h - the only libopus configuration (firmware/vendor/opus/PROVENANCE.md). It is forced in front
 * of every libopus source: the host tests compile them with -include, firmware/band/xiao/build.sh through generated
 * one-line wrappers, so none of these macros reach any other file.
 */
#ifndef BAND_OPUS_CONFIG_H
#define BAND_OPUS_CONFIG_H

#define OPUS_BUILD 1
#define FIXED_POINT 1                 /* integer arithmetic: bit-exact across compilers and CPUs */
#define DISABLE_FLOAT_API 1           /* no float entry points, no float tonality analysis */
#define HAVE_LRINT 1
#define HAVE_LRINTF 1
/* Temporary arrays come from one static buffer (band_codec.c), never the task stack or the heap. The encoder's
 * measured high-water mark is 8,816 bytes (firmware/band/host test "opus"); 16 kB leaves 46 % headroom. */
#define NONTHREADSAFE_PSEUDOSTACK 1
#define GLOBAL_STACK_SIZE 16384
#define OVERRIDE_OPUS_ALLOC_SCRATCH 1

#include <stddef.h>
void *opus_alloc_scratch(size_t size);

#endif
