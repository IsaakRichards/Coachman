# Coachman

**Android Auto for Sailfish OS.** Coachman puts a Sailfish phone, starting with the
Commodore Callback 8020, on a car's Android Auto screen. It speaks the Android Auto
projection protocol directly to the head unit, the same way the phone side of
Android Auto does, with no Google software involved.

![Coachman's car screen, previewed on the phone](coachman.png)

> **Status: it works in the car, wired and wireless.** Driving a Commodore Callback 8020 with a
> 2023 Chevrolet Trailblazer, Coachman shows its home screen, its own map with spoken
> turn-by-turn directions (a Czech neural voice in this fork), live traffic on the arrival time,
> discreet speed-camera warnings and music controls, and plays the phone's music through the
> car's speakers — confirmed both over USB and over the wireless link, with the phone keeping
> its own internet (on mobile data) throughout.
>
> **Not working yet:** phone calls (the call screen, contacts and dialling are built, but placing
> a call is still refused by the modem on this phone). Wireless ships in the app; build with
> `-DCOACHMAN_WIRELESS=OFF` to leave it out.

## What works today

| Part | State |
|---|---|
| Protocol core (framing, TLS, version, service discovery, channels, video setup, acks, touch, ping, shutdown) | ✅ done, covered by tests |
| Wireless bootstrap messages (Bluetooth RFCOMM: where to connect, car Wi-Fi details) | ✅ done, covered by tests |
| Fake head unit + PC phone tool, streaming real H.264 end to end over TCP | ✅ done, checked on every push |
| Sailfish app: Bluetooth via BlueZ, joining the car Wi-Fi via ConnMan, video encoded with the bundled OpenH264, Silica UI | ✅ runs on a Commodore Callback 8020 and shows its picture in a 2023 Chevrolet Trailblazer over USB |
| Wired USB: accessory protocol, FunctionFS descriptors, phone-side helper, relay | ✅ done; core and relay covered by tests |
| Wired USB on the Callback itself | ✅ works in the car |
| Car screen: clock, music controls (SimpMusic first, or any other MPRIS player), touch and steering-wheel media keys | ✅ works in the car |
| Map: moving, tilted vector map; search and nearby places from the car; a choice of routes; stops on the way; lanes, exits and speed limits; rerouting; tiles stored along the route | ✅ works in the car |
| Music through the car's speakers, over Android Auto's own sound channel | ✅ works in the car |
| Spoken directions, on the car's own speech channel, with the music turned down meanwhile | ✅ works in the car (Flite English is built in; this fork adds downloadable neural voices, see [Voices](#voices)) |
| Live traffic on the arrival time and jams on the route (opt-in, read from Google Maps without an account) | ✅ works in the car |
| Speed-camera warnings (opt-in, from OpenStreetMap): a discreet badge and a soft chime | ✅ works in the car |
| Wireless: phone → car over Bluetooth and Wi-Fi, keeping the phone's internet on mobile data | ✅ works in the car (reconfigures the car's Wi-Fi to a gateway-less route and brings mobile data up, so other apps and live traffic keep working) |
| Phone: incoming/active call screen, favourites and all contacts, dialling by keypad or by name, through oFono (audio via the car's Bluetooth hands-free) | ✅ fully working — caller name and contact photo, answer/reject, in-call mute and hang-up, keypad and by-name dialling; calls are placed through the root helper |
| Messages | ⏳ later |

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
                                   <-    AV SETUP_REQUEST (H.264)
SETUP_RESPONSE                     ->
                                   <-    START, VIDEO_FOCUS_REQUEST
VIDEO_FOCUS                        ->
                                   <-    H.264 codec config, frames…
MEDIA_ACK, touch events, pings     ->
```

Frames: `channel(1) flags(1) size(2) [total size(4) on a first frame] payload`, where flags
are FIRST=1, LAST=2, CONTROL=4 and ENCRYPTED=8. Messages over about 16 KB are split, and
each frame is encrypted on its own. See [`core/include/coachman/`](core/include/coachman).

## Wired (USB)

For wired Android Auto the car is the USB host and the phone must look like an
*Android accessory* (Google's IDs 18D1:2D00, one interface with a bulk IN and a bulk OUT
endpoint). After that, the same Android Auto stream flows as over Wi-Fi.

```
car ──USB──> coachman-usbd (root helper) ──/run/coachman/usbd.data──> Coachman app
```

* **coachman-usbd** is installed with the app as a system service. It idles until you
  turn on **Wired (USB)** in Coachman. Then it stops usb-moded, reconfigures the phone's
  USB gadget (`g1`) through configfs and relays the USB link to the app. Turning Wired off
  puts the gadget back and starts usb-moded again. While Wired is on, USB file transfer and developer
  mode over USB are unavailable.
* It borrows the existing gadget instead of adding a second one, because Android-based
  kernels (built with `CONFIG_USB_CONFIGFS_UEVENT`) are made for just one. Some refuse a
  second gadget (*"Cannot allocate memory"*). Others, such as Android's 5.10 kernel, accept
  it, but look at the first gadget when the car asks something, find it unbound and never
  answer, so the car sees nothing at all.
* The app's log shows how far the car gets: `USB: port: configured` means it accepted the
  phone as a USB device; staying at `not attached` or `powered` means it never did.
* It uses **FunctionFS** if the kernel has it (and then answers the car's accessory
  requests itself), or else the Android kernel's **f_accessory** driver.
* **Show up to the car as** (Settings): *Phone first, then switch* (the default) behaves
  like an Android phone: it waits for the car's accessory requests, then reconnects as an
  accessory. *Accessory right away* presents 18D1:2D00 from the start.
* If the car accepts the phone but sends nothing (12 seconds as an accessory, 30 as a
  phone), Coachman reconnects the other way, up to three times. The log says how many
  bytes went each way.

* **Stop** ends the session and then looks like a plain phone to the car, so that it does not
  start over. Unplug the phone or tap **Connect again** to go back.

### Checking the Callback's kernel

In Coachman: Settings → **Check this phone's USB support**. The results appear in the log.
Or over SSH:

```sh
devel-su /usr/libexec/harbour-coachman/coachman-usbd --probe
```

What matters is `configfs usb_gadget: yes`, plus either `can create 'ffs' function: yes`
or `can create 'accessory' function: yes`.

### Testing with a PC instead of the car

`coachman-usbhost` (in the PC tools on the Releases page) plays the car on the end of a
USB cable:

1. On the phone: turn on **Wired (USB)** in Coachman.
2. Plug the phone into your Linux PC.
3. On the PC: `sudo ./coachman-usbhost --save got.h264 --save-audio music.pcm --save-speech speech.pcm`
   (with *Phone first, then switch*, the default: add `--switch VID:PID`, the phone's IDs from `lsusb`).
4. `ffplay got.h264` shows what the "car" received; the `.pcm` files play as above (the music is
   turned down while the directions play).

## The log

The app's log is also saved on the phone as `~/Documents/coachman-log.txt` (the run before it
as `coachman-log-previous.txt`), and the pulley menu has **Copy log**.
**Save log** keeps a dated copy in Documents that later runs do not overwrite.

## Video

The picture is encoded in software with [OpenH264](https://github.com/cisco/openh264) (BSD
licence), built into the app. Sailfish's hardware encoder element, `droidvenc`, only accepts
camera buffers, so it cannot encode a picture the app draws.

## Music

The car screen controls players over MPRIS. Sailfish's Android AppSupport offers Android
players there too, so **SimpMusic** (`com.maxrave.simpmusic`) appears as
`org.mpris.MediaPlayer2.AppSupport.com.maxrave.simpmusic`. Coachman prefers it, and starts it
through its launcher entry when play is pressed and no player runs. Another player takes over
the screen only while it plays and SimpMusic does not. To see what is there:

```sh
dbus-send --session --print-reply --dest=org.freedesktop.DBus / org.freedesktop.DBus.ListNames | grep mpris
```

## Sound

While connected, the phone's music plays in the car and the phone's speaker is silent.
**Settings → Play music in the car** turns this off; **Check sound without a car**, beside
it, tells in the log whether the music can be caught while something plays.

* The car is asked for its speakers when there is something to hear, and has them back 3
  seconds after it ends. If the car takes them (radio, a call), the player is paused; after a
  call it plays on. Unplugging pauses it too.
* The car sets the loudness, but the phone's own media volume counts as well: keep it up.
* Calls, ringtones and alarms stay on the phone.

How it works (`app/src/CarSound.cpp`): Coachman adds an output named `coachman` to PulseAudio
(`module-pipe-sink`), moves the music to it, Android apps' included, and reads it from a pipe.
The microphone is not involved. The log names each stream it finds, with its role and group.

`coachman-fakehu --save-audio out.pcm` and `coachman-usbhost --save-audio out.pcm` keep the
music the pretend car hears: `ffplay -f s16le -ar 48000 -ac 2 out.pcm`. Add
`--save-speech speech.pcm` to keep the spoken directions on their own channel too
(`ffplay -f s16le -ar 16000 -ac 1 speech.pcm`), to hear that the music was turned down while
they played.

## Phone

A fourth button, **Phone**, joins Home, Maps and Music in the menu. As with stock Android
Auto, Coachman only drives the call and draws the screen — the call's audio goes through the
car's **Bluetooth hands-free**, so the phone must be paired with the car for sound.

* **Incoming and in-progress calls** take over the whole screen, over whatever is shown: an
  incoming call offers Answer and Decline; an active one shows its timer, Mute and Hang up.
* **Dialling** has a letter keyboard to find a contact by name and a number keypad to dial.
  The contact list — favourites first, then everyone, one number each — scrolls with a finger
  or the up/down arrows. Tapping a contact only selects it (it is ringed and shown in the
  field); nothing is called until the green **Call** button, which dials the selected contact,
  or else the number typed. Pressing Call brings up the call screen at once.
* **Contacts** are read for the app by the root helper **coachman-usbd** (the app cannot open
  the phone's privileged contacts database itself), over the same control socket it uses for
  wired USB; numbers are normalised to international form. Calls go through **oFono**,
  Sailfish's telephony stack.

## Android maps apps — Waze and Google Maps (experimental)

An Android maps app installed in the phone's AppSupport can have a page of its own on the car's
screen. Currently **Waze** and **Google Maps** are offered; in Settings you pick one (or
Coachman's own map), and it can take the place of Coachman's maps and sit beside the music on
the home screen. Touch, Back and an on-screen keyboard work.

**Privacy note:** Waze and Google Maps are Google apps — they usually need a Google account and
collect your location and trips (for profiling and ads). Coachman's own map and navigation need
no account and build no profile of you (they only query open map servers). Prefer the built-in
map if you'd rather not be tracked.

The root helper starts a small program (`tools/androidapp`) inside AppSupport, as the shell user.
It opens the chosen app on a hidden display, captures it, and sends it as hardware-encoded H.264
with Coachman's menu drawn on top. The app closes about a minute after the car disconnects. It
relies on Android calls that are not public, so an AppSupport update can break it. It has been
tried on one Callback 8020 (Sailfish OS 5.3) with one head unit, over wireless.

The page needs `tools/androidapp/appstream.dex`, made with a JDK and an Android SDK before the
RPM is built. Without it the app builds all the same, just without Waze:

```sh
ANDROID_SDK=/path/to/sdk tools/androidapp/build.sh
```

## Maps

Coachman draws its own map and works like the one in stock Android Auto, without Google: no
account and no key, and nothing goes to a Google server (the one exception is the optional
live-traffic feature below, which you turn on yourself).

* **Home** shows the map with the next turn, beside the music (Settings can leave out the map, and
  move the menu bar to the bottom). **Maps** has all of it.
* **Where to?** Say it (see [Search by voice](#search-by-voice)), type an address (only while the car
  stands still), or tap Gas, Food, Coffee,
  Groceries, Parking or Hotels, or a recent place. During a drive these look along the route.
* **Before a drive** up to three routes are on the map with their times; tap one, then Start.
  During a drive a place can be added as a stop on the way.
* **On the way**: the turn and the one after it, lanes, exit numbers, the speed limit, arrival
  time, an overview of the route, and a new route when you leave this one.
* **Live traffic and speed cameras** are optional (Settings), both off by default. Traffic
  adjusts the arrival time and shades jams on the route; it reads Google Maps without an
  account (see the notes below). A speed camera ahead brings a discreet badge and a soft chime,
  from OpenStreetMap data — advisory, and illegal to use while driving in some countries.
* **The voice** is made on the phone. [Flite](https://github.com/festvox/flite) (American
  English) is built in and always works; a clearer neural voice for your language can be
  downloaded in the app (see [Voices](#voices)). The loudspeaker button silences it.
* **Colours** follow the sun; Settings has *always light* and *always dark*.

**Try the car screen here**, on the app's first page, shows all this on the phone, voice
included. With **Demo drive** the map follows a route without moving. The phone's own **Maps**
page starts a route at once.

| What | From | Sent there |
|---|---|---|
| Map tiles | [OpenFreeMap](https://openfreemap.org) | which tiles; kept on the phone (up to 400 MB) and fetched ahead along a route |
| Routes | [OSRM at FOSSGIS](https://routing.openstreetmap.de/about.html) | start, stops and destination |
| Speed limits | [Valhalla at FOSSGIS](https://valhalla.openstreetmap.de) | the route, 40 km at a time |
| Search | [Photon by Komoot](https://photon.komoot.io), or else [Nominatim](https://nominatim.openstreetmap.org) | the text or the kind of place, and roughly where you are (about 1 km) |

Each of them sees your IP address, as any website does. They are free, shared services, so
Coachman asks sparingly: a new route at most every 10 seconds, and Nominatim only for a
finished search that Photon could not answer. If neither answers, places nearby come from the
map tiles on the phone. A new route needs a connection; a route in progress does not.

### Search by voice

Tap the microphone, on the map and on every search page, or press the voice button on the
steering wheel. Then say *"gas station"*, *"take me home"*, *"Joe Patti's Seafood"* or a street and town.
It stops listening by itself; tapping the microphone again is quicker. *"Never mind"* goes back.

It needs [Speech Note](https://openrepos.net/content/mkiol/speech-note) on the phone, with an
English speech-to-text model downloaded in it and chosen as the default. On the Commodore
Callback you can install it in one tap from the **CallRack** store (which pulls the author's
own build) — handy if you can't reach OpenRepos; the author's build is required because the
one made for the Jolla Store lacks the service other apps use. A small Whisper model writes
street numbers as digits, which finds addresses best. Speech becomes text on the phone,
without a network; only the text is then searched for, as if it were typed.

* The car's own microphone is used if the car lends it, and the phone's if not. **Settings → Search
  by voice with the car's microphone** always uses the phone's when off.
* Music pauses while it listens. Spoken directions keep quiet meanwhile.
* The recording from the car lies in memory (`$XDG_RUNTIME_DIR`) until it is read, and is then
  deleted. The log tells how long it was, not what was said.

How it works: `core/` opens the car's microphone channel and finds the end of the sentence
(`VoiceRecorder`), `app/src/VoiceSearch.cpp` talks to Speech Note over D-Bus, and `map/VoiceQuery.cpp`
tells a category or a saved place from a name.

**Live traffic** (Settings → *Live traffic*, off by default, experimental) adjusts the arrival
time and shades jams on the route. No free, anonymous source of it exists, so Coachman reads
Google Maps without an account, the way Vela does (see the notes at the end); it may break if
Google changes, contacts Google only while navigating, and falls back to open-road times when
it cannot read an answer.

How it works (`map/`): the ground is painted from vector tiles on another thread, somewhat
larger than the screen, and each frame turns and tilts it into place. Names, the route and
the arrow go on top. Between GPS fixes the arrow moves on along the route.

## Voices

Spoken directions are synthesised on the phone. [Flite](https://github.com/festvox/flite)
(`cmu_us_slt`, American English) is built into the app and always works without a download.
For a clearer, natural voice in your own language, the app can download a small neural
[Piper](https://github.com/rhasspy/piper) model (Settings → **Voices**). The app offers the
voice for the phone's current language — the one the directions use — and the catalog has one
per language Coachman is translated into:

| Language | Voice |
|---|---|
| Czech | Kasandra |
| German | Thorsten |
| English | Ryan |
| Polish | Gosia |
| French | Siwis |
| Slovak | Lili |
| Dutch | Ronnie |
| Finnish | Harri |
| Russian | Irina |
| Italian | Paola |
| Spanish | DaveFX |

A model is about 60 MB and lands in `~/.local/share/harbour-coachman/voices/<lang>.onnx`, where
it survives app updates until **Remove all voices**. The catalog (`voices.json`) and the models
are hosted on the project's releases, so voices can be added without a new app build. Flite is
the fallback whenever no neural model for the language is present, or the neural runtime is
missing — it ships for **aarch64 only**, so armv7hl phones use the English Flite voice. The
runtime is [sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx) with espeak-ng phonemisation
(`voice/Piper.cpp`, `app/src/VoiceStore.cpp`).

## The certificate question

Cars only accept a phone that presents a certificate they trust. By default Coachman
downloads the **Android Auto certificate** — the certificate (and key) Google ships in
the official Android Auto app, extracted and published at
[iscle/android-auto-certificates](https://github.com/iscle/android-auto-certificates)
(`android-auto/latest/`). Before trusting a download Coachman verifies it: the Google
Automotive Link CA (SHA-256 `49e52efc…c4ad17f`) must be in the chain, and the key must
match the leaf and not be expired. It also reads the repository's `metadata.json` version
and re-downloads when a newer certificate is published (Settings → *Check for update*, and
automatically on launch). This is the one option likely to work on a modern car, because
the car trusts Google's issuer; the certificate rotates (the current leaf expires 2027-03-04)
but the CA is valid to 2044, so updates keep working.

Settings also offers self-signed options for older, lenient head units: a unique
self-signed certificate generated per phone, or a shared Coachman certificate (public and
identical across installs, similar to the built-in certificate in F-Auto). Neither is
issued by Google, so a car that checks the issuer will reject them. The app also lets you
point at your own certificate and key (PEM files), make a separate self-signed test
certificate, or load one from a
**URL** (Settings → Certificate URL) — handy for a community certificate that works on
older head units, or your own hosted one. The separate test certificate works with the
fake head unit; real cars may refuse it, and the log then says *"the head unit
rejected the phone certificate"*. Getting past that on a given car is the open question
for this project, so test that before building anything else on top.

Settings checks the phone certificate as soon as it is loaded: that the certificate and key match, any intermediate certificates in the PEM parse, and when it expires (with a warning in the last 30 days). The full chain in the PEM is sent to the car. The head unit's own certificate fingerprint is shown in Settings after each connection.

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
tools/fetch-openh264.sh                            # the H.264 encoder Coachman bundles
tools/fetch-flite.sh                               # and the voice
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
map/         the map: tiles, drawing, search, routes and following them
carui/       the car screen: drawing, touch and keys (QtGui only)
video/       H.264 encoder and colour conversion
voice/       text to speech
tools/       coachman-fakehu (pretend car over TCP), coachman-usbhost (pretend car over USB),
             coachman-phone (PC phone side), usbd/ (the phone's wired-mode helper; also reads the contacts)
tests/       protocol tests, run in CI with sanitizers
app/         Sailfish app: Qt 5 / Silica UI, MPRIS, BlueZ, ConnMan, oFono (calls)
rpm/         package spec
```

## Next steps

1. Get placing a call working (the modem refuses Dial on this phone), then add recent calls
   and messages.
2. Harden live traffic against Google's changes, and widen speed-camera coverage.

## Navigation: a Vela-style Pure Maps provider (future reference)

Navigation renders through Pure Maps (native Sailfish Qt/QML, so it drops straight into the
projected scene). Vela Maps (github.com/PimpinPumpkin/Vela, GPL-3.0) can't be used directly — it's
a native Android app (Kotlin, MapLibre, Jetpack Compose) and would need the Android compat layer
plus awkward surface compositing. But its `:core` is a UI-free extractor (no MapLibre, no WebView),
which is exactly the recipe to reimplement as a Pure Maps provider in Python. How Vela's `:core`
gets Google data, logged out and keyless:

- **Place search:** `GET /search?tbm=map&q=<q>&pb=<SearchPb>`; results in positional arrays — name
  `[1][11]`, rating `[1][4][7]`, lat/lng `[1][9][2]`/`[1][9][3]`, feature id `[1][10]`. Separate
  autocomplete endpoint (`SuggestParser`).
- **Directions + traffic:** FOSSGIS OSRM `route/v1` first, then Google
  `/maps/preview/directions?pb=<DirectionsPb>` in parallel; geometry delta-encoded at `[0][7][i]`.
  Traffic comes only from Google directions (in-traffic duration `[10][0][0]`, congestion spans
  `route[3][5][0]`); `applyTraffic` rescales OSRM's free-flow times to Google's typical times.
- **Geocoding:** forward via Google search (Photon for house numbers); reverse via Nominatim
  `/reverse` (Google's map search won't reverse a coordinate).
- **Identity:** logged out, no static credential; `GoogleSession` pre-seeds `SOCS`/`CONSENT`
  cookies and uses a desktop-Chrome user agent, never downgrading `CONSENT`.

Mapping onto Pure Maps provider slots:

1. **Geocoder** — forward (Vela's `/search?tbm=map` grammar + `SearchPb`), autocomplete, reverse
   (Nominatim).
2. **Router** — OSRM first (Pure Maps already ships one), then Google directions for the traffic
   numbers, then `applyTraffic`. Needs a port of `PolylineCodec` and `DirectionsPb`.
3. **Shared session module** — `GoogleSession` cookie seeding + Chrome headers, used by both.

A sensible v1 scope: search, autocomplete, reverse, driving directions, traffic. Defer photos,
reviews and popular-times — those live in Vela's `:app` WebView scrapes and need a browser engine
the headless Pure Maps backend doesn't have.

Obstacles to expect:

- It's Kotlin → reimplement in Python. The `pb` request grammar (`PbBuilder`/`SearchPb`/
  `DirectionsPb`) and the positional-array parsing are the fiddly parts.
- Google rots the field paths. Vela ships endpoints/field-paths/templates as a signed
  `calibration.json` and throws `CalibrationNeededException` on mismatch. Prefer reading Vela's
  published `calibration.json` over hardcoding `[1][11]`-style indices, so the provider rides
  Vela's maintenance instead of chasing Google.
- TLS fingerprint: Vela uses Cronet; plain Python `requests` may be refused where Chrome isn't.
  `curl_cffi` (impersonates Chrome's TLS) is the likely fix — test early.
- License: both Vela and Pure Maps are GPL-3.0, so reusing the logic is clean.

## Credits

Protocol knowledge comes from these open-source projects:
[aasdk](https://github.com/f1xpl/aasdk) (GPL-3.0; message IDs and field numbers),
[aa-proxy-rs](https://github.com/aa-proxy/aa-proxy-rs) (wireless bootstrap) and
[AARE](https://github.com/prototux/AARE) (phone-side roles, message order, USB framing). No code is copied from
any of them.

The map's night colours are those of [Vela Maps](https://github.com/PimpinPumpkin/Vela) (GPL-3.0). Map data
© OpenStreetMap contributors (ODbL), in the schema of © OpenMapTiles.

Not affiliated with Google. Android Auto is a trademark of Google LLC.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).
