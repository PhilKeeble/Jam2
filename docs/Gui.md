# Jam2 GUI

Running `jam2` with no arguments is the normal way to use Jam2. The GUI and persistent local audio engine live in one application process; starting, joining, leaving, and changing peer membership attach or detach the direct UDP session without reopening an unchanged audio device. All connection strategies use the same authenticated typed binary control streams over the UDP multiplex for shared settings, song grid edits and looper arrangement sync. Audio travels directly between peers over UDP.

Names are mandatory: 1 to 8 Unicode letters after NFC normalization, with no digits, spaces or symbols. Duplicate names are allowed. Peer controls and popups use these names; internal identities remain distinct.

## Start A Jam

On the creator's machine:

1. Open `jam2`.
2. In **Start Jam**, enter your name. **Save Defaults** in either Start Jam or Join Jam updates your name in Settings and fills it in for both dialogs.
3. Choose Jam2 Server for external rendezvous, STUN for creator endpoint discovery, or Direct for a supplied creator endpoint. Direct and STUN require a reachable creator UDP port. The usual bind address is `0.0.0.0:40440`.
4. Choose **Random** or **Static** under **Key**. **Save Defaults** remembers your choice for future jams.
5. Choose the local audio device and input/output channels.
6. Choose a tuning profile. `standard` is the default, `fast` enforces tighter limits, and `safe` is the current Wi-Fi profile.
7. Start the jam and send the generated `jam2://...` URL to the other player.

**Random** is the default. Each start generates a new session ID and key. **Static** automatically saves the first ready invite under **Settings → Create Connection**. Later Static jams reuse it, even after restarting Jam2 or saving Random as the default. Jam2 Server keeps the same invite across host address changes. With Direct or STUN, share the updated link if the public address or port changes. Changing connection strategy also changes the URL.

The URL includes the key. Anyone with the link can join future Static jams while you host them. To replace it, choose **Static** and click **New Session**. This saves a new ID and key immediately, even if you cancel the dialog. Share the new link from **Jam Ready**.

If session startup fails, Jam2 shows one modal **Start Jam failed** dialog with the detailed in-process network error instead of relying on console output.
On success, the **Jam Ready** invite window is non-modal: logging and session startup continue while it remains open, and closing it does not affect the jam.

The creator's profile selects the session sample rate and frame size. Each
player independently chooses a local profile, audio device, channels, callback
buffer, prefill, and jitter/playout settings.

## Join A Jam

On the joining machine:

1. Open `jam2`.
2. Paste the `jam2://...` URL into **Join Jam** and enter your name.
3. Choose the local audio device, channels, and Join profile.
4. The sample rate, network frame size, and named session profile are received
   from the creator before network audio starts. Device, channels, levels, and
   local tolerance/tuning controls remain local choices.
5. Connect. Choosing `safe` here changes only this machine's receive/playback
   tolerance; it does not change the creator or the jam packet format.

If the connection fails, Jam2 shows one modal **Join Jam failed** dialog with the detailed in-process network error. Use the connection test tool described in [Connection Test](ConnectionTest.md) if more detail is needed.

## Runtime Controls

The GUI exposes the useful live controls from the engine:

- Toggle the metronome on or off.
- Change BPM.
- Change metronome mode.
- Adjust local metronome level.
- Adjust local remote playback level or mute the remote peer.
- Enable or disable connection diagnostics while testing.

These controls submit fixed-shape typed commands directly to the in-process engine; they do not use a child process, stdin, loopback control socket, binary framing, or JSONL state reconstruction.

## Settings And Device Tests

Preferences use `settings/preferences.ini` beside `jam2.exe` on Windows.
For the distributed macOS app, default writable data lives in
`~/Library/Application Support/Jam2/`, including preferences, logs, recordings,
tracks, songs, caches and temporary plugin-scan results. Jam2 creates the folders
automatically; the app can live in `/Applications` or another location. Existing
adjacent/profile preferences are copied if the new INI is absent; custom file
destinations remain valid. Opening a JamJar elsewhere preserves that project's
own folder and does not change the default data root.
Source builds launched from the checkout's `release/Jam2.app` use the same
subfolders under `release/` instead, keeping local testing separate from the
installed app's profile. See [development and PKG testing](../RELEASE.md#daily-macos-development-and-installed-package-testing).

