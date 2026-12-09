# ztCord

A native Metro-style Discord client for **ztOS 0.2.3-BETA-1.3**, built for the
Samsung Galaxy S8 (`dreamlte`, 1440×2960). Text, pictures, GIFs and short video
only: there is no voice, WebRTC or audio-call code anywhere in the tree.

ztCord is written in C23 against the real **zrnSDK v2** (`zrnui` + `zrnapp`).
It draws its own UI, talks to Discord over REST v10 and Gateway v10, and owns
its media pipeline, cache and session storage.

![main page](docs/main.png)

More renders: [chat](docs/chat.png), [picker](docs/picker.png),
[animated GIF viewer](docs/media-gif.png). Generate them all with the scripts in
`scripts/` (output goes to `out/`).

## What is here

| Area | Files |
| --- | --- |
| Lifecycle, navigation, worker jobs, gateway handling | `src/app.c`, `src/app.h`, `src/main.c` |
| Metro widgets, markdown, message and card rendering | `src/ui/widgets.c` |
| Login, main pivot, channel list, chat, context menu | `src/ui/*.c` |
| Image / GIF / WebP viewer and video page | `src/ui/media_viewer.c`, `src/ui/video_page.c` |
| Attachment picker | `src/ui/picker.c`, `src/media/picker.c` |
| REST, Gateway, rate limits, Discord JSON | `src/net/*.c` |
| Decoding, video, 250 MB LRU cache, worker | `src/media/*.c` |
| Session and cache paths | `src/store.c` |
| Headless renderer and script interpreter | `src/headless.c` |
| Demo tree and fixtures | `src/mock.c`, `fixtures/` |
| Unit tests | `tests/` |

## Design

- **Pure black OLED Metro.** `#000000` background, one system accent, a
  small-caps category line over a light 38 px page title, a short accent bar,
  and hairline separators. No chrome, no gray cards beyond `#0B0B0B`.
- **One finger owns the screen.** Tap, 500 ms long-press and >8 pt drag are
  mutually exclusive. A long-press opens the message/attachment menu; a drag
  scrolls or swipes the pivot. Animated media pauses while the list moves.
- **Single UI thread.** The gateway and media workers only push events; the UI
  drains them and every `zrnui` call happens on the main thread.
- **Everything is a page.** Login, main, chat, image viewer, video and picker
  are page factories in one `Zframe`; `Zpage_set_content` rebuilds a page in
  place when new messages or media arrive.
- **Media cache.** Decoded files live in `~/.cache/ztcord/media/` under a
  250 MB LRU. Still images, animated GIF/WebP, Tenor/Giphy `gifv` stills,
  video posters and video playback (libav) share the same worker and eviction
  path. Chat cards use a static first frame; the viewer runs the clock.

## Requirements

- CMake ≥ 3.21, Ninja, a C23 compiler (GCC 16 or Clang 23 here)
- `freetype2`, `fontconfig`, `libpng`, `libjpeg`, `libwebp` + `libwebpdemux`,
  `giflib`, FFmpeg `libavformat`/`libavcodec`/`libswscale`/`libavutil`
- `libcurl`, `jansson`, `wayland-client`, `xkbcommon`, `egl`, `glesv2`
- The vendored SDK at `third_party/zrn-sdk` (already in this repo)

The zrnSDK path defaults to `../../third_party/zrn-sdk`; override it with
`-DZRN_SDK_DIR=...`.

## Build and test

```sh
cmake --preset host-debug
cmake --build --preset host-debug
ctest --test-dir build/host-debug --output-on-failure
```

Seven unit suites cover utilities, the model, markdown, session storage,
rate-limit buckets, the Gateway state machine and the media LRU.

## Run

```sh
# Live Wayland window (needs a compositor)
./build/host-debug/ztcord

# Local demo, no network and no window
./build/host-debug/ztcord --headless --mock --fixtures fixtures \
    --render out/main.png

# Drive the UI with the headless script interpreter
./build/host-debug/ztcord --headless --mock --fixtures fixtures \
    --script scripts/render-pages.txt
```

Useful options:

