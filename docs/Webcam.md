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
measured overshoot, up to QP 51, and remembers the result per quality.

On macOS 11.3 and later Jam2 first requests a hardware-only VideoToolbox
low-latency H.264 High profile session. If setup fails it tries the standard
encoder with hardware acceleration enabled. Explicit software encoding uses
High profile and allows up to four independent retries while rate control
settles. If VideoToolbox rejects the 100 ms rate window, Jam2 tries one second
at the same bitrate. Every picture still has to fit the 100 ms byte budget
before it can enter the sender. Neither the network pacing nor the quality
policy depends on the VideoToolbox window.

Compatible NV12 camera frames bypass the RGB
conversion. Resizing and other input formats use the conversion path. Decoders
return NV12 frames to Qt MultimediaWidgets for display. On Windows the encoder
writes directly into Media Foundation input memory. With Qt 6.8 or later the
display frame owns the decoder readback, including its padded row layout. This
avoids an extra CPU copy of each frame while leaving the GPU surface available
to the decoder. On macOS the encoder reuses a Core Video pixel buffer pool
for the current dimensions, pixel format and colour range. Qt 6.8 and later
retain the decoder's NV12 surface and map both planes read-only on demand.
Earlier Qt versions use a separate display buffer.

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

Automatic reductions use video measurements only. Audio underruns, jitter,
packet loss and the quality of a picture coming **into** this machine cannot
trigger a reduction. A camera delivering fewer than 18 fps is left alone.

Jam2 checks five-second windows while sending to peers. Automatic changes
are one step at a time with at least 30 seconds between reductions. A freeze
is a gap of at least 150 ms. Each row gives the criteria for **every**
consecutive window.

| Change | Required duration | Frame rate or freezes | Minimum supporting events |
| --- | --- | --- | --- |
| 1080p to 720p | 3 windows (15 seconds) | Below 18 fps or 3 freezes | 3 |
| 720p to 480p | 6 windows (30 seconds) | Below 12 fps or 6 freezes | 6 |

- **Encoding** requires slow output with replaced camera frames, or the listed
  number of encodes each taking at least 150 ms.
- **Sending** requires slow or interrupted output together with failed,
  expired or discarded frames.
- **Remote playback** requires low receive or decode FPS or repeated decoder
  freezes. Supporting events must reach the minimum in at least one category
  (missing frames, queue drops or pictures taking at least 150 ms from receipt
  to decode).

One struggling receiver can request a reduction from one qualifying source at
a time. Among eligible streams it prefers 1080p, then the lowest decoded frame
rate. It waits at least 30 seconds before targeting another source. The sender
independently checks consecutive measurements and its own camera and encoder
rates. A healthy stream is left alone. Each sender encodes once for the mesh,
so all recipients of a selected sender see its new quality. There is no automatic
upscale. The log records the cause and measured counts for each change.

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
across ordinary keyframes. Periodic keyframes are requested every 60 frames at
1080p and every 30 frames at 480p and 720p. A refresh request or a return from
a three-second capture gap forces the next picture independently of that schedule.

## Transport and measurements

Video uses an independent `J2VC` v1 datagram channel on proven multiplex edges.
It never enters the reliable ordered control or WAV streams. Its fixed 48-byte
header carries version/kind, quality/keyframe flags, session and introduction
binding, sender identity, frame sequence, frame byte count and fragment index/count.
A 16-byte HMAC tag authenticates header and payload. Fragments carry at most
1,024 bytes; a reassembled frame is bounded to 256 KiB per peer. Off messages and
monotonic sequences prevent old pictures reviving a disabled stream.

