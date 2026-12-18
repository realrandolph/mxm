# MXM (Musica ex Machina) — Agent & Contributor Guide

MXM is a modern C++20 / Qt 6 digital audio workstation forked from LMMS. We own the entire codebase: prefer clean, minimal, unified architectures over legacy compatibility shims, and delete obsolete or superseded code aggressively.

---

## 1. Core Architectural Boundaries

- **Namespace & Naming**: All application code lives under `namespace mxm` (`mxm::gui` for Qt Widgets presentation). Static checks enforce this (`tests/scripted/check-namespace`, `tests/scripted/check-strings`).
- **Headless Core vs. Presentation**:
  - `src/core/` and `include/` core services **must remain independent of Qt Widgets** so GUI views, headless CLI rendering, unit tests, and future MCP tooling share one authoritative model.
  - Authoritative state lives in core models (`Song`, `TrackContainer`, `Track`, `MidiClip`, `MxmPluginBridge`, `WorkstationPaths`, `PluginCatalog`, `NoteProcessor`). Views render and mutate those models; never create parallel GUI-only stores.
- **Real-Time Audio Thread Safety**:
  - Never allocate on the heap, acquire blocking GUI/model locks, perform disk I/O, or touch `QWidget` objects on the audio rendering thread.
  - Cross-thread handoff uses bounded lock-free rings (`LockFreeRing`) or atomics drained on the audio or GUI thread (e.g., `MxmPluginBridge::syncGuiThread()`).

---

## 2. Current Subsystem Reference

| Subsystem | Authoritative Core | Key Notes |
| --- | --- | --- |
| **Multichannel & Surround Audio** | `AudioChannelLayout`, `AudioBuffer`, `AudioBusHandle`, `HrtfBinauralRenderer` | Channel-aware routing by `SpeakerRole`. **7.1.2 uses overhead-middle `TML`/`TMR`** (`y = 0`), explicit elevation `pan_z` (`[0, 100]`), and strictly independent `LFE` send. Optional real-time HRTF headphone monitoring and mastered stereo HRTF export. |
| **Plugin Bridge & Parameters** | `MxmBridge.h`, `MxmPluginBridge`, `PluginParameterPanel`, `Lv2ControlBase`, `Lv2UiHost` | Format-neutral bridge (`IPlugin`/`IHost`) shared by VST3, LV2, VST2, LADSPA. VST2 always uses native top-level host windows (legacy X11/Win32 embedding removed). Unified embedded parameter grid (`PluginParameterPanel`/`ControlLayout`/`ControlScrollArea`) preserving native plugin groupings (VST3 `IUnitInfo`, LV2 `pg:group`) with lazy batching and bidirectional sync across host automation, native editors, and all backing DSP instances (including duplicated-mono LV2). |
| **Workstation Paths & Catalog** | `WorkstationPaths`, `PluginCatalog` | Canonical user-level path service (`Samples`, `Presets`, `Projects`, `Vst2`, `Vst3`, `Lv2`, `Clap`) consumed by Settings → Paths, browser `Add Folder` actions, and format providers. `PluginCatalog` unifies searchable inventory, rescan progress, and `Unavailable`/`Failed`/`Blocked` diagnostics (including `.clap` detection without blocking on unfinished CLAP hosting). |
| **Track Organization** | `TrackContainer`, `Track` | Collapsible nested `TrackFolder`, organizational `TrackGroup`, and exclusive choke `muteGroup` (1–16) persisted in project XML. Strictly distinct from audio mixer buses. Effective mute resolves consistently via `Track::isEffectivelyMuted()`. |
| **Note Processing & Piano Roll** | `NoteProcessor`, `PianoRoll` | Reusable core service for quantize (strength + swing), seeded humanize, articulation (legato/staccato/trim), velocity transforms (ramp/scale/compress/fixed), scale snap, and pitch inversion. Piano Roll adds scale lock, continuous expression-lane dragging (+ Shift-drag ramps), and horizontal drag-selection auto-scroll. |