The cog in the header opens persistent Audio, Create Connection, Create
Defaults, Join Defaults, Logs, and Recording settings. Audio keeps Local Audio
separate from Network Audio. Network Audio uses one shared device and channel
mapping by default; enable **Use different audio devices and channels for
Create and Join** to reveal independent Create Jam Audio and Join Jam Audio
settings. Existing shared preferences populate both roles when this split is
first enabled. Create and Join also keep separate local tuning profiles; the
creator still owns session-wide values such as session sample rate, frame size,
and audio quality. Discovery and public endpoint defaults apply only when
creating a jam.

On Windows, **Driver** defaults to **ASIO** and can be changed to **WASAPI**.
ASIO keeps its device and input/output channel selectors. WASAPI uses shared
mode with separate **Output device** and **Input device** selectors; choose
**None** for playback without opening a microphone. Input channels are automatic.
The mono Jam2 mix plays through both front stereo channels, or the single mono
channel; other surround channels remain silent. These choices are available in
Local, Start Jam, Join Jam, and Settings, including independent Local/Network
and optional Create/Join preferences. Saved choices are remembered.

On macOS, **Device setup** defaults to **One device for input and output**.
Choose **Separate input and output devices** to select an output and optional
input independently, with channel selections relative to each physical device.
Choosing **None** for input hides input channels and does not request microphone
permission. Different devices use a private CoreAudio aggregate owned by the
running engine; selecting the same device twice uses it directly. The output
device supplies the aggregate clock and CoreAudio corrects input clock drift.
The aggregate is removed when the engine stops and is not saved as a system
audio device. Diagnostics show the physical device names, aggregate state,
clock source, drift-correction state, buffer size and reported latency.

**Add secondary input** selects another CoreAudio capture device with its own
device-relative input channels. The primary and secondary selections appear as
separate sources in the input mixer and support up to 16 selected channels in
total. The output and both inputs share one private aggregate; a physical device
used for output and secondary capture is included once. CoreAudio handles clock
synchronization using the shared sample rate and buffer settings. There is no
separate Jam2 secondary queue or 20 ms queue target on macOS. Diagnostics include
device UIDs and the actual stream channel mapping; CSV marks this path with
`secondary_input_coreaudio_managed=yes`. Missing saved devices remain visibly
unavailable. Live unplug/replug behaviour still needs hardware investigation.

Setup offers 44100/48000 jam rates. ASIO keeps the 32/64/128/256 frame presets;
WASAPI always uses the automatic minimum period and has no buffer-size selector.
Windows converts the jam rate when it differs from the endpoint mix
rate, using conventional event-driven shared mode when needed. The actual period
and compatibility reason appear in diagnostics; the jam's packet size is
independent of the device period. **Test Device** reports capabilities in a
silent in-app dialog. Changing active Local Audio settings restarts the local engine; if the
new configuration cannot start, Jam2 attempts to restore the previous one.
Audio hardware controls are disabled while a jam is active.

The Logs tab selects one folder for GUI event logs and network stats CSV files.
Recording defaults are independent for Perform Input and System Loopback, with
separate output folders and a preferred recording mode. Finite recording limits
are entered as bars and use the current BPM and beats-per-bar setting.

## Webcams

Start Jam and Join Jam include optional camera selection, a mirrored preview and 480p/720p/1080p send quality. The Enable/Disable Webcam button beside Record Jam toggles the camera live. Settings in the video panel changes the device and quality. The panel stays docked on the right across all views, widening the window when space allows. **Pop out** opens a separate window that stays in place across navigation. Click **Dock** or close that window to return the panel to the current view. See [Webcams](Webcam.md) for quality limits, recovery and diagnostics.

## Stats

WASAPI's incoming-audio diagnostic area also shows the selected endpoints,
Windows mix rates, capture/render periods and capacities, capture queue depth,
input-clock correction, render padding, discontinuities and dropped/underrun
frames. The output device drives the engine timeline. A bounded capture queue
adapts an independent input clock; it does not change the network protocol.
Windows-reported maximum latency, queue/timestamp estimates and physical
round-trip calibration are different measurements. A reported zero from Windows
does not mean that the render queue has zero latency.


