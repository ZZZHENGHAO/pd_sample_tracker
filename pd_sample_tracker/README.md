# pd_sample_tracker

A sample-based tracker for the [Playdate](https://play.date) handheld console.

## Features

| Feature | Details |
|---|---|
| **Tracker** | 8-track step sequencer, up to 64 steps per pattern, 16 patterns per project |
| **Sample engine** | 16 sample slots, up to 4 s per sample (mono or stereo WAV, 16-bit PCM) |
| **Sample editor** | Waveform view, trim start/end, loop region, one-shot vs. loop playback |
| **Recorder** | Record from the built-in microphone, preview, then save as a WAV file |
| **Projects** | 128 project slots; auto-saved on pause and app exit |
| **Import** | Drop any 16-bit PCM WAV into the `samples/` data folder; they appear in the browser on next launch |

---

## Controls at a glance

### Tracker (main screen)

| Control | Play mode | Edit mode |
|---|---|---|
| **A** | Toggle play/stop | Preview step under cursor |
| **B** | Enter edit mode | Return to play mode |
| **D-pad L/R** | Switch pattern | Move cursor left/right (track) |
| **D-pad U/D** | — | Move cursor up/down (step) |
| **Crank** | Adjust BPM (5°/unit) | Change sample slot on cursor cell (15°/unit) |
| **Menu** | Switch screens | Switch screens |

### Sample Browser

| Control | Action |
|---|---|
| **A** | Open sample editor for selected slot |
| **B** | Back to tracker |
| **D-pad / Crank** | Scroll list |

### Sample Editor

| Control | Action |
|---|---|
| **Up / Down** | Move between fields (Trim Start, Trim End, Loop Start, Loop End, Loop Mode) |
| **Crank** | Adjust selected field value |
| **A** | Preview sample with current trim/loop settings |
| **B** | Back to sample browser |

### Recorder

| Control | Action |
|---|---|
| **A** | Start recording / Stop recording / Save to sample slot |
| **B** | Back (idle), Cancel (recording), Discard take (stopped) |

### Project Browser

| Control | Action |
|---|---|
| **A** | Load selected project |
| **B** | Save current project to selected slot |
| **D-pad / Crank** | Scroll through 128 slots |

### Pattern Arranger

| Control | Action |
|---|---|
| **A** | Select pattern for editing |
| **L** | Add new pattern |
| **R** | Remove last pattern |
| **B** | Back to tracker |

---

## Step data format

Each step cell stores 6 bytes:

| Field | Range | Notes |
|---|---|---|
| `sample` | 0–16 | 0 = empty; 1–16 = sample slot (1-indexed) |
| `note` | 0–127, 0xFF | MIDI note; 0xFF = use C4 (natural pitch) |
| `volume` | 0–255 | 0xFF = full volume |
| `pan` | 0–255 | 128 = centre |
| `fx` | see below | FX command byte |
| `fx_param` | 0–255 | FX argument |

**FX commands**

| Code | Mnemonic | Effect |
|---|---|---|
| `0x00` | — | No effect |
| `0x01` | `Vxx` | Set volume to `xx` |
| `0x02` | `Pxx` | Set pan to `xx` |
| `0x03` | `Rxx` | Retrigger every `xx` ticks |
| `0x04` | `RE` | Play sample in reverse |

---

## Project file format

Binary layout saved to `Data/<bundle-id>/projects/project_NNN.bin`:

```
[4]  magic  = "PRJT"
[N]  Project struct
```

The project index (`projects/index.bin`) tracks names and used/empty state for all 128 slots.

---

## Sample import workflow

1. Place 16-bit PCM WAV files (mono or stereo, any sample rate) in  
   `Data/<bundle-id>/samples/` on the Playdate SD card.
2. Launch the tracker — the files are discovered automatically and fill the first available slots.

---

## Building

Requires the [Playdate SDK](https://play.date/dev/) with `PLAYDATE_SDK_PATH` set.

```bash
# Simulator
mkdir build_sim && cd build_sim
cmake .. && make

# Device
mkdir build && cd build
cmake -DCMAKE_TOOLCHAIN_FILE=$PLAYDATE_SDK_PATH/C_API/buildsupport/arm.cmake ..
make
```

---

## Memory budget

| Item | Size |
|---|---|
| App struct | ~3 KB |
| Project (16 patterns × 8 tracks × 64 steps) | ~50 KB |
| 16 samples × 4 s mono 16-bit | ~5.5 MB (worst case, fully loaded) |
| Recording buffer (4 s mono) | ~345 KB |
| **Total (worst case)** | ~6 MB — well within Playdate's 16 MB |

---

## Licence

MIT
