# Audio channel layouts and capture

MXM stores and records audio with a runtime channel count. A take is no longer
silently reduced to stereo when the capture device provides more channels.

## Metadata

`mxm::SampleBuffer` keeps frame count, sample rate, channel count, channel order
and `mxm::AudioChannelLayout` as separate pieces of metadata. Standard layouts
have explicit speaker roles:

| Layout | Channels | Order |
| --- | --- | --- |
| Mono | 1 | FC |
| Stereo | 2 | FL, FR |
| 5.1 | 6 | FL, FR, FC, LFE, BL, BR |
| 7.1 | 8 | FL, FR, FC, LFE, BL, BR, SL, SR |

A device or file without speaker information produces a **discrete** layout.
A six-channel discrete recording is six channels in capture order; it is not
assumed to be 5.1. Project files store `channels` and `channel_layout` next to
the existing embedded sample data, so old stereo projects load unchanged.

## Capture

* SDL opens the selected input device per track and captures its first two
  channels (duplicating mono to stereo). PortAudio captures every channel
  reported by its configured device.
* JACK exposes audio inputs through the per-track source assignment and
  registers input ports for each recordable track. Its capture channel count is
  not configured globally.
* Backends without capture support report that explicitly through
  `AudioDevice::supportsCapture()`.
* `AudioEngine::pushInputFrames()` accepts planar or interleaved blocks with a
  runtime channel count. Capture data is handed to the render thread through a
  bounded single-producer/single-consumer ring; buffers are preallocated by
  `AudioEngine::setInputChannels()` and never grow on the audio callback.
* Vorbis multichannel imports are reordered from the Vorbis I channel order to
  MXM's canonical WAV/SMPTE-style order before storage, so speaker roles and
  downmixes stay correct.

## Recording and storage

`SampleCapture` copies audio into a bounded, preallocated ring buffer. A writer
thread drains the ring to a temporary WAV file, so a take is not limited by
memory and the audio callback does not allocate or perform file I/O. Queue
overflow, disk errors and the number of recorded frames are exposed through
`SampleCapture`. `SampleTrack::stopRecording()` finalizes the take on the UI
thread and reports overflow or disk failures in the project error list.

## Import and export

File import preserves the channel count and, when the file carries a channel
mask, the speaker roles. The clip context menu offers **Export sample...**,
which writes the stored channels to a WAV file and writes the known speaker
roles into the file's channel mask. Multichannel clips are never exported as
silently truncated stereo.

## Native track, bus and master layouts

Instrument tracks, sample tracks, mixer channels and the master bus each own a
`mxm::AudioChannelLayout`. The layout is independent of the channel count and
carries explicit speaker roles. The UI offers these presets:

| Preset | Channels | Order |
| --- | --- | --- |
| Mono | 1 | FC |
| Stereo | 2 | FL, FR |
| 3.0 | 3 | FL, FR, FC |
| 4.0 | 4 | FL, FR, BL, BR |
| 5.0 | 5 | FL, FR, FC, BL, BR |
| 5.1 | 6 | FL, FR, FC, LFE, BL, BR |
| 6.1 | 7 | FL, FR, FC, LFE, BL, BR, BC |
| 7.1 | 8 | FL, FR, FC, LFE, BL, BR, SL, SR |
| 7.1.2 | 10 | FL, FR, FC, LFE, BL, BR, SL, SR, TFL, TFR |

The engine itself is not limited to these presets. A loaded `discrete:N` or
`roles:...` layout stays selectable in the project and is allocated at its
runtime channel count (up to `MaxChannelsPerAudioBuffer`).

Project files store `channel_layout` on the track element and on every
`mixerchannel` element. Projects without the attribute load as stereo.

## Routing and conversion

Every track output (`AudioBusHandle`) and mixer channel renders into a planar
`AudioBuffer` whose logical channel count is the selected layout. Sends and
receives are converted between layouts by speaker role:

* matching roles map one-to-one, including LFE;
* stereo sources feed the destination front pair;
* mono sources feed FC when the destination has it, otherwise the front pair;
* surround sources fold to stereo with the documented gains below;
* discrete layouts map by channel index, and extra source channels are folded
  into the destination instead of being discarded;
* hardware output layouts are bound to the standard speaker order for their
  channel count.

This conversion is implemented by `addFrameConverted()` and
`addPlanarConverted()`. The mixer uses a fast same-layout path for stereo.

A send can replace layout conversion with an explicit
`mxm::AudioChannelMapping`: a list of source-to-destination channel
connections, each with its own gain. Connections may fan out or sum into one
destination channel, and an explicit mapping with no connections intentionally
silences the send. Mixer sends and plugin bus mappings use the same model.