Every two seconds the GUI displays a deliberately small diagnostic set: RTT per
peer, weighted average jitter, interval packet loss, local output underruns,
and one diagnosis hint. When diagnostics are disabled these fields stay at
`-`, and the optional collection/aggregation path is not run. Detailed raw
measurements are written as hidden two-second CSV samples plus a final row for
post-jam analysis; they are not printed periodically to GUI stdout.

For repeatable comparisons, enable stats logging and compare the generated CSV files. See [Diagnosing](Diagnosing.md) for what the common stats mean.

## Shared Song Grid

The song grid lets both players share simple song structure:

- Chords.
- Beat annotations.
- Lyrics.
- Beat divisions.
- Section sizes.

The GUI control plane uses authenticated reliable multiplex streams to the creator for
ordering and distribution. It is not a room server and does not relay audio.

## Generated Practice Ideas

The Chord and Beat pages share one coupled practice-idea generator. The Generate
dialog selects key, style, internal profile, profile-native form, meter,
compatible scale/mode override, optional production family, and
**Complexity 1–8**. Auto choices use the profile catalog; there is no global
length whitelist or Character control.

Complexity is a shared cumulative curriculum whose concrete realization is
profile-dependent. It progresses through core grammar, voicing and connection,
directed colour, rhythmic development, expanded tonal or riff vocabulary,
independent dialogue and form, large-scale tonal or metric tools, and integrated
use. A level unlocks compatible tools without forcing them or applying a Jazz
substitution vocabulary to static/modal profiles.

Drum complexity uses probability bands rather than locking ordinary drummer
techniques to individual levels. Levels 1-4 can all use kick alternatives,
ghosts, cymbal articulation, pickups, and phrase-end fills; their occurrence
chances rise gradually with the selected level. Levels 5-8 additionally unlock
advanced syncopation and subdivision cells. Triplet, sixteenth, hat-roll, and
three-over-two cells span multiple beats and repeat or answer within a phrase;
the generator never replaces one isolated random beat. Each family begins with
an authored two-bar A/A' pocket and retains protected kick/backbeat anchors.
Overall hit growth remains bounded to 35% over the core groove.

Chord, melody, bass, and supporting-line events share an editable per-beat
subdivision named like the drum grid: Quarter, Eighth, 16th, or Triplet. Their
timing remains independent of the drum division. In the Chord page, `~` holds
the previous event and `-` rests. The six rows are Subdivision, Chords, Chord
Tones, Melody, Bass, and Supporting Line.

Generate uses 13 researched public styles and 26 compact internal profiles.
The selected profile controls compatible scale/mode choices, native form,
meter, progression and groove families, bass grammar, supporting roles, and
sound targets. Lo-Fi and Synthwave are compatible production families rather
than duplicate styles. Modern Progressive Metalcore is available separately as
an experimental sound-design profile.

There is no global Mood or Character generator. A seed-derived,
profile-compatible variation plan changes bounded density, register,
articulation, brightness, space, and timing axes while preserving the selected
style grammar. The shared eight-level complexity ladder unlocks musical tools;
an unlocked tool is not forced into every generation.
Melodies are chord-aware vocal-like instrumental phrases where the profile is
vocal-centred. Bass and support remain independent editable parts rather than
slash-chord or melody metadata.

The performance view plus both Chord and Beat pages expose **Continue Idea...**.
It defaults from the viewed bank to the next empty bank, analyses the source
harmony, tonal centre, groove anchors, and melodic rhythm, then selects a
related-but-contrasting continuation while preserving the source bank, tempo,
meter, and mode. The two-bank dialog can target any other bank. The selected
relationship and raw chord/groove/melody similarity measurements are retained
in Idea Details and the diagnostic log.

