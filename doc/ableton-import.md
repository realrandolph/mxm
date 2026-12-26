# Ableton Live Project Import & Extensible DAW Import Architecture

MXM includes a headless, extensible DAW project import engine (`ProjectImportService`) that converts foreign project files directly into native MXM `DataFile` XML through `NativeProjectBuilder`. **Ableton Live** is the first supported DAW adapter (`AbletonImportAdapter`).

There is no universal intermediate project format and no second persistence schema. Imported projects open through the standard `ProjectSessionController` lifecycle (`ProjectSourceKind::ForeignImport`) as unsaved native MXM projects, participating in working-state recovery, Project History, and `.mmp` / `.mmpz` / `.mxmp` saving.

---

## Supported Ableton Live Inputs

- **Formats**: Standalone Ableton Live Sets (`.als`, gzip-compressed or plain XML) and `.zip` archives of Ableton project folders (including *Collect All and Save*).
- **Versions**: Ableton Live **9, 10, 11** (`<MasterTrack>`) and **12** (`<MainTrack>`).
- **Multi-Set Archives**: When a `.zip` contains multiple `.als` files, `inspectCandidates()` lists them (ignoring `__MACOSX/`) so the user can choose which set to import.
- **Shared Core**: Both `.als` and `.zip` inputs use the exact same `convertLiveSetXml()` conversion implementation; container handling only controls how the `.als` bytes and bundled media are accessed.

---

## Compatibility Coverage

### Mapped Features
| Feature | MXM Mapping |
| --- | --- |
| Tempo & Time Signature | `head/@bpm`, `timesig_numerator`, `timesig_denominator` |
| Master / Main Track | Master volume (`head/@mastervol`) and mixer channel `0` |
| Track Order, Names & Colors | Preserved via `track/@name` and `track/@color` (palette index mapped to hex) |
| Group Tracks | Nested organizational `TrackFolder` definitions (`<folders>`) |
| MIDI Tracks & Clips | `InstrumentTrack` + `MidiClip` with `pos`, `len`, `muted`, `color`, and notes (`pos`, `len`, `key`, `vol` at 48 ticks/beat) |
| Audio Tracks & Clips | `SampleTrack` + `SampleClip` with timing, `muted`, `color`, `sample_rate`, and staged media under `resources/` |
| Mixer Channels & Return Tracks | Dedicated mixer channel per track (carrying linear fader volume while track `vol` stays at unity `100` to avoid double gain), Return tracks as aux channels, Master output sends (`<send channel="0" amount="1"/>` unless `AudioOut/None` / `SendsOnly`), and positional/ID return sends (`<send>`) |
| Third-Party Plugins | Matched safely against `PluginCatalog` (VST3 / VST2 / AU metadata, including `AuPluginDevice`) without loading binaries from the archive |
| Automation Envelopes | Imported as automation clip keyframes where present |

### Stock Ableton Device Translation (Native MXM Equivalents)

Stock Ableton Live effects and instruments are translated directly into editable native MXM plugins via typed helpers on `NativeProjectBuilder` (reusable by all DAW import adapters). Each translated device emits a `PartialConversion` diagnostic describing the target plugin and key mapped parameters.

| Ableton Live Device | Native MXM Plugin | Control Tag | Mapped Parameters |
| --- | --- | --- | --- |
| `Reverb`, `Hybrid`, `HybridReverb` | `reverbsc` (ReverbSC) | `ReverbSCControls` | `DecayTime` (ms) → `size`, `HiFilterFreq`/`ShelfHiFreq` → `color`, `DryWet` (or Live 9 `MixDirect`/`MixDiffuse`/`MixReflect`) → `wet`, `On` |
| `Compressor2`, `GlueCompressor`, `Limiter` | `compressor` (Compressor) | `CompressorControls` | `Threshold` (linear→dB on `Compressor2`, dB on `GlueCompressor`) / `Ceiling` (dB on `Limiter`), `Ratio`, `Attack` (ms), `Release` (ms), `Knee`, `Gain` → `outGain`, `GainCompensation` → `autoMakeup`, `AutoReleaseControlOnOff` → `autoRelease`, `Model` → `peakmode`, `LookAhead` → `lookahead`/`lookaheadLength`, `DryWet` → `mix` (`wet="1"`), `limiter` mode |
| `Eq8` | `eq` (Equalizer) | `Eq` | `GlobalGain` → `Outputgain`, `Bands.0`–`Bands.7` (`IsOn`, `Mode` incl. 12/48 dB slopes, `Freq`, `Gain`, `Q` converted via RBJ octave-bandwidth formula) |
| `FilterEQ3` | `eq` (Equalizer) | `Eq` | `GainLo`/`GainMid`/`GainHi`, `FreqLo`/`FreqHi` (low shelf / peak / high shelf) |
| `Delay`, `CrossDelay`, `SimpleDelay`, `PingPongDelay`, `FilterDelay` | `delay` (Delay) | `Delay` | `SyncModeLeft`/`BeatDelayEnumL` (BPM-synced) or `MsDelayLeft` / `DelayLine_TimeL` / `TimeL` → `DelayTimeSamples`, `Feedback` → `FeebackAmount`, `DryWet` → `wet` |
| `AutoFilter` | `dualfilter` (Dual Filter) | `DualFilterControls` | `Frequency` (Hz, Live 10+) or `Cutoff` (MIDI pitch→Hz, Live 9) → `cut1`, `Resonance` → `res1`, `FilterType` (incl. Notch→`4`) → `filter1`, `DryWet` → `wet` |
| `Chorus`, `Chorus2`, `Flanger`, `Phaser`, `PhaserNew` | `flanger` (Flanger) | `Flanger` | `DelayTime`/`CenterFrequency`, `Lfo_Rate` (converted to period seconds for `FlangerEffect`), `Lfo_Amount`/`LfoAmount`, `Feedback`, `DryWet` → `wet` |
| `Redux`, `Redux2` | `bitcrush` (Bitcrush) | `bitcrushcontrols` | `BitDepth` → `levels`, `SampleRate` → `rate`, `DryWet` → `wet` |
| `Saturator`, `Overdrive` | `slewdistortion` (Slew Distortion) | `SlewDistortionControls` | `PreDrive`/`Drive` → `drive1`, `PostClip` → `outVol1`, `DryWet` → `mix1` (`wet="1"`) |
| `StereoGain` (Utility) | `amplifier` (+ `stereoenhancer` if width != 1.0) | `AmplifierControls`, `stereoenhancercontrols` | `Gain` (dB) → `volume`, `Balance` → `pan`, `StereoWidth` → `width` |
| `FrequencyShifter`, `Shifter` | `frequencyshifter` (FrequencyShifter) | `FrequencyShifterControls` | `Coarse` + `Fine` → `freqShift`, `DryWet` → `mix` (`wet="1"`) |
| `MultibandDynamics` | `lomm` (LOMM) | `LOMMControls` | Full 3-band parameter map: `SplitMidHigh`/`SplitLowMid` (+ enables), `Active*`, `InputGain*`, `Gain*`, `OutputGain`, `Above/BelowThreshold*`, `Above/BelowRatio*` (`0`→`1:1`), `Attack*`, `Release*`, `GlobalTime`, `GlobalAmount`, `SoftKnee` → `knee` |
| `Gate` | `compressor` (Compressor) | `CompressorControls` | Gate approximation (`threshold`, `ratio` 10:1, `attack`, `release`) |
| `OriginalSimpler`, `Simpler` | `audiofileprocessor` (AudioFileProcessor) | `audiofileprocessor` | Sample resolved & staged into `resources/` (`src`, `looped`, `sframe`, `eframe`) |
| `Operator` | `opulenz` (OpulenZ) | `opulenz` | 2-op FM synth approximation |
| `UltraAnalog`, `InstrumentVector`, `Wavetable`, `Drift` | `tripleoscillator` (TripleOscillator) | `tripleoscillator` | Subtractive 3-oscillator synth approximation |
| `AudioEffectGroupDevice`, `InstrumentGroupDevice` | Flattened rack traversal | — | Recursively translates nested `Branches/*/DeviceChain/*/Devices` |