The mixer context menu edits or resets a send's mapping. Project files store
the connections on the `send` element. If a project is loaded with a layout
that no longer fits a saved mapping, the mapping is kept exactly as saved,
the send contributes no audio, and the mixer reports the validation error in
the send tooltip and mapping menu. Resetting the send returns it to automatic
speaker-aware conversion. Mappings are never silently replaced or truncated.

The track pan controls support both stereo left/right balance (`pan`) and 2D
surround positioning (`pan_y` front/back depth and `lfe` subwoofer send) on
instrument and sample tracks. At default neutral settings (`pan_y = 0`,
`lfe = 0`), stereo tracks and native multichannel clips pass through untouched.
When a track uses a surround layout (`> 2` channels), the track window reveals
an interactive 2D surround panner and vertical LFE send slider backed by
`computeSurroundPanGains()`. Mixer strips display a clickable channel-layout
badge and expand to per-channel peak meters (with an amber-tinted LFE column)
for surround and discrete layouts.

Stereo-only effects and plugins still receive the front stereo pair. Remaining
surround channels pass through the effect chain untouched, so a stereo plugin
never silently removes surround content. Stereo instrument plugins feed the
front pair of a surround track bus; native multichannel instrument outputs are
routed through the plugin bus contract below.

## Plugin buses

Native plugin adapters report every main, auxiliary and sidechain audio bus
with a stable id, name, channel count and explicit channel layout. The bridge
maps the adapter's flat channel lists back onto those buses and exposes
bus-indexed planar in/out views to the host. The main track or mixer bus is
selected by default; auxiliary inputs such as sidechains are addressed by their
stable bus index, and auxiliary outputs can be read independently instead of
being truncated into the main output.

LV2 buses come from the port-groups extension: group symbols are the stable
endpoint ids, `pg:mainInput`/`pg:mainOutput` select the main buses, and
`pg:element` channel designations determine channel order and speaker roles.
Sidechain ports or groups become auxiliary inputs. Ports without group metadata
form a single bus per direction and use conventional mono/stereo layouts for
one or two channels, or a discrete layout for wider buses. Ambisonic and
mid-side groups, and designations without an MXM speaker role, are exposed as
discrete channels and reported through `audioBusLimitations()` rather than
being guessed. A mono LV2 effect is run as two linked instances whose channels
form one stereo bus endpoint, so left and right are still processed
independently and both instance states are saved and restored. Their controls
remain linked, and instance-access UIs stay disabled when two instances exist.

Plugin channels are converted with the same speaker-role rules as mixer sends.
Input channels the plug-in does not consume stay untouched on the host side;
output channels the host layout cannot represent fold into the front pair.
Effect wet/dry mixing is applied only to channels the plug-in writes, so
unprocessed surround channels remain pass-through. Native adapters must report
their audio buses; the bridge never synthesizes a main bus as a fallback. A
missing or inconsistent flat channel list is reported explicitly through
`audioBusLimitations()`, and the unrepresented channels are not connected.

## Plugin bus routing

Plugin bus assignments are part of the project. Each auxiliary input or output
bus is referenced by its stable adapter id and routed to or from a mixer
channel, with automatic speaker-aware conversion or an explicit channel
mapping. The mixer compiles those assignments together with its channel sends
and track buses into one prepared execution graph:

* auxiliary outputs are mixed into their destination channel and participate in
  the same dependency scheduling as channel sends;
* sidechain inputs are scheduled after their source channel has rendered, so
  track effects and instruments receive the current block rather than stale
  audio from an earlier period;
* an instrument has no hosting audio signal, so both its main and auxiliary
  input buses are assignable; an effect's main input remains implicitly fed by
  the hosting track or mixer channel;
* instruments run inside their track bus's graph job. The bus is queued only
  after every routed input channel has rendered, and the instrument's main
  output still reaches the same bus in that block;
* cycles that pass through plugin buses are rejected together with ordinary
  mixer-send cycles;
* invalid saved buses or mappings stay visible in the plugin's routing editor
  and contribute no audio until repaired.

The plugin routing editor is available from an effect's context menu and from
the native instrument view. Assignments are saved in the plugin/effect state,
while the mixer-owned prepared graph is rebuilt outside the render callback.

## Dependency-aware multicore execution

`AudioEngine::renderStageGraph()` and `Mixer::processGraph()` execute each
render period as a single dependency-aware DAG without a global
instrument-to-effect barrier:

* active play handles (`NotePlayHandle`, `SamplePlayHandle`, `SampleRecordHandle`)
  register as dependencies of their owning `AudioBusHandle`;
* as soon as a track's play handles and routed sidechain inputs complete, its
  `AudioBusHandle` (instrument + track effects) becomes immediately runnable and
  feeds downstream `MixerChannel`s into Master through `Mixer::CompiledTopology`;