Both Chord and Beat pages also expose **Generate...**, **Generate Reference WAVs...**,
and **Idea Details...**. Idea Details opens in a practical teaching view that
explains the style, form, groove, part relationships, complexity choices, and
ways to try the idea in a jam. **Detailed Analysis** switches to the complete
seed, recipe, native-form sections, theory decisions, role events,
articulations, per-lane timing, automation, and numeric synthesis parameters.
It warns when the current grid differs from the stored generated result.
Generated recipes use the research-based version-7 schema exclusively. Earlier
generated recipe versions are rejected; there is no Mood/Character migration or
fallback generation path. Manual songs without generated metadata remain valid.

The Chord, Beat, Track, and Performance views also expose **Groove Library**.
The embedded version-7 Groove Library contains 66 deterministic 32-bar drum
performances: the original two for every generation profile, plus 12 authored
meter grooves. These add Country and Jazz waltzes in 3/4; Pop, Rock and Country
in 6/8; Blues, Soul and R&B in 12/8; Modal and Fusion in 5/4 (3+2); and Rock and
Progressive Metal in 7/8 (3+2+2). They use the existing profile kits unchanged.
Each has a compact four-bar,
drum-only audition preview; preview audio is local and is never sent to peers.
Preview assets are authored at representative default backing-track loudness,
play at unity internally, and follow only the normal master output level.
New backing tracks start at -3 dB; the metronome retains its quieter -10 dB
default because its transient sound can otherwise be harsh during a jam.
Import replaces only the editable drums and kit, preserving chords, melody,
bass, and support already in the target section. The user can import 8, 12, 16,
24, or 32 bars, or fit the groove to the current section. Fitting truncates a
shorter section and repeats the complete groove from bar 1 when the target is
longer than 32 bars; it does not pad with silence. The dialog separately
chooses whether to adopt the groove BPM/meter or retain the target section's
timing. Retained timing keeps events at the same beat/subdivision positions
without stretching. Changing timing affects the entire target bank, including
material that was not imported.

Reference WAVs can render five separate layers: chords, drums, melody, bass,
and supporting line. Rendering uses the recipe's deterministic synthesis,
articulation, per-lane timing, automation, meter denominator, and style kit.
The Beat grid adds dedicated Cross-stick / Rim
lanes to Kick, Snare, Closed/Open HH, Ride, Crash, and Tom. This lets Bossa and
Reggae expose characteristic percussion relationships instead of hiding them
behind a generic kit label. Render diagnostics report profile and patch IDs,
event counts, timing values, elapsed time, and output peak.

Generating an idea applies its researched BPM, explicit meter numerator and
denominator, tempo pulse, subdivision click, and accent grouping. Compound
meters use a dotted-quarter tempo pulse spanning three written eighths; simple
and odd meters use one written unit per tempo pulse. The user can change the
written beat unit, tempo pulse, metronome division, play mask, and accents
afterward.
Pattern headings use beat/subdivision labels:
Quarter shows `1.1 2.1 3.1 4.1`, Eighth shows `1.1 1.3 2.1 2.3`,
16th shows `1.1 1.2 1.3 1.4`, and Triplet shows `1.1 1.2 1.3` per beat.

## Track And Looper

The Track tab can:

- Manage the fixed Banks A-D. Chord, beat, lyric, and looper editors all show
  one locally selected bank at a time without changing the live bank.
- Add integer PCM8/16/24/32 or IEEE float32 WAV lanes to the selected bank. Imports create a managed PCM16 copy; the original file is untouched.
- Add empty lanes and arm a lane for recording. Perform input takes are recorded
  by the persistent engine through typed in-process commands; loopback takes
  are recorded by the GUI.
- Use a stacked lane editor with inline mute, solo, record-arm, gain, rename, remove, drag, and edge-crop controls.
- Read bar numbers at the top of the lane timeline while retaining a vertical grid line and snap point for every beat.
- Render each bank to its own exact-section-length mono PCM16 cache.
- In Perform mode, load that prepared cache into the engine and control play/stop/level there.
- Sync collaborative arrangement snapshots and missing managed WAV assets by content hash when Track Sync is enabled.
- Use **Share Tracks** to explicitly reconcile all asset-backed local lanes with the jam.

For desktop sampling, select **System Loopback (desktop audio)** when arming a
lane. Jam2 automatically uses WASAPI on Windows or native Core Audio taps on
macOS 14.2 and later. The default source captures the system's current output;
you can also select a particular output device. Playback continues normally,
and stopping recording imports the mono PCM16 WAV into the armed lane. macOS
asks for system-audio recording permission on first use. No virtual audio
driver or manual device routing is needed. If the default output changes or
the selected device disconnects during capture, start a new take.

