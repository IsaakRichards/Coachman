# Coachman

**Android Auto for Sailfish OS.** Coachman puts a Sailfish phone, starting with the
Commodore Callback 8020, on a car's Android Auto screen. It speaks the Android Auto
projection protocol directly to the head unit, the same way the phone side of
Android Auto does, with no Google software involved.

> **Status: first milestone, in progress.** The goal right now is to get through the
> wireless handshake and show a moving test picture on a real car screen. Maps, music
> and calls come after that works.

## What works today

| Part | State |
|---|---|
| Protocol core (framing, TLS, version, service discovery, channels, video setup, acks, touch, ping, shutdown) | ✅ done, covered by tests |
| Wireless bootstrap messages (Bluetooth RFCOMM: where to connect, car Wi-Fi details) | ✅ done, covered by tests |
| Fake head unit + PC phone tool, streaming real H.264 end to end over TCP | ✅ done, checked on every push |
| Sailfish app: Bluetooth via BlueZ, joining the car Wi-Fi via ConnMan, GStreamer test pattern, Silica UI | 🚧 written, **not yet built or run on a device** |
| Wired USB (the phone acting as a USB accessory) | ⏳ later; depends on the phone's kernel |
| Car UI: maps (Pure Maps), music (MPRIS), calls and messages | ⏳ later |

## How a session goes

```
car (head unit)                          phone (Coachman)
── Bluetooth RFCOMM, UUID 4de17a00-52cb-11e6-bdf4-0800200c9a66 ──
WifiStartRequest {ip, port}        ->
                                   <-    WifiInfoRequest
WifiInfoResponse {ssid, key, ...}  ->
                                         (joins the car's Wi-Fi)
                                   <-    WifiStartResponse, WifiConnectStatus
── TCP to ip:port (usually 5288) ──
VERSION_REQUEST                    ->
                                   <-    VERSION_RESPONSE
TLS 1.2 inside SSL_HANDSHAKE messages    (the car is the TLS client, the phone the server)
AUTH_COMPLETE                      ->    (status ≠ 0: the car refused the phone's certificate)
                                   <-    SERVICE_DISCOVERY_REQUEST
SERVICE_DISCOVERY_RESPONSE         ->    (channels, screen size, touch size)
                                   <-    CHANNEL_OPEN_REQUEST (video, input)
                                   <-    AV SETUP_REQUEST, VIDEO_FOCUS_REQUEST
SETUP_RESPONSE, VIDEO_FOCUS        ->
                                   <-    START, H.264 codec config, frames…
MEDIA_ACK, touch events, pings     ->
```

Frames: `channel(1) flags(1) size(2) [total size(4) on a first frame] payload`, where flags
are FIRST=1, LAST=2, CONTROL=4 and ENCRYPTED=8. Messages of 16 KiB or more are split, and
each frame is encrypted on its own. See [`core/include/coachman/`](core/include/coachman).

## The certificate question

Cars only accept a phone that presents a certificate they trust, and **Coachman ships
none**. The app lets you point at your own certificate and key (PEM files) in Settings,
or make a self-signed test certificate. The test certificate works with the fake head
unit; real cars will most likely refuse it, and the log then says *"the head unit
rejected the phone certificate"*. Getting past that on a given car is the open question
for this project, so test that before building anything else on top.

The head unit's own certificate fingerprint is shown in Settings after each connection.

## Try it on a PC, without a car

Needs `cmake`, a C++17 compiler and OpenSSL headers (`sudo apt install cmake g++ libssl-dev`).

```sh
cmake -S . -B build && cmake --build build -j
ctest --test-dir build              # protocol tests

# terminal 1: a pretend car
./build/coachman-fakehu --save got.h264

# terminal 2: Coachman's phone side, streaming a test clip
ffmpeg -f lavfi -i testsrc=size=800x480:rate=30 -t 20 -pix_fmt yuv420p -c:v libx264 \
       -profile:v baseline -x264-params slices=1:keyint=30 -f h264 clip.h264
./build/coachman-phone 127.0.0.1 --h264 clip.h264

ffplay got.h264                     # what the "car" received
```

The phone app can connect to the same fake head unit: on the Callback, pull down and
choose **Connect to test head unit**, then enter the PC's IP address.

## Releases

Every push to `main` is tested, built for Sailfish OS (aarch64 and armv7hl, against
Sailfish OS 5.0 and newer) and published on the
[Releases page](https://github.com/IsaakRichards/Coachman/releases) with the RPMs and
the PC test tools. If any step fails, no release is made for that push. On the phone:

```sh
devel-su pkcon install-local harbour-coachman-*.aarch64.rpm
```

## Build the Sailfish app yourself

With the [Sailfish SDK](https://docs.sailfishos.org/Tools/Sailfish_SDK/):

```sh
sfdk config target=SailfishOS-<version>-aarch64   # or armv7hl, to match the phone
sfdk build
sfdk deploy --sdk                                  # or copy the RPM from RPMS/ to the phone
```

The app runs unsandboxed (`Sandboxing=Disabled`), because it needs raw Bluetooth RFCOMM
through BlueZ and needs to join the car's Wi-Fi through ConnMan. It will not pass Harbour
store checks; it is meant for sideloading or Chum.

## Layout

```
core/        portable C++17 protocol library (OpenSSL only)
tools/       coachman-fakehu (pretend car) and coachman-phone (PC phone side)
tests/       protocol tests, run in CI with sanitizers
app/         Sailfish app: Qt 5 / Silica UI, BlueZ, ConnMan, GStreamer
rpm/         package spec
```

## Next steps

1. Build the app with the SDK and fix whatever the compiler finds.
2. Phone → fake head unit on a PC over Wi-Fi (no car needed).
3. Phone → car over Bluetooth: does the car start the wireless handshake? Does it accept the certificate?
4. Test picture on the car screen. 🎯
5. Then the real car UI: an off-screen QML scene encoded instead of the test pattern, touch routed into it, Pure Maps for navigation.

## Credits

Protocol knowledge comes from these open-source projects:
[aasdk](https://github.com/f1xpl/aasdk) (GPL-3.0; message IDs and field numbers),
[aa-proxy-rs](https://github.com/aa-proxy/aa-proxy-rs) (wireless bootstrap) and
[AARE](https://github.com/prototux/AARE) (phone-side roles). The idea came from
[Gearslip](https://github.com/twinksoftware/Gearslip), an Android app that does this
for de-Googled Android phones. No code is copied from it.

Not affiliated with Google. Android Auto is a trademark of Google LLC.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).
