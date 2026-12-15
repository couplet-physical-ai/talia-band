# Provenance: libopus (vendored subset)

| | |
|---|---|
| Upstream | Xiph.Org Opus reference implementation, <https://opus-codec.org> |
| Release | 1.5.2 |
| Tarball | <https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz> |
| Tarball sha256 | `65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1` |
| License | BSD 3-clause ([`COPYING`](COPYING)); patent licenses as described there |
| Vendored | 2026-12-09, for the TALIA Band codec-20 (Opus) audio path |

## What is here

Byte-for-byte copies of the upstream files, in the upstream layout. [`SHA256SUMS`](SHA256SUMS) lists every
file; `cd opus-1.5.2 && sha256sum -c firmware/vendor/opus/SHA256SUMS` checks them against the tarball. Do not
edit them here. To update, replace the tree from a newer release and update this file.

| Directory | Contents |
|---|---|
| `celt/` | `CELT_SOURCES` from `celt_sources.mk`, and every `celt/*.h` except the float and NE10 static modes |
| `silk/`, `silk/fixed/` | `SILK_SOURCES` and `SILK_SOURCES_FIXED` from `silk_sources.mk`, and their headers |
| `src/` | `OPUS_SOURCES` from `opus_sources.mk` without multistream, projection and `mapping_matrix` |
| `include/` | the public headers |

Not vendored: `dnn/` (DRED, LACE/NoLACE, deep PLC), float SILK, the analysis/MLP float sources, the ARM/x86/MIPS
intrinsics and assembly, tests, docs and the build systems.

## Configuration on the Band

`firmware/band/core/band_opus_config.h` is the only configuration (no `config.h`, no `HAVE_CONFIG_H`):
fixed point (`FIXED_POINT`, `DISABLE_FLOAT_API`), generic C (no `OPUS_ARM_*`), and the non-thread-safe pseudostack
(`NONTHREADSAFE_PSEUDOSTACK`) served from a static buffer by `band_codec.c` (`OVERRIDE_OPUS_ALLOC_SCRATCH`), so the
encoder never uses the heap and its scratch high-water mark can be checked. The host tests compile these files
with that header forced in (`-include`); `firmware/band/xiao/build.sh` compiles each through a generated
one-line wrapper that includes the header first, so the flags apply to libopus only.

On the XIAO only the encoder, the repacketizer and what they call are linked (`-ffunction-sections`,
`--gc-sections`). The host tests also build the decoder, to check the encoder's output.