While receiving video, each participant returns the latest complete five-second
measurement on completion and repeats it at two-second intervals. A health report carries seven 16-bit values
(duration in ms, received, missing, decoded, freezes, queue drops, slow decodes)
and one reduction request flag in a 15-byte payload. Its sequence identifies the last source picture covered.
Authentication uses the same session, sender and link binding as video frames.
Repeated reports never count as additional windows. Missing feedback does not
count against a sender. Local encoder and transmission checks still work with
peers that do not send reports.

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
cumulative for the controller lifetime. Each peer also has local maxima for
completed-frame arrival gaps, decoder output gaps and time waiting for decoding.
The counts of decoded pictures more than 50 ms apart include a separate count
of gaps that ended on a keyframe. These measurements precede presentation and
cover frames even when the GUI reads only the latest picture. `udp_multiplex` exposes video
ingress depth, drops/capacity and the scoped Windows 1 ms timer-resolution request.

While the local camera is enabled or a remote stream is active, the GUI log
records the webcam snapshot as compact JSON under `Webcam stats` every two
seconds. `encoded_picture_max_bytes` is the largest accepted encoded picture
over the controller lifetime. On macOS `videotoolbox_low_latency` indicates
the hardware-only mode, `videotoolbox_rate_window_ms` reports the configured
codec window and `videotoolbox_input_pool_creations` counts pool creation
over the encoder lifetime. These are false or zero before the first encode.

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
from playback gaps and reports steady FPS after one second. Its second 1080p
phase simulates a shared 12 Mbps video uplink per sender with 18-26 ms transit
delay and one dropped dependent-frame fragment per sender. Counts use every
decoded picture. The p99 samples are maxima between display polls per stream.
A separate phase selectively drops fragments on two paths into one receiver
to check that only the impaired 1080p source steps down. A separate 1080p
NV12 test measures one encoder and three decoders in automatic and software modes, including
process CPU seconds per wall second, excluding display and network costs.
Physical camera unplug/replug and cross-platform calls require real devices.

## Windows 1080p comparison

These Release measurements used synthetic input on one Windows PC with an RTX
4090. Results depend on driver, camera content and system load. Each row below
is the median of three runs with a one-second warm-up and three seconds of
measurement at 30 fps. The isolated test fed one encoder and three decoders.
Both builds requested the same 1 ms timer resolution as the live sender and
used the original 30-frame keyframe interval. CPU is process CPU time divided
by elapsed time, in logical cores.

| Codec mode | Buffer path | Encode mean (ms) | Decode mean (ms) | CPU (cores) |
| --- | --- | ---: | ---: | ---: |
| Hardware | Original | 6.17 | 7.97 | 0.41 |
| Hardware | Reduced copies | 5.23 | 7.01 | 0.32 |
| Software | Original | 7.16 | 3.96 | 0.80 |
| Software | Reduced copies | 6.67 | 3.00 | 0.69 |

The four-person test measured the following decoder gaps over 50 ms across
all twelve paths during five seconds after warm-up. The interval comparison
used two runs per setting, with the same reduced-copy path. The burst trial
advanced keyframe packets by up to 20 ms and repaid the time on later packets.

| Periodic interval | Pacing | Clean gaps | Impaired gaps | Impaired p99 (ms) | Impaired maximum (ms) |
| --- | --- | ---: | ---: | ---: | ---: |
| 30 frames | Original | 223 / 258 | 241 / 255 | 99 / 99 | 216 / 216 |
| 60 frames | Original | 77 / 88 | 183 / 165 | 80 / 87 | 238 / 221 |
| 30 frames | Burst trial | 237 | 274 | 86 | 213 |

The 60-frame interval reduced frequent gaps at 1080p. The longest gap during
the loss test increased slightly. The burst trial increased the count of long
gaps, so packet pacing remains unchanged. These are local decoder measurements.
They exclude screen presentation and physical Internet links.

Native rate-control references: [Microsoft H.264 encoder](https://learn.microsoft.com/en-us/windows/win32/medfound/h-264-video-encoder), [H.264 HRD buffer units](https://learn.microsoft.com/en-us/windows/win32/directshow/avenccommonbuffersize-property), [VideoToolbox sliding-window data-rate limits](https://developer.apple.com/library/archive/qa/qa1958/_index.html).
