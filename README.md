# FH Clipper 2

A clipper with a shapeable transfer curve, by Faderhaus. VST3 for Windows, built with JUCE.

[![ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/Z6C22C3YPM)

The big sibling of FH Clipper: the same idea (peaks never go above the ceiling), plus a wave shaping section.

## Features

- **Shapes:** Hard (with knee), Soft (tanh), Cubic, Tube (asymmetric, even harmonics), Foldback, or your own **Curve**
- **Curve editor in the display:** drag the five points of the transfer curve; dragging a point of a fixed shape turns
  it into your own curve. Double-click resets a point, mouse wheel = drive.
- **Live view:** level history (input after drive, the part above the ceiling, output) with a draggable ceiling line,
  and a trace of the latest samples on the transfer curve; clip meter in dB
- **Drive** (0 to +24 dB), **Ceiling** (−24 to 0 dB), **Knee**, **Bias** (shifts the working point), **Mix**, **Output**
- **Oversampling** Off / 2x / 4x / 8x (linear-phase FIR; the latency is reported to the host)
- **Auto Gain** (level match: the drive is compensated) and **Delta** (hear only what is clipped away)
- Factory presets, A/B, undo/redo, light and dark mode, English and German

**Zero latency** with oversampling off. The dry signal for Mix and Delta is delayed by the same latency, so Mix 0
always nulls against the input.


![FH Clipper 2](docs/screenshot.png)

Part of [Faderhaus](https://github.com/Faderhaus-vst), the free open-source plugin suite for Windows. The easiest way to install it is the Faderhaus app.

## Build

Requirements: Windows 10/11, Visual Studio 2022 (Desktop development with C++), CMake 3.22 or newer, Git.

```
git clone --recursive https://github.com/Faderhaus-vst/fh-clipper-2.git
cd fh-clipper-2
cmake -S . -B build -A x64
cmake --build build --config Release
```

## License

FH Clipper 2 is licensed under the [GNU Affero General Public License v3.0](LICENSE).

Third-party code:

- [JUCE](https://github.com/juce-framework/JUCE) (AGPLv3 / commercial dual licence) as a git submodule in `libs/JUCE`. JUCE bundles the Steinberg VST3 SDK (MIT).
- `kit/` is a copy of [PB Kit](https://github.com/Faderhaus-vst/pb-kit) and `design/` a copy of the [Design System](https://github.com/Faderhaus-vst/design-system); both are AGPLv3 and are changed there, not here.
