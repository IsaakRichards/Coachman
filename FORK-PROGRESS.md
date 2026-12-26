# Fork progress — since the first localization PR

This is where my fork (`72ka/Coachman`) has got to since the first pull request (the
Czech UI + Czech neural voice, still open). It is a lot, so rather than pile it onto the
open PR I am sending it as its own so you can see the direction. Everything below has been
tested on a Commodore Callback 8020 in a 2023 Chevrolet Trailblazer unless marked
otherwise. Happy to split any of it into smaller PRs, or to keep the more speculative
parts in the fork if you'd rather not carry them upstream.

## Languages (UI)

- **German, Polish and French** added as complete translations, on top of the Czech from
  the first PR. So the app now ships **5 UI languages**: English (source), Czech, German,
  Polish, French — each a full `translations/harbour-coachman-<lang>.ts` the build globs
  automatically. Polish carries its 3 plural forms, French 2.

## Neural voices

- **Multi-language neural voice.** The Piper/sherpa-onnx engine now loads a model **per
  language** (`synthesizePiper(text, modelPath, …)` caches a TTS per model), and the voice
  layer picks the model for the current locale, falling back to the English Flite voice
  when there is none.
- **Voices are downloaded in the app, not shipped with it.** A new `VoiceStore` +
  **Settings → Voices** page downloads a language's model into
  `~/.local/share/harbour-coachman/voices/<lang>.onnx` (with progress, cancel, remove,
  "remove all"). A small `voices.json` catalog lists the voices, so new ones can be added
  without an app release. The RPM no longer bundles any model — only the shared runtime
  (library, `espeak-ng-data`, `tokens.txt`) — so a **fresh install is ~60 MB smaller** and
  English works offline out of the box. Hosting is a `Build voices` GitHub workflow that
  processes the models and publishes them as a `voices` release.
  (Currently offered: Czech Kasandra, German Thorsten, English Ryan, Polish Gosia, French
  Siwis.)
- **Spoken directions over music, fixed.** Request audio focus so the car plays the speech
  channel while our music is ducked (not just when silent); don't release focus while our
  music is still playing (it made the car pause the music); a longer lead-in so the first
  word isn't clipped, and a longer tail so the previous prompt doesn't bleed into the next.
- **Option: speak the turn without the street name** (Settings → Map → Say street names).
  The car screen still shows the full instruction.

## Wireless Android Auto

- **Enabled in the device build** (`-DCOACHMAN_WIRELESS=ON`). The app now offers the
  wireless flow (Bluetooth RFCOMM → the car's Wi-Fi via ConnMan). Confirmed **connecting to
  a real car both wirelessly and over USB**, with in-car music and the Czech voice working,
  the music ducking for prompts.
  - Known issue (not yet fixed): while on the car's Wi-Fi the phone loses internet (that
    Wi-Fi has no internet and becomes the default route), so anything server-backed —
    search, routing, traffic — is unavailable wirelessly. Fixable by keeping the default
    route on cellular; deferred for now.

## Maps & routing

- **Avoid toll roads** (Settings → Map). FOSSGIS OSRM rejects `exclude=toll`, so when the
  option is on the route goes through **Valhalla** (`use_tolls=0`) asked for in OSRM output
  format, parsed by the existing `Route::fromOsrm`; falls back to the normal router if that
  fails.
- **Live traffic (experimental).** Reads Google Maps' public, logged-out, key-less
  directions endpoint to get the in-traffic time and congestion spans, and rescales the
  OSRM arrival time. This is the approach of **Vela Maps** (GPL-3.0); the request shape (the
  `pb` string, endpoint, browser identity) is kept current by fetching Vela's signed,
  auto-updating `calibration.json`, so a later Google change is picked up without a new
  build. Off by default, contacts Google only while navigating, degrades harmlessly on any
  failure. Confirmed returning a real traffic factor in the car.
- **Live-traffic colouring of the route** — amber/orange/red by congestion level, like
  other maps (approximate, since the spans follow Google's route rather than ours).
- **Optional choice of alternative routes** (Settings → Map). On by default; off goes
  straight to the fastest route instead of the choice page.

## Tooling & tests

- `coachman-fakehu` and `coachman-usbhost` gained `--save-speech` to keep the directions
  channel on its own, so music-vs-voice can be heard separately.
- Speech-path logging to diagnose the in-car audio behaviour.
- `fetch-piper.sh` now fetches only the voice **runtime** (no HuggingFace model, no Python);
  retries transient download failures.

## Notes

- This is a deliberately independent, multi-language direction for the fork; I don't expect
  all of it upstream. The licensing is fine (GPL-3.0 throughout; the traffic code is ported
  from Vela, also GPL-3.0, with attribution in the source).