`jam2 debug loopback <new-output.wav> <seconds:1..30> [source-id]` records with
the same backend and reports the device, sample rates, frame counts, callback
count, queue capacity, dropped frames, and peak level. The macOS hardware
CTest `jam2_mac_loopback_hardware_integration` requires an explicit hardware
profile and system-audio permission; it plays a short 440 Hz tone and verifies
that the public Release app captures that tone into a valid WAV.

The coloured idea-action buttons adapt their padding, spacing, and text size to
the available width. Chord and Beat show **Generate New Idea**, **Continue Idea**,
**Idea Details**, **Generate WAV**, **Groove Library**, and **JamTaster**, in that
order. Idea Details is greyed out when the viewed section has no generated idea.
Track uses the same order with Idea Details omitted. These view headers stay on
one row and use descriptive tooltips; narrow labels may use ellipsis.

The main Jam view uses **Clear Idea** in the third position instead of Idea
Details and shows no action tooltips. It preserves the core chord display's
size as window height changes. When tiles would crowd the visualiser, they wrap
in reading order: Generate New Idea, Continue Idea and Clear Idea above Generate
WAV, Groove Library and JamTaster. The WAV generation indicator sits below the
last action row.

The Track view's **Listening Tools** and **Sharing** sections start collapsed to
leave more room for lanes on smaller screens. Click either header to expand or
collapse it independently. Open **Sharing** for its sync status, **Share with Jam
Now**, and **Export...** controls.

**Jam Sync → Listening Tools / Metronome Sync** defaults on and requires Sync
Global Playback. Speed, pitch and focus settings then apply across the jam;
speed changes the metronome and musical playhead rate without changing the
song's stored BPM. Slider edits commit on release; numeric edits settle for
200 ms. Each peer prepares its own audio before the creator schedules a shared
beat at least 750 ms ahead. Playback keeps its position and loop passage.
Turning this option off restores the metronome's normal rate and leaves the
listening tools local, so local speed can diverge from the global playhead.
Play/Stop retains selected speed, pitch and focus settings. Preparation continues
while playback is stopped; Play waits for the latest listening mix, and Stop
can cancel that waiting Play without discarding the settings. Section-transition
edits are queued until the section settles. Active recording prevents edits.
Preparation failure or a 15-second readiness timeout retains the previous playback.
Data exposes the musical rate and effective BPM; structured listening stats
also include the revision, readiness counts, render time, commit frame,
playback readiness, audio-swap identity, listening queue depth/capacity and timing
constants.

The armed recording panel and expanded tools keep their content height. The
track lanes scroll within the remaining space, so they cannot cover those panels.
If the window is too short to fit everything, the Track page also scrolls;
opening tools or arming a track brings the relevant panel into view.

The bottom mixer keeps its sections side by side. Its meters and
sliders shorten as the window narrows, while gain values and **Monitor input**
retain space for their text.

Perform prepared-cache playback uses the engine's ASIO/CoreAudio output path. Imported WAVs (including WAVEFORMATEXTENSIBLE PCM/float headers) are converted offline to PCM16 and resampled to the active project rate before Jam2 stores and prepares its managed copy in the workspace's `imported` directory. The original file is untouched. Higher-precision imports use deterministic dither at the final 16-bit conversion; float peaks outside full scale are clamped, and nonfinite samples become silence. Import logs report source/output format, sample rates, frame counts, clipped samples, and nonfinite samples. Existing file-size and channel limits apply, and format conversion has a 512 MiB worker-memory limit.

The Performance bank strip launches a bank. While Global Play is running, a
shared launch first prepares the target on every participating peer, then the
creator publishes one absolute beat from the continuous UDP grid. All peers
start that bank from source `1.1` on the same safe bar without replacing the
grid epoch; an empty bank switches the shared visual position and contributes
silence. Track Sync disabled makes bank launches and arrangements local. A peer
with Track Sync disabled acknowledges but does not join a shared transition, so
it cannot hold the other peers behind the 30-second preparation deadline.