```text
--mock                  local demo servers, messages and fixtures
--page login|main|picker
--channel ID            open a channel at start
--size WxH              default 1440x2960
--scale N               default 4 (logical 360x740)
--fixtures DIR          media used by the demo tree
--headless              no Wayland window
--render PATH           render the current page to a PNG and exit
--script PATH           run script commands and exit
--animations            keep zrnui tweens on
```

Script commands include `wait MS`, `tick MS`, `tap X Y`, `hold X Y MS`,
`down/move/release X Y`, `text TEXT`, `key NAME`, `wheel DELTA`, `back`,
`logout`, `tab N`, `page login|main|picker`, `show channel ID`,
`show media ID` and `render PATH`.

The scripts under `scripts/` render login, both main tabs, a chat, the image,
GIF and video pages, and the picker. The generated PNGs land in `out/`.

## Package

```sh
./scripts/package.sh host-release
```

This builds Release and stages an install tree in
`dist/ztcord-host-release/` with:

- `usr/local/bin/ztcord`
- `usr/local/share/applications/ztcord.desktop`
- `usr/local/share/icons/hicolor/scalable/apps/ztcord.svg`
- `usr/local/share/ztcord/theme.ini` (OLED text-box colors)
- `usr/local/share/ztcord/fixtures/` (the demo media)

The Release preset links `zrnui`/`zrnapp` statically, so the staged binary has
no SDK `.so` dependencies.

Copy the tree to the phone (`rsync -a dist/ztcord-host-release/usr/local/
root@phone:/usr/local/`) or feed it to the normal ztOS package tooling.

## Adaptation notes

The original brief described a Rust `zrnui` crate and `zrn new` / `zrn render`
commands. The actual SDK in this tree is zrnSDK v2: a C library with a software
renderer, CMake, and the `zrn` tool limited to cross-building, pushing and
running. So ztCord is C23 + CMake, and the headless harness is a small
first-party PNG/script runner (`--headless --render/--script`) instead of a
framework command.

The stock `zrnapp` event loop had no per-frame callback, which made animated
GIF/WebP playback and gateway heartbeats impossible without blocking the window.
`third_party/zrn-sdk/zrnapp` now has `Zwindow_on_tick(callback, user_data)`
(called after `Zroot_tick` in the Wayland loop, with a no-Wayland stub), and
`main.c` wires `app_tick` into it.

## aarch64 build

```sh
./scripts/build-aarch64.sh
```

The helper uses Docker when it is installed and Podman otherwise. It builds
`packaging/Dockerfile.aarch64` once (Arch Linux ARM plus the zrnSDK and ztCord
dependencies), then compiles natively as your user inside that container. On an
x86_64 host Docker needs aarch64 `binfmt` (`qemu-user-static`); if
`docker run --platform linux/arm64 ...` says `exec format error`, register it
once with:

```sh
docker run --privileged --rm tonistiigi/binfmt --install arm64
```

The output is a complete stowed tree at
`dist/ztcord-aarch64/usr/local/` (binary, `.desktop`, icon, `theme.ini` and
fixtures). The binary is a real ARM aarch64 ELF; the helper also runs a headless
render smoke test inside the container, under aarch64, before it is copied out.

Runtime libraries are linked dynamically against Arch Linux ARM. The ztOS
package list (`os/packages/common`) carries `jansson`, `libwebp`, `giflib`,
`ffmpeg` and `libjpeg-turbo` for ztCord; `curl`, `wayland`, `freeType`,
`fontconfig`, `libpng` and `libglvnd` were already there. On a phone that was
flashed before those lines existed:

```sh
sudo pacman -S --needed jansson libwebp giflib ffmpeg libjpeg-turbo
```

Copy the staged tree with the usual package tooling, or:

```sh
rsync -a dist/ztcord-aarch64/usr/local/ root@phone:/usr/local/
```

The cross presets (`phone-debug`, `phone-release`) are still available for a
sysroot build. They need an aarch64 sysroot from `third_party/zrn-sdk/tools/zrn
sysroot` (Podman), or an equivalent tree exported with Docker, in
`ZRN_SYSROOT`; they are not required by the container build above.

## Storage

- `~/.config/ztcord/session.json` — token, user id and names, mode `0600`
- `~/.cache/ztcord/media/` — decoded media and downloads, 250 MB LRU

The token is written atomically and never logged.
