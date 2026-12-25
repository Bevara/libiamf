# libiamf
This filter decodes IAMF (Immersive Audio Model and Formats, .iamf) from bare streams and MP4 tracks, with Opus, AAC, FLAC or PCM inside, and renders its loudspeaker beds and sound fields in stereo. The binaural rendering for headphones is not included.

## What it does

IAMF is the open format of the Alliance for Open Media for immersive sound,
known to the public as Eclipsa Audio. A file holds one or more elements - a bed
of loudspeaker channels up to 7.1.4 or 9.1.6, or an ambisonics sound field - and
tells how to mix them. The filter wraps the Alliance's reference decoder,
[libiamf](https://github.com/AOMediaCodec/libiamf), and its renderer,
[oar](https://github.com/AOMediaCodec/oar):

- the elements are mixed down to stereo, in 16 bits, at the rate of the stream;
- the limiter of the library is on, as it is by default there: loud passages are
  held back instead of clipped;
- the samples the encoder added at both ends are removed.

`ia_reader.c` talks to the library, `dec_iamf.c` to the session.

A bare `.iamf` stream needs nothing else, with either solver:

```html
<audio is="universal-audio_1" src="sound.iamf" using="mm_solver_minimal_1.0.8"
       with="libiamf_1" controls></audio>
```

In an MP4 file, the track is read by `isobmff_1`, which needs the full solver:

```html
<audio is="universal-audio_1" src="sound.mp4" using="mm_solver_1.0.17"
       with="isobmff_1;libiamf_1" controls></audio>
```

## Limits

- Binaural rendering is left out: its filters weigh tens of megabytes. A mix made
  for headphones is played through its loudspeaker version.
- The output is stereo whatever the number of loudspeakers.

## Verification

The Alliance publishes test streams with the sound each must give.

| Signals | Against | Result |
|---|---|---|
| 216 lossless mixes, for stereo and for more loudspeakers | the published sound | same length for all; 210 above the 80 dB the Alliance asks for, without the limiter as it does |
| 134 lossy mixes | the sound before encoding | same length for all; 119 above 30 dB |
| 4 Opus streams of a single element | ffmpeg | 1 unit of 32768 apart at most |
| the module, on six streams | the same code built for the computer | 2 units of 32768 apart at most |
| 41,000 damaged streams | address and undefined behaviour sanitizers | no error |

The six lossless mixes below 80 dB: three between 77 and 80, one that the
Alliance leaves out of its own test, one binaural mix compared with a stereo
output, and one at 62 dB, unexplained. Five more mixes, in three streams, could not
be opened: two of these streams are left out by the Alliance too.

`libiamf.patch`, in the third-party directory of the player, bounds what the
library reads from a damaged file: it used to take counts, lengths, numbers of
channels and sampling rates as they came.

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

Once built, you can use and distribute libiamf_1.wasm with your universal tags.

## Documentation

For more details, please visit our documentation at https://bevara.com/documentation/develop/.