The Looper Arrangement dialog stores up to 64 Bank/Repeat rows plus an optional
loop. Save updates the project definition; Start begins at row one, Stop returns
the dialog to editing, and manual bank launch stops the running arrangement.
Transitions use section lengths and exact shared-grid boundaries rather than a
wall-clock timer. Performance shows LIVE, NEXT, and current arrangement state.

Generated practice reference WAVs remain local after rendering, even during an
active jam. They are saved with the local project and omitted from arrangement
sync until **Share Tracks** is clicked. Share Tracks promotes those lanes and
publishes them through the same content-hash transfer used for other WAVs.
When a peer already has a valid WAV with the requested hash, Jam2 reuses it
instead of transferring another copy. Share Tracks sends one bounded batch
manifest, requests missing WAVs one at a time, stages the complete additive
union, and publishes one authoritative arrangement only after every advertised
asset is validated. The sender holds incoming arrangement UI changes until the
batch completion message while audio and the UDP scheduling grid continue.

A newly selected WAV with a different sample rate is rejected before it changes
the track, looper bank, prepared mix, or current playback, and the dialog shows
both expected and actual rates. If an existing local lane is incompatible with
a jam being joined, Jam2 leaves it visible but quarantines it from playback and
Track Sync until it is unloaded or replaced.

Any authenticated peer may originate shared arrangement edits or prepared-track Play, Stop, Restart, or Record Start while Track Sync is enabled. The creator validates each full-snapshot arrangement proposal, assigns the next ordered revision, and rebroadcasts it; this sequencing role does not make the creator the sole editor. Disabling Track Sync keeps that peer's controls local, prevents it from proposing shared edits or track actions, and makes it disregard incoming ones. The setting is peer-local and is not loaded from project or shared-arrangement snapshots. Source event IDs persist across a leave/rejoin of the network worker so replay protection does not discard the first actions after reconnection.

Loading or recording a WAV while Track Sync is enabled automatically reconciles
that local set with the jam. Offers use stable contribution IDs and content
hashes: a matching empty lane may be filled, while a conflicting occupied lane
is preserved and the offered lane is appended. **Share Tracks** retries the
atomic additive reconciliation explicitly; it never publishes intermediate
one-track snapshots or replaces a different existing lane.

The TrackRevamp editor groups several WAV clips under one track's arm, mute,
solo and gain controls. Drag clip bodies to move them, including onto another
track; drag their edges to trim. The upper corner handles set linear fades,
and **Fade durations** in the clip context menu accepts exact milliseconds.
Source WAVs remain intact. **Remove WAV only** (or Delete) removes the selected
audio while keeping its track; **Remove track** is a separate confirmation.

The Track toolbar keeps its icons on one row, including when the webcam is
docked. If the compact controls still need more space, scroll the toolbar
horizontally to reach the remaining icons without moving the timeline.

The toolbar has tooltips and keyboard shortcuts for Select (V), Split (S),
Range (R), Comp (C), Copy/Paste (Ctrl+C / Ctrl+V), Duplicate (Ctrl+D),
Undo (Ctrl+Z), Redo (Ctrl+Shift+Z or Ctrl+Y), and Follow playhead (F).
Range copying includes intersecting clips across tracks and preserves gaps.
Duplicate timeline (Ctrl+Shift+D) repeats the whole timeline, including its trailing silence.
Ctrl+R (Command+R on macOS) starts recording on the armed track in Track view;
arm a track first with its Arm control or Ctrl+A. While your recording is active,
Space or Ctrl+R/Command+R stops your capture from any view and leaves playback running.
Alt temporarily bypasses beat snapping. Undo keeps 64 edits and refuses to
overwrite a newer change to an affected clip. Opening a different project
clears this session's edit history.

Drag the loop strip above the bar ruler to select a passage. Drag its ends to
resize it, or its middle to move it. Right-click the strip to use the selected
passage, use the whole timeline, or clear the range. **Repeat loop range**
enables repetition without discarding the range when switched off. Clicking
the ruler seeks instantly in local mode. With shared playback enabled in a jam,
the creator schedules the destination bar at the next bar boundary with at
least 250 ms lead; insufficient lead uses a later complete bar. The pending
destination has a dashed playhead. Seeking and editing are protected during
recording. Source position, target beat/frame, minimum seek lead, history
depth, and clip/take counts are available in diagnostic snapshots.

