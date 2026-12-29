<div align="center">
  <img src="branding/README-banner.png" alt="MXM — Musica ex Machina" width="640">
  <p><b>Musica ex Machina</b> — pronounced <i>“Mix 'em”</i></p>
  <p><a href="https://github.com/realrandolph/mxm/releases"><b>Download MXM</b></a></p>
</div>

MXM is a free, open-source music production workstation for composing, recording,
mixing, and sharing your music. An improved and modernized fork of [LMMS](https://lmms.io/),
it brings familiar creative tools together with modern routing and native surround sound.

## Make music with MXM

- **Compose and arrange:** Create melodies, beats, patterns, and automation with
  the Piano Roll, Pattern Editor, and Song Editor.
- **Expressive note tools:** Lock notes to scales, quantize with swing, humanize
  timing, refine articulation, and draw smooth expression ramps.
- **Record audio and MIDI:** Capture performances directly into your project
  with input monitoring and flexible recording start options.
- **Mix in native surround:** Work in stereo, 5.1, 7.1, or 7.1.2 overhead
  layouts with HRTF headphone monitoring and binaural export.
- **Shape your sound:** Use built-in synths and effects, or expand your palette
  with VST2, VST3, LV2, LADSPA, and SoundFont2 plugins.
- **Route creatively:** Connect mixer channels, sends, sidechains, and plugin
  I/O freely with automatic plugin delay compensation.
- **Organize big sessions:** Collapse tracks into nested groups and exclusive
  mute groups without altering mixer routing.
- **Import Ableton projects:** Bring in Live `.als` sets and `.zip` folders with
  translated tracks, routing, media, and stock effects or instruments.
- **Version with Remixes:** Keep automatic save history, branch into Project
  Remixes with live change counters, and discard edits safely.
- **Always-on recovery:** Background saving resumes your last working state
  after restarts or crashes—with no nagging popup prompts.
- **Share anywhere:** Bundle projects, samples, and history into one `.mxmp`
  file, or export stereo and surround WAV, FLAC, MP3, and MIDI.
- **Tailored workspace layouts:** Save global and per-project arrangements,
  resume your last layout, and tile or edge-snap open editors.

## Screenshots

<div align="center">
<table>
  <tr>
    <td align="center" valign="middle">
      <img src="branding/screenshots/full-tiled-workspace.png" alt="Full tiled MXM workspace with Song-Editor, Mixer, and Piano Roll" width="390">
      <br>
      <sub><em>Tiled workspace with Song-Editor, surround Mixer, and Piano Roll</em></sub>
    </td>
    <td align="center" valign="middle">
      <img src="branding/screenshots/project-history.png" alt="MXM Project History and Remixes window" width="390">
      <br>
      <sub><em>Project History &amp; Remixes with live change tracking</em></sub>
    </td>
  </tr>
  <tr>
    <td align="center" valign="middle">
      <img src="branding/screenshots/ableton-import.png" alt="MXM Ableton Live import compatibility report" width="390">
      <br>
      <sub><em>Ableton Live import compatibility report &amp; asset relinking</em></sub>
    </td>
    <td align="center" valign="middle">
      <img src="branding/screenshots/instrument-window.png" alt="MXM TripleOscillator instrument window with spatial panning" width="240">
      <br>
      <sub><em>Redesigned instrument window with spatial panning</em></sub>
    </td>
  </tr>
</table>
</div>

## Supported Plugins

MXM hosts external plugins alongside its built-in instruments and effects. The following packages and formats have been tested with MXM:

- **Native (MXM)**
  - **Instruments:** Built-in synths (`.xpf presets supported`), ZynAddSubFX (`.xiz presets supported`), SF2/SF3/GIG/PAT players (`.sf2`, `.sf3`, `.gig`, `.pat presets supported`)
  - **Effects:** Built-in effects (`.xpf presets supported`)
- **VST3** (`.vstpreset presets supported`)
  - **Instruments:** Surge XT (`.fxp presets supported`), Zebralette3 (`.h2p presets supported`)
  - **Effects:** Dragonfly Reverb, Surge XT Effects, ZamAudio
- **LV2**
  - **Instruments:** Calf Studio Gear, Geonkick, Surge XT, ZynAddSubFX
  - **Effects:** Ardour Audio Plugins, Calf Studio Gear, Dragonfly Reverb, LSP Plugins, Surge XT Effects, x42 Plugins, ZamAudio
- **LADSPA (bundled)**
  - **Effects:** Calf (`veal`), CAPS, CMT, SWH, TAP

## Installation

Download the package for your computer from the [Releases page](https://github.com/realrandolph/mxm/releases).
Alpha releases are marked as pre-releases.

- **Windows:** Run the installer for your processor architecture and follow the prompts.
- **macOS:** Open the appropriate disk image for Intel or Apple Silicon and drag MXM to Applications.
- **Linux:** Download the AppImage for your architecture, make it executable, and open it.

MXM is distributed under the [GNU General Public License](LICENSE.txt).