* `AudioEngineWorkerThread::JobQueue` uses a bounded, lock-free Vyukov MPMC ring
  (`LockFreeRing`) with epoch-based worker wakeups and a dedicated render-thread
  affinity ring (`ThreadableJob::requiresRenderThread()`), eliminating $O(N^2)$
  global job-array scanning and lost wakeups;
* `MxmPluginBridge` uses the same bounded `LockFreeRing` for multi-producer MIDI
  event handoff and stably orders events by `sampleOffset` on the audio thread
  with zero mutexes and zero heap allocations.

## Plugin delay compensation

`Mixer` derives sample-accurate plugin delay compensation (PDC) directly from
its authoritative routing topology (track buses, mixer sends, and prepared
plugin bus routes) without maintaining a second mutable graph:

* plugin latency and dynamic latency-change notifications flow through the
  common `MxmBridge` capability contract (`IPlugin::latencySamples()`,
  `IPlugin::refreshLatency()`, `IHost::latencyChanged()`), implemented by
  VST3, VST2, LV2, LADSPA, and built-in plugins with lookahead;
* channel-count-independent planar delay lines (`AudioDelayLine` and
  `AudioDelayCompensator`) are prepared outside the render callback under
  `AudioEngine::requestChangesGuard()`, preserving ring-buffer contents when
  parameters do not change and allocating nothing when delay is zero;
* parallel tracks, mixer sends, sidechain/main plugin inputs, auxiliary plugin
  outputs, effect wet/dry mixes, and pass-through surround channels are all
  aligned in phase across mono, stereo, surround, and discrete layouts;
* `ProjectRenderer` trims the leading `Mixer::totalLatencySamples()` preroll
  and flushes the matching tail so offline exports align with timeline frame 0;
* `Mixer` exposes a single sample-based latency view (`totalLatencySamples()`,
  `channelLatencySamples()`, `busLatencySamples()`, `pathLatencyToMaster()`)
  consumed by `RecordingSession` per track: unmonitored audio takes align
  against master playback latency, while monitored audio and live MIDI tracks
  subtract `pathLatencyToMaster()` so monitored paths and hardware latency are
  never double-counted.

## Playback and monitoring

Sample playback preserves the native sample channel layout when the track bus
is multichannel: the sample is rendered at its stored channel count, resampled
per channel, and converted directly into the bus layout. When no multichannel
destination exists, stored surround clips are folded explicitly to stereo:

| Source channel | Stereo mapping |
| --- | --- |
| FL | left |
| FR | right |
| BL, SL | left at -3 dB |
| BR, SR | right at -3 dB |
| FC, FLC, FRC | both at -3 dB |
| LFE | both at -6 dB |
| BC, top channels | both at -3 dB |
| mono | both unchanged |
| discrete channel 0/1 | left/right |
| other discrete channels | alternate left/right at -3 dB |

The mapping is implemented by `downmixFrameToStereo()` and `downmixToStereo()`.
It is applied at clip thumbnails, input monitoring and any boundary that only
accepts stereo; stored recordings keep their original channels.

## Master rendering and export

The master bus mixes in its selected layout. Hardware devices map the master
layout to their configured output channel count, so multichannel interfaces
receive channels in the standard order for that count. JACK track buses expose
one port per logical channel (named by speaker role) instead of a fixed L/R
pair.

WAV and FLAC export use the master layout channel count and write the speaker
mask for multichannel WAV through libsndfile. Encoders that only support stereo
(MP3, and OGG in this version) receive an explicit surround-to-stereo downmix
rather than truncated or zero-filled channels.

## HRTF binaural monitoring and export

`mxm::HrtfBinauralRenderer` provides real-time-safe spherical-head binaural
spatialization (Woodworth-Schlosberg fractional ITD, Brown-Duda head-shadow ILD,
pinna front/rear/height spectral cues, and symmetric low-passed LFE) for stereo
headphone users working on surround-native projects:

* **Live headphone playback:** The Master mixer strip exposes an **HRTF** toggle
  (also available from the Master context menu) wired to
  `AudioEngine::setHrtfEnabled()`. When enabled on a surround master layout,
  stereo device callbacks receive live binaural audio while the native surround
  master mix and offline surround exports remain unaltered.
* **Mastered stereo binaural export:** `ExportProjectDialog` offers **Mastered
  stereo (HRTF binaural)** (and the CLI `render` / `rendertracks` subcommands
  accept `--hrtf`), setting `OutputSettings::setHrtfBinaural(true)` so surround
  projects export as phase-continuous 2-channel stereo binaural masters in WAV,
  FLAC, OGG, or MP3.
