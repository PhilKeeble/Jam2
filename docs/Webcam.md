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

Capture targets 30 fps. Camera format selection favours modes capable of 30 fps,
then the requested size and NV12 pixels. A 5 ms early-arrival allowance keeps
small timing variations from cutting the capture rate in half. Each participant
encodes once and sends a copy directly to each peer. Four people require three
outgoing copies per machine. The rate limits include UDP/IPv4 and video headers.
Ethernet/Wi-Fi overhead, audio and shared WAV traffic are additional.

H.264 targets 75% of the wire-rate limit. The burst budget is 100 ms of encoded
bitrate (7,500 / 16,875 / 37,500 bytes at 480p / 720p / 1080p). Windows uses
Media Foundation to enumerate hardware encoders and a shared D3D11 device for
decoding. The driver determines which accelerators are available, including
integrated graphics. If one encoder fails, Jam2 tries the remaining candidates
before using the Windows software encoder. Hardware encoder event waits have a
100 ms timeout. macOS requests acceleration through VideoToolbox. Both systems
can fall back to software independently for encoding and each decoder.

Oversized hardware pictures get up to two retries as independent pictures
before fallback. Windows software encoding adjusts the minimum QP based on the
measured overshoot, up to QP 51, and remembers the result per quality. VideoToolbox
uses a 100 ms data-rate limit. Compatible NV12 camera frames bypass the RGB
conversion. Resizing and other input formats use the conversion path. Decoders
return NV12 frames to Qt MultimediaWidgets for display.

An encoder and three lower-priority decoder workers run independently of display
updates. Each remote stream stays on one decoder worker. Larger groups share
the workers in round-robin order. Capture feeds the encoder directly. The UDP
multiplex wakes on new encoded data and passes received frames straight to the
decoder workers. The 16 ms GUI timer reads the latest pictures and statistics.

Video sends one datagram per edge per pass and yields when the audio sender is
overdue. The scheduler can compensate for up to 1 ms of timer lateness, with
a minimum spacing of 500 microseconds and at least half a packet interval.
It discards lateness of a full interval or more. No audio callback runs video
code, and audio never waits for a picture.

Raw capture and decoded display images use latest-picture mailboxes. Encoded
H.264 pictures retain their reference order in bounded six-frame queues per
peer (send, completed receive and pending decode). The send path retains its
200 ms expiry. Overflow discards the broken chain and requests a fresh keyframe.
A full encoded-output mailbox pauses encoding while newer raw pictures replace
older raw pictures.

Only sustained measured problems lower quality. Five seconds of constrained
samples, with at least ten seconds between decisions, step 1080p to 720p and then
480p. A constrained sample is at least three video send failures/expired frames/queue drops or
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
per 500 ms. A decoder failure requests a keyframe only from that peer.
A replacement keyframe clears pending recovery. Decoders keep their session
across ordinary keyframes. The encoder requests a keyframe every 30 frames and
when capture resumes after a three-second gap.

## Transport and measurements

Video uses an independent `J2VC` v1 datagram channel on proven multiplex edges.
It never enters the reliable ordered control or WAV streams. Its fixed 48-byte
header carries version/kind, quality/keyframe flags, session and introduction
binding, sender identity, frame sequence, frame byte count and fragment index/count.
A 16-byte HMAC tag authenticates header and payload. Fragments carry at most
1,024 bytes; a reassembled frame is bounded to 256 KiB per peer. Off messages and
monotonic sequences prevent old pictures reviving a disabled stream.

Each video ingress queue holds at most 128 datagrams. Hovering a tile/name shows
per-peer receive/decode FPS, sent/received bytes and packets, encoded queue
drops/depths, incomplete/expired frames, rejected
packets, send drops, queue-age maximum, audio deferrals and refresh requests.
The structured GUI snapshot includes `webcam` diagnostics, selected/effective
quality, measured capture/encode FPS, hardware encoding and per-peer hardware
decoding flags, fallback messages, native NV12 input, mean input preparation
time, mean and maximum encode/decode times, decoder worker count, decode queue
drops, encoded queue capacity, bitrate limits and fallback thresholds. FPS uses
one-second measurement windows; maximum processing times and drop counters are
cumulative for the controller lifetime. `udp_multiplex` exposes video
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
all twelve directed paths with detailed moving images, an 800 ms pause in
display polling, ordered H.264 burst/overflow recovery, public `release/jam2.exe` controls, preview/draft state
and preference persistence. The mesh test measures first-picture delay separately
from playback gaps and reports steady FPS after one second. A separate 1080p
NV12 test measures one encoder and three decoders in automatic and software modes, including
process CPU seconds per wall second, excluding display and network costs.
Physical camera unplug/replug and macOS validation
still require their respective hardware/platform runs.

Native rate-control references: [Microsoft H.264 encoder](https://learn.microsoft.com/en-us/windows/win32/medfound/h-264-video-encoder), [H.264 HRD buffer units](https://learn.microsoft.com/en-us/windows/win32/directshow/avenccommonbuffersize-property), [VideoToolbox sliding-window data-rate limits](https://developer.apple.com/library/archive/qa/qa1958/_index.html).