### Explicit Nonfatal Diagnostics
Missing or unsupported capabilities never silently disappear or block import when a valid project can be produced. Each emits a structured `ImportDiagnostic`:
- **Missing or Ambiguous Assets (`MissingAsset`)**: Sample files not found on disk/archive, or multiple matching filenames inside a ZIP archive (MXM never silently guesses). Supports explicit relinking via `relinkAndRebuild()`.
- **Unavailable Plugins (`UnavailablePlugin`)**: Third-party plugins absent from MXM's `PluginCatalog`. The track is preserved with a default fallback (`tripleoscillator` for instruments).
- **Translated Devices & Racks (`PartialConversion`)**: Stock Ableton devices translated to native MXM plugins and flattened Effect/Instrument Racks (noting exact DSP character may differ slightly and parallel branch mixing / macro bindings are not preserved).
- **Truly Unsupported Devices (`UnsupportedFeature`)**: Devices without an MXM equivalent (e.g., *Drum Rack*, Max for Live `MxDevice*`, *Looper*, MIDI-only devices) as well as any unrecognized device tag under `<Devices>` — zero devices are ever silently omitted.
- **Session View Clips (`UnsupportedFeature`)**: Non-empty Session View clip slots (MXM currently imports Arrangement View clips).
- **Audio Warping (`PartialConversion`)**: Complex warp markers (`IsWarped="true"` with >2 markers); clips are imported unwarped.
- **Automation Target Binding (`PartialConversion`)**: Keyframes are imported as unlinked automation clips pending manual target reassignment.

---

## Security & Resource Safety

All archive and XML operations run through `mxm::ArchiveUtil` with strict untrusted-input validation:
- Rejects path traversal (`..`, `.`), leading `/`, backslashes, Windows drive letters, and NUL bytes.
- Rejects symbolic link entries (`((externalAttr >> 16) & 0170000) == 0120000`).
- Enforces bounded entry counts, single-file size caps, total uncompressed byte caps, and compression-ratio limits to defeat zip/gzip bombs.
- Verifies CRC-32 checksums on all ZIP entries.
- Never installs, executes, or loads plugin binaries (`.dll`, `.so`, `.dylib`, `.vst3`, `.exe`, etc.) supplied inside imported archives.
- Automatically cleans up isolated staging directories (`<appDataRoot>/Import Staging/<uuid>`) on cancellation or fatal error.

---

## Adding a New DAW Import Adapter

1. Implement `mxm::IProjectImportAdapter` (`include/ProjectImportAdapter.h`):
   - `info()` — unique `id`, display name, file extensions, and dialog filter.
   - `canHandle(sourcePath)` — quick extension/header check.
   - `inspectCandidates(sourcePath, candidatesOut, errorOut)` — list selectable projects.
   - `convert(sourcePath, options, stagingDir, callbacks, reportOut)` — parse source format, stage accessible media into `stagingDir/resources/`, emit native XML via `NativeProjectBuilder`, and record structured diagnostics.
2. Register the adapter with `ProjectImportService::instance().registerAdapter(std::make_unique<MyDawAdapter>())`.

No changes are required to `ProjectSessionController`, `NativeProjectBuilder`, or existing adapters.
