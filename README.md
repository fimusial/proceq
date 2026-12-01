# proceq

A small Windows console tool that acts as a new, filtered audio source for one application. It finds the application by its executable name, captures its audio, applies a high-pass, low-pass and/or notch filter and plays the result on your default output device. Only Windows APIs are used, there are no third-party dependencies.

:sparkles:vibe coded:sparkles:

## Audio Flow

```
                +--> [filtered audio] --> [Output device A (Windows default)]
[Application] --+
                +--> [original audio] --> [Output device B]
```

## Usage

```
proceq <process executable name>
    [--hp <hertz>] [--hp-q <q>]
    [--lp <hertz>] [--lp-q <q>]
    [--notch <hertz>] [--notch-q <q>]
    [--order <n>]
```

```
proceq spotify.exe --hp 500 --lp 15000 --order 8
proceq spotify.exe --notch 3000 --notch-q 0.25 --order 8
```

| Argument | Description |
|---|---|
| `<process executable name>` | Executable of the application, e.g. `spotify.exe`. Required parameter. |
| `--hp <hertz>` | Enables the high-pass filter with this cutoff frequency. |
| `--hp-q <q>` | Q of the high-pass filter, from 0.1 to 18. Requires `--hp` to be provided. Default: 0.707 (flat). |
| `--lp <hertz>` | Enables the low-pass filter with this cutoff frequency. |
| `--lp-q <q>` | Q of the low-pass filter, from 0.1 to 18. Requires `--lp` to be provided. Default: 0.707 (flat). |
| `--notch <hertz>` | Enables the notch (band-stop) filter centered on this frequency. |
| `--notch-q <q>` | Q of the notch filter, from 0.1 to 18. Requires `--notch` to be provided. Higher is narrower (width is about frequency / Q). Default: 4. |
| `--order <n>` | Order of all filters, an even number from 2 to 16. Higher is steeper (about 6 dB per octave per order). Default: 2. |

- Without `--hp`, `--lp` and `--notch` the audio is passed through unchanged.
- When both are given, `--hp` must be lower than `--lp`.
- Frequencies must be below half of the sample rate of the output device (for example 24000 Hz at 48 kHz).
- For the high-pass and low-pass filters Q is the gain at the cutoff frequency, whatever the order: the default 0.707 is -3 dB (a flat Butterworth response), 1 is 0 dB, and anything above 0.707 adds a resonance peak there (+25 dB at 18).
- For the notch filter Q sets the width of the stop band (its -3 dB edges), `--order` sets how steep the edges are. The notch has `n` second-order sections.

## Requirements and notes

- The filtered audio is played on the default output device, while the application keeps playing its original audio wherever it is set to.
- To hear only the filtered version, set the application's output to a different (muted) device in Windows Settings > System > Sound > Volume mixer.
- **Do not set the application to the default output device if you want to avoid hearing both versions at once!**
- Windows 10 build 20348 or newer, or Windows 11 (per-process audio capture).
- Filters need the output device to use the 32-bit float format, which is the Windows default.

## Build

See `tasks.json` for MSVC build examples (debug and release)
