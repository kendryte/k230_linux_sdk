# Where these files came from

`src/*.cpp`, `src/*.h` and `src/include/rtsp_client.h` are copied byte-for-byte
from the rt-smart library at
`canmv_k230_dpu/src/rtsmart/mpp/middleware/src/rtsp_client/`, commit `5cdf479`.

Nothing in them is rt-smart specific -- `rtsp_client.cpp` includes only standard
C++, `<pthread.h>`, `<sched.h>` and live555 -- so the port is packaging work,
not code work. `src/Makefile`, `src/exports.map`, `librtsp_client.mk` and
`Config.in` are the only files written here; the rt-smart `Makefile` was
dropped because it builds a `.a` the rt-smart way.

| file | what it is |
|---|---|
| `rtsp_client.cpp` | the whole client: DESCRIBE/SETUP/PLAY state machine, H.264/H.265 and G.711 depacketising, the live555 event loop thread, and the back channel sender |
| `include/rtsp_client.h` | the public API: `KdRtspClient` plus the four callback interfaces the application implements |
| `LiveFrameSource.{cpp,h}` | a live555 `FramedSource` fed from outside by `pushData()` -- here it feeds *outgoing* back channel audio |
| `g711LiveFrameSource.{cpp,h}` | the G.711 flavour of it |

## Local changes

Reconnecting, in `rtsp_client.cpp` and `include/rtsp_client.h`. Everything
else is still a byte-for-byte copy, so a sync has to carry these across (or
go the other way and give rt-smart the same behaviour):

| what | before | now |
|---|---|---|
| attempts | 3, then permanently dead | `reconnect_attempts`, -1 by default, i.e. forever |
| backoff | 1s doubling to a hard-coded 5s | same, with `reconnect_delay_ms` / `reconnect_max_delay_ms` |
| first connection | a server that was not up yet never got a second try | reopened like any other drop |
| events | 0 on every drop, 1 when it gave up | `RtspClientDisconnected` / `Connected` / `Stopped`, 0 and 1 keeping their old values |

The point of the event change is that `Disconnected` used to be the only
thing an application heard, so it had to treat a two-second outage as the end
of the stream. Now every `Disconnected` is followed by `Connected` or
`Stopped`, and only `Stopped` means no more data is coming.

## It needs a live555 patch

The client calls `createBackChannelObjects()`, `getFlag()`, `FLAG_RECVONLY` and
`RTSPClient::bRequireBackChannel`. None of those exist in stock live555 -- they
are an ONVIF audio back channel extension that rt-smart carries inside its
vendored live555 copy. The same extension is backported for the Linux build in

    package/live555/0002-liveMedia-add-ONVIF-audio-back-channel-support.patch

Without it this package does not compile. If live555 is ever upgraded, that
patch has to be reapplied (upstream will not take it; it is ONVIF, not RFC).

It also needs

    package/live555/0003-fix-RTP-over-TCP-stalls-connection-close-IPv6-compare.patch

for `ourRTSPClient::handleTCPConnectionClosed()` to be called at all. Stock
live555 has no such virtual, so that function compiles as a *new* virtual
that nothing ever dispatches to -- no warning, no error, just a client that
never notices the server hanging up and sits in its event loop forever.

## Why `exports.map`

`librtsp_server.so` has its own `LiveFrameSource` and `G711LiveFrameSource`
classes. Same names, different layout -- the server's grew access-unit tracking
and drop counters during its own port, the client's is the plain rt-smart one.
A program that links both libraries would get whichever copy the dynamic linker
resolved first for both, i.e. read one class through the other's vtable.

`exports.map` keeps everything except the `KdRtspClient` API local to this
library, so the two copies can no longer see or preempt each other. That is
also why the header files were left alone even though their include guards
collide (`_G711_LIVEFRAMESOURCE_H` in both): nothing includes both.

## Two small differences from `librtsp_server`

* The Kconfig symbol is `BR2_PACKAGE_LIBRTSP_CLIENT`, i.e. the name buildroot
  derives from the directory. The server's is `BR2_PACKAGE_LIB_RTSPSERVER`,
  which buildroot does *not* derive, so the server only ever gets built as a
  dependency of something else. Setting this one in a defconfig is enough.
* This library actually links the four live555 libraries, so its `DT_NEEDED`
  is complete. `librtsp_server.so` leaves them undefined, which is why every
  consumer of it has to repeat `-lliveMedia -lgroupsock ...` on its own link
  line.

## Using it

```c
#include <rtsp_client.h>   // from staging

class MyVideo : public IOnVideoData {
    void OnVideoType(VideoType t, uint8_t *extra, size_t n) override { /* SPS/PPS */ }
    void OnVideoData(const uint8_t *d, size_t n, uint64_t ts, bool key) override { /* feed decoder */ }
};

KdRtspClient c;
RtspClientInitParam p;
MyVideo v; p.on_video_data = &v;
c.Init(p);
c.Open("rtsp://192.168.1.64:554/stream1");
...
c.Close(); c.DeInit();
```

Link with `-lrtsp_client`. Frames arrive on the client's own thread, so do not
block in the callbacks. `SendAudioData()` is the back channel direction and
only works if the server answered the `Require:` header -- `OnBackChannelStart()`
tells you that it did.

### Reconnecting

It is automatic and on by default: there is nothing to call. The client
reopens the stream after a TCP close, an RTCP BYE or a source closure, backing
off 1s, 2s, 4s, 5s, 5s... and it keeps trying for as long as the stream is
open. `Close()` is the only thing that stops it.

An application that wants to know what is happening implements
`IRtspClientEvent`:

```c
void OnRtspClientEvent(int event) override {
    switch (event) {
    case RtspClientDisconnected: /* pictures have stopped, hold the last one */ break;
    case RtspClientConnected:    /* they are back - expect a new keyframe */   break;
    case RtspClientStopped:      /* nothing more is coming */                  break;
    }
}
```

After `Connected` the stream starts over: new parameter sets, timestamps from
somewhere else, possibly a different resolution. Whatever was queued from
before belongs to a sequence that is over and should be dropped.

The three knobs, all optional:

```c
p.reconnect_attempts = -1;      // forever (default); 0 turns it off
p.reconnect_delay_ms = 1000;    // first retry
p.reconnect_max_delay_ms = 5000;// the ceiling it doubles up to
```
