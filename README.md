# dnxhd
This filter decodes VC-3 (SMPTE ST 2019-1), known as Avid DNxHD and DNxHR, 4:2:2 or 4:4:4, 8 to 12 bits, progressive or interlaced, to YUV 4:2:0, 8 bits. The alpha channel is dropped.

## What it does

VC-3 is the codec of Avid's editing systems: every picture is coded alone, in a
fixed number of bytes. DNxHD names its first profiles, for 1920x1080 and
1280x720; DNxHR the later ones, for any size. `vc3.c`, in C without any
dependency, reads all of them; `dec_dnxhd.c` gives the pictures to the session.

| Profiles | Samples |
|---|---|
| DNxHD 36, 60, 80, 100, 115, 120, 145, 175, 185, 220 | 4:2:2, 8 or 10 bits, frames or fields |
| DNxHD 100 with 1440 columns | 4:2:2, 8 bits, fields chosen for each macroblock |
| DNxHR LB, SQ, HQ | 4:2:2, 8 bits |
| DNxHR HQX | 4:2:2, 10 or 12 bits |
| DNxHD 444, DNxHR 444 | 4:4:4, 10 or 12 bits, Y'CbCr or red, green and blue |

The pictures come from QuickTime files, read by `isobmff_1`, or from MXF ones,
read by `mxfdmx_1` from 1.0.2:

```html
<video is="universal-video_1" src="clip.mxf" using="mm_solver_1.0.17"
       with="mxfdmx_1;dnxhd_1;isobmff_1;libx264_1;libopusenc_1" controls></video>
```

ffmpeg wrote the flag of red, green and blue upside down until November 2026:
its older DNxHR 444 files in these colours are shown with wrong ones. Its older
HQX files were made with the weights of another profile, and have some more noise.

## Verification

| Signals | Against | Result |
|---|---|---|
| one file for each of 19 variants, and 10 real files of ffmpeg's FATE suite | ffmpeg of December 2026 | every sample is the same, before the reduction to 8 bits and 4:2:0 |
| the pictures of 7 MXF files, OP-Atom included | ffmpeg | the same bytes |
| 260,000 damaged pictures | address and undefined behaviour sanitizers | no error |

The signals of the test come from `test_signals/tools/gen_dnxhd_samples.sh`.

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

Once built, you can use and distribute dnxhd_1.wasm with your universal tags.

## Documentation

For more details, please visit our documentation at https://bevara.com/documentation/develop/.
