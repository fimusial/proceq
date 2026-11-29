# proceq

A small Windows console tool that acts as a new, filtered audio source for one application. It finds the application by its executable name, captures its audio, applies a high-pass and/or low-pass filter and plays the result on your default output device. Only Windows APIs are used, there are no third-party dependencies.

:sparkles:vibe coded:sparkles:

## Audio Flow

```
                  +--> [original audio ]--> [ Output device X ]
                  |
[ Application ] --+
                  |
                  +--> [ high-pass & low-pass filters ] --> [ Default output device Y ]
```

## Usage

```
proceq <process executable name> [--hp <hertz>] [--lp <hertz>] [--order <n>]
```

| Argument | Required | Description |
|---|---|---|
| `<process executable name>` | yes | Executable of the application, e.g. `spotify.exe`. |
| `--hp <hertz>` | no | Enables the high-pass filter with this cutoff frequency. |
| `--lp <hertz>` | no | Enables the low-pass filter with this cutoff frequency. |
| `--order <n>` | no | Filter order, an even number from 2 to 16. Higher is steeper (about 6 dB per octave per order). Default: 2. |

- Without `--hp` and `--lp` the audio is passed through unchanged.
- When both are given, `--hp` must be lower than `--lp`.
- Cutoff must be below half of the sample rate of the output device (for example 24000 Hz at 48 kHz).

## Example

```
proceq spotify.exe --hp 500 --lp 15000 --order 8
```

## Requirements and notes

- The filtered audio is played on the default output device, while the application keeps playing its original audio wherever it is set to.
- To hear only the filtered version, set the application's output to a different (muted) device in Windows Settings > System > Sound > Volume mixer.
- **Do not set the application to the default output device if you want to avoid hearing both versions at once!**
- Windows 10 build 20348 or newer, or Windows 11 (per-process audio capture).
- Filters need the output device to use the 32-bit float format, which is the Windows default.


## Build

See `tasks.json` for MSVC build examples (debug and release)