---

## 3. Neo-Machina Semantic UI Design System

MXM uses the **Neo-Machina** design language (matte obsidian/gunmetal studio surfaces with restrained semantic neon accents). All design tokens are formally recorded in **W3C Design Tokens Community Group (DTCG)** format:

- **Canonical Token Spec**: `data/themes/default/design-tokens.tokens.json`
- **C++ Tokens & Helpers**: `include/UiTheme.h` (`mxm::gui::theme`)
- **Application Stylesheet**: `data/themes/default/style.css`

### Semantic State Roles (Never Overload Conflicting States)

| State (`theme::SemanticState`) | Token | Hex | Required Non-Color Cue |
| --- | --- | --- | --- |
| **Selection** | `color.semantic.selection` | `#2EE6D6` | `▸` / 2px left accent bar + bold label |
| **Focus** | `color.semantic.focus` | `#6CF5EA` | `◎` / crisp 1px focus frame distinct from hover |
| **Active / On** | `color.semantic.active` | `#1EE68C` | `ON` / lit diode with white specular core |
| **Armed / Recording** | `color.semantic.armed` | `#FF3355` | `REC` / `ARMED` explicit text badge |
| **Muted** | `color.semantic.muted` | `#9AA6B8` | `MUTE` / speaker-off icon + checked `[M]` button |
| **Bypassed** | `color.semantic.bypassed` | `#7D8A9E` | `BYP` / unlit hollow LED with horizontal bar |
| **Warning** | `color.semantic.warning` | `#F5A623` | `WARN` / status text and icon |
| **Error / Failed** | `color.semantic.error` | `#FF5C77` | `ERR` / explicit `Failed`/`Blocked` status text |

### Mandatory UI/UX Rules

1. **Color Is Never the Sole Indicator**: Every state must remain legible in grayscale and under deuteranopia/protanopia via text, icons, shape, borders, or luminance contrast.
2. **Contrast Floors (Verified in `ModernUiLayoutTest`)**:
   - Primary text on chassis: **>= 7.0:1** (WCAG AAA)
   - Secondary labels/metadata on chassis: **>= 4.5:1** (WCAG AA)
   - All semantic state cues on chassis (normal, deuteranopia, protanopia): **>= 3.0:1**
3. **Typography & Telemetry**: Use `theme::tabularMonoFont()` for all live numeric readouts (BPM, time, dB, X/Y/Z/LFE) to prevent horizontal jitter, and `theme::microLegendFont()` for tracked uppercase micro-labels.
4. **Minimal Visual Noise**: Avoid stacked borders, decorative gradients, or competing glows that obscure content. Keep functional skeuomorphic hardware cues (knobs, faders, LEDs, soundstage panner) clean and readable.
5. **Discoverability & Accessibility**: Every interactive control must have a meaningful label or icon, concise tooltip, and `setAccessibleName(...)`.
6. **Responsiveness**: Dialogs and panels must adapt cleanly from compact minimum sizes to wide workstation monitors without clipped labels or unbounded control stretching.

---

## 4. Build, Verification & Commit Workflow

- **Warnings Are Errors**: CI builds with `-DUSE_WERROR=ON`. Treat every compiler warning as a build failure.
- **Standard Verification Commands**:
  ```bash
  cmake --build build -j12
  ctest --test-dir build/tests --output-on-failure -j4
  tests/scripted/check-namespace && tests/scripted/check-strings
  ```
- **Do NOT run `tests/scripted/verify` locally** — it modifies the user's `~/.gitconfig`. Run `check-namespace` and `check-strings` directly instead.
- **Persistence & Undo/Redo**: Preserve backward compatibility with existing `.mmp` / `.mmpz` project files, wrap user-facing model edits with `addJournalCheckPoint()`, and keep user/workstation paths (`WorkstationPaths`) strictly separate from project-owned state.
