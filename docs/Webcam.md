# Webcams

Webcams are optional. Start Jam and Join Jam have an **Enable my webcam** switch,
camera selector, send-quality selector and local preview. Camera access is only
requested when enabling a connected camera. Cancelling setup releases the preview
without starting a sender. The role's **Save Defaults** action also saves enabled state, camera selection and quality, restoring them when the dialog is reopened or the app is restarted.

The **Enable Webcam / Disable Webcam** control beside Record Jam toggles your camera during a jam. The camera panel's **Settings** button opens the live camera controls. Changing camera, quality or enabled state does not restart the audio engine.
Receiving another person's video does not require enabling your own webcam.

## Display

Performance Jam shows a compact camera panel alongside the performance stage.
**Show my preview** starts checked and stays at the top of the camera panel whether the local picture is shown or hidden. Detached group views use a two-column grid in a normal window that can be freely moved, resized and maximised. Tiles fill the available grid space while pictures retain their aspect ratio.
**Pop out** moves it into a resizable window that can be positioned on another
monitor. Moving or resizing the window does not change stream quality or open a
second stream.

Leaving Performance for Track or another detail view automatically opens the
video window if a camera is enabled. Returning to Performance docks an automatic
pop-out. A manually detached window stays detached across navigation. Closing the
window docks it on Performance, or hides it until the next view change when a
detail page is open. If every camera is off, neither view is shown. Start Jam and Join Jam remain disabled while a jam is active, including when its creator is waiting for the first peer; Leave Jam restores them.

## Quality and audio priority

The selected quality is the maximum sent by this machine:

| Quality | Sent dimensions | Video wire-rate limit per recipient |
| --- | --- | --- |
| 480p | 854 × 480 | 0.8 Mbps |
| 720p (default) | 1280 × 720 | 1.8 Mbps |
| 1080p | 1920 × 1080 | 4 Mbps |

Capture delivery is limited to 30 fps. H.264 targets 75% of the wire-rate limit,
leaving room for framing and keyframe variation. Limits include video protocol
and UDP/IPv4 headers, excluding Ethernet/Wi-Fi overhead. Audio and shared WAV
traffic are additional. Each sender encodes once and sends a copy directly to
each remote peer; four people require three outgoing copies per machine.

Video is paced one datagram at a time on each edge, without accumulated burst
credit. If the audio sender is overdue, video yields. Encoding and decoding run
on a separate worker with bounded mailboxes. No audio callback runs video code,
and audio is never delayed to synchronise with a picture.

Only sustained measured problems lower quality. Five seconds of constrained
samples, with at least ten seconds between decisions, step 1080p to 720p and then
480p. A constrained sample is at least three video send failures/expired frames or
refresh requests per second, or a recent audio sample with at least 1% loss,
5 ms average jitter, or an output underrun. Brief problems reset the sustained
period. Quality does not automatically increase; selecting a quality explicitly
restores that maximum. The effective quality and fallback reason are observable.

## Disconnect and recovery

An unavailable camera retains its selected device. The capture owner retries
every two seconds and responds to device-list changes. An active camera that
produces no frames for five seconds is reopened. **Refresh camera** retries the
local device; the camera panel's **Refresh** also requests fresh remote keyframes.
Camera errors do not end the jam.

Incomplete frames expire after 200 ms; a silent incoming stream expires after
three seconds. Lost dependent H.264 frames request a fresh keyframe rather than
retransmitting obsolete pictures. Keyframe requests are limited to one per edge
per 500 ms. The encoder also produces a keyframe every 30 encoded frames.

## Transport and measurements

Video uses an independent `J2VC` v1 datagram channel on proven multiplex edges.
It never enters the reliable ordered control or WAV streams. Its fixed 48-byte
header carries version/kind, quality/keyframe flags, session and introduction
binding, sender identity, frame sequence, frame byte count and fragment index/count.
A 16-byte HMAC tag authenticates header and payload. Fragments carry at most
1,024 bytes; a reassembled frame is bounded to 256 KiB per peer. Off messages and
monotonic sequences prevent old pictures reviving a disabled stream.

Each video ingress queue holds at most 128 datagrams. Hovering a tile/name shows
per-peer sent/received bytes and packets, incomplete/expired frames, rejected
packets, send drops, queue-age maximum, audio deferrals and refresh requests.
The structured GUI snapshot includes `webcam` diagnostics, selected/effective
quality, bitrate limits and fallback thresholds. `udp_multiplex` exposes video
ingress depth, drops/capacity and the scoped Windows 1 ms timer-resolution request.

Qt Multimedia owns capture and device notifications. Windows uses the native Qt
Windows media plugin and Media Foundation H.264; macOS uses Qt capture and
VideoToolbox H.264. Native CTests exercise codec changes, camera-off/restart,
stream expiry and window navigation without requiring a physical camera.

Run the focused optimized Windows tests with:

```powershell
cmd.exe /d /c "call compile.cmd --in-dev-shell --tests webcam"
```

The suite includes exactly four-peer audio/video workflows in runtime and queued
receive modes, injected video loss/reordering, real native H.264 encode/decode on
all twelve directed paths, public `release/jam2.exe` controls, preview/draft state
and preference persistence. Physical camera unplug/replug and macOS validation
still require their respective hardware/platform runs.
