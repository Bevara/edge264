# edge264
This filter decodes H.264/AVC through edge264: Constrained Baseline, Main
and High profiles, progressive, 8-bit 4:2:0.

## What it does

edge264 (https://github.com/tvlabs/edge264, BSD-3-Clause) is a compact
H.264 decoder written for SIMD: CABAC and CAVLC, B slices, weighted
prediction, the 8x8 transform and scaling matrices. It is built here from
the `pre-1.0` tag, as one translation unit, with WebAssembly SIMD
(`-msimd128`): the browser must support it, as every current one does.

The filter is a link in a chain: it takes a framed AVC pid, as `mp4dmx`
produces from an MP4 track, so the picture size is known when the graph is
resolved. A page names it next to the demultiplexer, for instance
`with="isobmff_1;edge264_1"`, with the full solver (`isobmff` needs it).
Pictures leave as YUV 4:2:0, in display order, with the presentation time of
the sample that carried them.

What edge264 does not decode - interlaced coding (PAFF, MBAFF), 4:2:2,
4:4:4, more than 8 bits - is refused when the pid is configured, so the
session can try another decoder.

Its worker threads stay off (`n_threads = 0`): a side module has none, and
edge264 then decodes in the calling thread.

## Verification

| Signal | Against | Result |
|---|---|---|
| `H264/testcard.mp4` (Constrained Baseline, 50 pictures) | ffmpeg | identical byte for byte |
| `H264/testcard_main.mp4` (Main, 3 B frames, weighted prediction) | ffmpeg | identical byte for byte |
| `H264/testcard_high.mp4` (High, B pyramid, 8x8 transform, JVT matrices) | ffmpeg | identical byte for byte |
| 4 s of a 1080p broadcast encode (High, CABAC, spatial direct, weighted bi-prediction) | ffmpeg | identical byte for byte, 96 pictures |
| `H264/testcard_tff.mp4` (interlaced) | - | refused at configure time |
| 12 damaged copies of `testcard_high.mp4` | - | all decoded to the end, no hang, no trap |

The test signals come from `test_signals/tools/gen_h264_samples.sh`.

## Requirements

[CMake](https://cmake.org/) is used as a build system. To install it, follow
[Debian build instructions](developing_in_debian.md).

[Emscripten SDK](https://emscripten.org/) is required for building
WebAssembly artifacts. To install it, follow the
[Download and Install](https://emscripten.org/docs/getting_started/downloads.html)
guide:

```bash
cd $OPT

# Get the emsdk repo.
git clone https://github.com/emscripten-core/emsdk.git

# Enter that directory.
cd emsdk

# Download and install the latest SDK tools.
./emsdk install latest

# Make the "latest" SDK "active" for the current user. (writes ~/.emscripten file)
./emsdk activate latest
```

## Building the accessor

```bash
# Setup EMSDK and other environment variables. In practice EMSDK is set to be
# $OPT/emsdk.
source $OPT/emsdk/emsdk_env.sh

# Assuming you are in the root level of the cloned repo :
emcmake cmake .
emmake make
```

Once built, you can use and distribute edge264_1.wasm with your universal tags.

## Documentation

For more details, please visit our documentation at https://bevara.com/documentation/develop/.