**Record again** reuses the selected track's last capture setup and creates a
new take. Previous takes expand below the track; drag a passage in a take to
put it in the main comp. A highlight identifies the source passages currently
used. Existing output files are given a fresh take filename rather than
overwritten. **Punch recording** uses the loop passage: Perform Input and
Current Jam capture only that interval while backing playback supplies the
lead-in. System Loopback captures through the interval's end and retains only
that passage in the comp, with silence trimming disabled to preserve alignment.
Punch currently requires playback speed 1.00. Each section retains the existing
128 source-item limit, including tracks, clips and retained takes.

Grouped clips and inaudible retained takes require control protocol 6. Jam peers
must use this branch's build together; older renderers cannot interpret takes.

Perform recording waits for the next safe beat of the continuous epoch, performs
the requested count-in bars, and then starts the prepared backing, recording,
and track-relative song markers together at `1.1`. The UDP epoch is not reset.
A manual Stop finishes at the next whole bar so the imported take remains
bar-aligned. Global Play starts the track-relative song markers on the next
beat even when no prepared WAV exists. A prepared WAV is optional audio: if it
becomes available while Global Play is running, it joins on a later beat at the
corresponding song position without resetting `1.1` or the metronome accent.
The scheduling grid continues silently underneath while Global Play is stopped.

## Application Updates

Jam2 checks for updates in the background after startup. Use **Updates** in the
header to check manually or reopen progress. An available update shows the
version and download size before **Download update**. Downloading and verification
do not stop the jam. Closing the progress window keeps the download running;
**Cancel update** stops it. Closing Jam2 during an incomplete download cancels it.

On macOS, once verified, **Quit and Open Installer** closes Jam2 through its
normal save/close flow and opens Apple's Installer. Follow **Continue / Install**
and authorize if prompted. Installer shows progress and its final success/error
screen. Jam2 stays closed; reopen it from Applications when installation finishes.
**Later**, or closing the update dialog, keeps the package ready without opening
Installer on a normal exit. Cancelling a save prompt keeps Jam2 open.

On Windows, **Restart and install** closes Jam2, installs and reopens it.
**Install on exit** queues installation on normal exit without reopening.
**Discard update** removes the prepared update on either platform.

Settings, models and user content stay intact. Downloads use `update/` and the
helper/runtime uses `temp/updater/` under the platform's writable data root.
macOS verifies the PKG again after exit and records Installer opening separately
from successful installation. The expected compiled version on a later launch
confirms installation before staging cleanup.

## JamTaster WAV Analysis

JamTaster is an optional WAV-analysis component. Use the **JamTaster** button on
the Chord, Beat, Track, or Performance view, or select a WAV lane and choose
**Analyse with JamTaster**. The dialog can detect tempo, split four stems, or run
the complete chord, drum, bass, and song-structure conversion. Results are
saved by source-file hash under the current song's `analysis/` folder, so
reopening the same WAV reuses completed work and deleting the song removes its
analysis with it.

Saved results can be applied independently: set the project tempo/grid, add the
four stems to normal `imported/` lanes, apply selected musical data and
arrangement to the current jam, or create a separate JamJar song. JamTaster's
native worker and CPU inference runtime are bundled with Jam2. Opening the dialog
checks the models. Missing or damaged models offer **Download models** with the
download size, an approval popup and progress through download, verification and
installation. Failures show a brief error and **Retry**; **Close** cancels model
setup and returns to the jam. Checks, downloads and extraction do not block the
GUI or stop playback. Models and temporary files stay in the writable Jam2 data
root: `release/` for a macOS source build, or
`~/Library/Application Support/Jam2/` for the distributed macOS app.
No Python environment or CUDA package is needed. Analysis runs outside the Jam2
process and uses the available processor cores.

Analysis is owned by the main Jam2 window, so closing the JamTaster dialog does
not stop the task or discard a queued analysis. Live
JamTaster progress temporarily replaces the top session-status pill and is also
shown on the Performance-view JamTaster action. Click either place to reopen the
dialog. **Cancel Task** is enabled only while work is active, asks for
confirmation, and stops the active analysis worker without removing completed
per-song results.

## Track Recording From The GUI

The GUI records Perform Input takes through the already-loaded local or network
engine and records System Loopback takes internally, then imports the resulting
WAV into the armed Track lane. **Current Jam** records local input plus received
peer audio at the local endpoint; backing audio and the local metronome are
optional and disabled by default. A leader-audio click embedded in received
peer audio cannot be separated and is identified in the recording dialog.
Perform Input therefore has no separate device,
channel, sample-rate, or buffer selector. It exposes bar-limit/stop behavior,
count-in and metronome behavior, and manual latency adjustment. System Loopback
instead exposes its preferred source, bar-limit/stop behavior, a shared silence
threshold, tail duration, and leading/trailing trim controls; it has no Perform Input
count-in, metronome, latency, or ASIO controls. Arm-dialog changes apply to that
take only and do not overwrite the saved defaults.

Arming a Track lane sets its bar limit to the length of that Section, using the
Section's time signature and rounding any partial bar up. Untick **Record until
stopped** to use that limit. You can edit the bar count for the take; toggling
manual stop preserves that edit, and rearming restores the Section-length default.

Finite Perform Input takes schedule their stop at an exact engine frame measured
from the scheduled recording start, after any count-in. Finite System Loopback
takes convert the chosen bar count to source frames and begin capturing immediately.
The trim settings are applied after capture and can shorten the saved WAV without
changing the recording start or its duration limit.

Perform Input uses the engine's smoothed weighted mono fold-down. Each selected
channel learns its own peak-noise floor only while closed, so microphone or
interface noise is not promoted when another channel's note decays. Activity
has hysteresis and each channel weight is ramped per sample with a 4 ms attack
and 45 ms release, so a quiet or noisy selected input cannot switch the
averaging divisor at callback boundaries. A single sounding channel retains
unity gain even when four inputs are selected; multiple sounding channels form
a bounded weighted average. CSV diagnostics record the effective channel
weight, normalization gain, transition count, maximum block gain change, and
the first four channel weights and learned noise floors.

All popup dialogs use a shared compact-window policy. Custom dialogs, messages,
progress windows, and the non-native Open, Save, and folder pickers are capped
below the available desktop size, restored if the window manager tries to
maximize them, and centred over the Jam2 window.

System Loopback recording uses its own block active-channel fold-down and logs
the endpoint, channels, sample rates, and recorded peak. Windows also reports
the channel mask and active-channel range. macOS reports callback count,
capture queue capacity, dropped frames, and the capture/health polling intervals.

Recordings always target the active jam contract rate, or the running local
engine rate outside a jam. Perform Input writes at that engine rate. System
Loopback may be supplied by the selected output at a different endpoint rate;
Jam2 applies offline band-limited resampling before writing the WAV, so a
48 kHz Windows endpoint still produces a 44.1 kHz WAV for a 44.1 kHz engine.
The completion log reports both rates, frame counts, and the conversion ratio.
If a jam contract and its engine rate ever disagree, recording is refused
instead of creating a WAV that the active project cannot load.

Every new jam receives a two-word display name. Managed paths replace spaces
with underscores: an unsaved `Purple Orbit` jam writes beneath
`tracks/Purple_Orbit` in the writable data root, with generated, received, imported, recorded,
prepared, and jam-recording subfolders. Saving moves that workspace to
`songs/Purple_Orbit/Purple_Orbit.jamjar` in that root; JamJar files retain the same
JSON project representation and use relative paths to their adjacent assets.
The Performance people rail exposes **Record Jam**, whose default folders are
`Take-1`, `Take-2`, and so on.

The Arm dialog identifies its target by stable bank and lane IDs. If a synchronized arrangement update removes that lane or switches the active bank while the dialog is open, arming is cancelled with a warning instead of using stale lane storage.

The network button is **End Jam** for the creator and **Leave Jam** for every
other participant. End Jam returns connected GUIs to Local immediately; Leave
Jam affects only that participant.
