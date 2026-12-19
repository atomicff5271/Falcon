# Falcon

**A native C++20 reimplementation of the Minecraft: Java Edition client, with its own launcher.**

**Version 1.4.5** | targets **Minecraft: Java Edition 26.4**.

![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)
![CMake](https://img.shields.io/badge/CMake-3.20%2B-064F8C.svg)
![Graphics](https://img.shields.io/badge/graphics-OpenGL%20%7C%20Vulkan-5586A4.svg)
![Platforms](https://img.shields.io/badge/platform-Windows%20%7C%20Linux%20%7C%20macOS-lightgrey.svg)
[![License](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)

> **Credit:** Falcon was originally created by **itarqos5** at [github.com/itarqos5/Falcon](https://github.com/itarqos5/Falcon). This repository is a modified copy of that project; the main credit for Falcon belongs to the original author and repository. Changes here are additions on top of that work.

Falcon rebuilds the Minecraft: Java Edition client from the ground up: the title screen and menus, the
world generator, survival and creative gameplay, multiplayer, and OpenGL and Vulkan renderers. It does
not wrap the Java client and does not start a JVM. The companion **Falcon Launcher** opens with a
choice: sign in with Microsoft for your profile, skin, and online servers, or type a local player name
and play offline without an account. Either way it downloads the game's files and starts the native
client.

This repository contains no Minecraft code, assets, or data. Falcon reads the textures, sounds,
language files, and data of a Minecraft: Java Edition installation at run time. A Microsoft account is
optional; an offline account needs no account at all. No Java installation is required.

> Falcon is an independent project and is not affiliated with, endorsed by, or supported by Mojang
> Studios or Microsoft. Minecraft is a trademark of Mojang AB. Falcon is under active development and
> is not feature-complete; see [Roadmap and known limitations](#roadmap-and-known-limitations).

## Screenshots

### Launcher

![Launcher UI](assets/screenshot.png)

<!-- The launcher screenshot lives at assets/screenshot.png. -->

### In game

| | |
| --- | --- |
| ![Title screen](docs/screenshots/01-title-screen-16mb.jpg) | ![In game at render distance 8](docs/screenshots/02-in-game-render-distance-8.jpg) |
| ![Cinematic chasm](docs/screenshots/03-cinematic-chasm.jpg) | ![Cinematic valley](docs/screenshots/04-cinematic-valley.jpg) |

## Features

### Client

- **The game's own interface.** Title screen with panorama and splash text, Singleplayer world list,
  Create New World, Multiplayer, pause and game menus, inventory, options, resource packs, language
  selection, key binds, and accessibility screens, laid out from the game's own data and rules.
- **World generation from the seed.** A data-driven port of the Overworld, Nether, and End
  generators: noise terrain, biomes, aquifers, carvers, ore veins, surface rules, placed features,
  and structures such as villages, strongholds, Nether fortresses, and End cities. Much of the
  terrain is verified block-for-block against reference worlds; the remaining approximations are
  documented in [`docs/GAMEPLAY.md`](docs/GAMEPLAY.md).
- **Survival and creative play.** Player physics, sky and block lighting, block breaking and
  placing, crafting and the recipe book, containers and furnaces, enchanting, brewing, the anvil,
  villager trading, farming and animal breeding, status effects, weather, boats and minecarts,
  advancements, and statistics.
- **Mobs and dimensions.** Passive and hostile mobs with the game's models and loot, portals, the
  Nether, the End, the Ender Dragon, and per-dimension saves.
- **Multiplayer.** A server list with live status, MOTDs, favicons, and ping bars; joining servers
  speaking protocol 777 in online or offline mode; chat and commands; other players with skins and
  capes; entities, containers, and server-pushed resource packs.
- **Two renderers.** OpenGL 3.3, or 4.5 when the driver provides it, and an optional Vulkan 1.3
  renderer behind the same interface. Iris/OptiFine shader packs are supported on the OpenGL
  renderer as a preview. Distant terrain LODs, smooth lighting, biome tints, particles, and weather
  effects are included.
- **Native performance.** No JVM and no garbage collector. World generation and mesh building run on
  worker threads, chunk data and meshes are cached, buffers shrink when the render distance drops,
  and distant terrain is drawn as LODs instead of full chunks. Details and measurements are in
  [`docs/performance.md`](docs/performance.md).
- **Mods.** A sandboxed WebAssembly mod API is Falcon's native mod path. A small Java bytecode
  interpreter can inspect and run parts of Fabric/Quilt mods, without applying Mixins. The Mods
  screen lists installed jars, and the launcher searches and installs mods from Modrinth.
  Optimization mods are intentionally blocked because Falcon implements those systems itself.
- **Audio.** The game's `.ogg` sounds and music, decoded with stb_vorbis and mixed through
  miniaudio, with output-device selection.

### Launcher

- **Accounts are optional.** The account page offers Microsoft sign-in and an offline local player on
  the same screen. Microsoft sign-in opens its own window and handles the Xbox Live, XSTS, and
  Minecraft service chain; an offline player only needs a name. Tokens are stored with DPAPI on
  Windows and in a user-only file on Linux and macOS.
- **One-click installation.** Downloads the game's assets and Falcon's data tables, verifies
  hashes and signatures, keeps the bundled clients, installs under the user's data folder,
  and creates a Start menu entry on Windows.
- **Self-updates on Windows.** Checks GitHub Releases on startup, verifies the download, swaps
  itself in, and restarts. A missing network is not fatal.
- **Mods and shader packs.** Searches Modrinth, verifies downloads, and installs mods; installs,
  enables, and removes shader packs. It also opens the relevant folders.
- **No bundled browser.** The interface is React + TypeScript built into one HTML file and shown by
  the web view the operating system already provides: WebView2 on Windows, WebKitGTK on Linux, and
  WKWebView on macOS.
- **Offline play built in.** Choose a local player name and play singleplayer or offline-mode
  servers without a Microsoft account. See [Accounts](#accounts).
- **Logs and diagnostics.** Launcher and game logs are available in the UI, with self-test commands
  for sign-in, installation, mods, and updates.

## Architecture

```text
Falcon/
|-- CMakeLists.txt, CMakePresets.json
|-- src/                     C++20 client
|   |-- game/                screens, game sessions, gameplay systems
|   |-- world/ worldgen/     world state, generator, features, structures
|   |-- render/ vulkan/      OpenGL and Vulkan renderers, LOD, shaders
|   |-- shaderpacks/         Iris/OptiFine shader-pack loading
|   |-- ui/ text/ assets/ packs/ audio/
|   |-- net/                 protocol-777 client, server list, packets
|   |-- mods/ jvm/           WebAssembly mod API and Java bytecode bridge
|   `-- platform/ util/
|-- include/falcon/          public headers
|-- launcher/                native launcher (C++20)
|   `-- ui/                  React + TypeScript launcher UI
|-- tests/                   CTest suites
|-- tools/                   benchmarks, probes, data exporters
|-- docs/                    rendering, gameplay, UI, JVM, mods, release notes
`-- website/                 project website
```

Third-party libraries are fetched and pinned by CMake at configure time: GLFW 3.4,
nlohmann/json 3.11.3, stb, miniaudio 0.11.22, wasm3 0.9.0, and Vulkan-Headers 1.4.350.0 when the
Vulkan renderer is enabled. The launcher UI uses React 18, TypeScript 5, and Vite 5. On Linux and
macOS, OpenSSL supplies TLS and cryptography; Windows uses WinHTTP and the Windows crypto APIs.

## Requirements

### Runtime

| | |
| --- | --- |
| **Operating systems** | Windows 10/11 (x86-64); Linux (x86-64, glibc 2.35 or newer); macOS (Intel, or Apple silicon through Rosetta) |
| **Graphics** | OpenGL 3.1 or newer 3.3 recommended (4.5 where available). Vulkan 1.3 is optional. |
| **Launcher web view** | WebView2 on Windows (ships with Windows 11 and with Microsoft Edge on Windows 10); WebKitGTK 4.1 and GTK 3 on Linux; WKWebView on macOS |
| **Account** | Optional: a Microsoft account for your profile and online servers, or an offline local player |
| **Java** | Not required |
| **Network** | Sign-in and the first installation download files from Microsoft, Mojang, and GitHub |

The Windows launcher offers to install WebView2 if it is missing. On Debian and Ubuntu, the Linux
web view package is `libwebkit2gtk-4.1-0`.

### Build

| | |
| --- | --- |
| **CMake** | 3.20 or newer |
| **Generator** | Ninja |
| **Compiler** | MSVC 2022 with the Windows SDK on Windows; GCC 12+ or Clang on Linux; Clang/Xcode on macOS. C++20 is required. |
| **Node.js** | 20 or newer with npm (launcher UI only) |
| **Other** | Git; OpenSSL 1.1.1+ on Linux/macOS; GTK 3 and WebKitGTK 4.1 development packages on Linux; Xcode Command Line Tools and Homebrew `openssl@3` on macOS |

The first configure downloads the pinned dependencies, so it needs network access. Later configures
use the local copies.

## Installation

Prebuilt launcher packages are produced for tagged releases and published on the
[Releases](https://github.com/atomicff5271/Falcon/releases) page. Download the package
for your platform, verify it against the published checksum where one is provided, and run the
launcher. If no package exists for your platform, build from source below. The launcher embeds both
client builds and uses the platform web view instead of bundling a browser: WebView2 on Windows,
WebKitGTK 4.1 on Linux, and WKWebView on macOS.

On macOS, if Gatekeeper blocks the unsigned build, right-click the application and choose **Open**
the first time.

To build Falcon yourself, continue below.

## Build from source

### Windows

Run these from a **Developer PowerShell for Visual Studio** (or after `vcvars64.bat`), so that
`cl.exe`, `rc.exe`, and the Windows SDK are on `PATH`.

```powershell
git clone https://github.com/atomicff5271/Falcon.git
cd Falcon

# Client
cmake --preset release
cmake --build --preset release -j 4
# -> dist\Falcon.exe
```

Build the launcher (it builds the clients first and embeds them):

```powershell
cmake --preset release -DFALCON_BUILD_LAUNCHER=ON
cmake --build --preset launcher -j 4
# -> dist-launcher\FalconLauncher.exe
```

`FALCON_BUILD_LAUNCHER` defaults to `ON` on Windows and macOS and to `OFF` on Linux.

### Linux

Install the build dependencies (Debian/Ubuntu names):

```sh
sudo apt install g++-12 cmake ninja-build ccache xvfb pkg-config libssl-dev libgl1-mesa-dev \
    libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libxext-dev \
    libxkbcommon-dev libwayland-dev wayland-protocols extra-cmake-modules

export CC=gcc-12 CXX=g++-12
```

Build the client:

```sh
cmake --preset release -DFALCON_STATIC_OPENSSL=ON
cmake --build --preset release
# -> dist/Falcon
```

For the launcher, also install GTK 3 and WebKitGTK 4.1:

```sh
sudo apt install libgtk-3-dev libwebkit2gtk-4.1-dev
cmake --preset release -DFALCON_STATIC_OPENSSL=ON -DFALCON_BUILD_LAUNCHER=ON
cmake --build --preset launcher
# -> dist-launcher/FalconLauncher
```

`-DFALCON_STATIC_OPENSSL=ON` links OpenSSL into the executables, so the released binaries need only
the C library and the web-view packages.

### macOS

```sh
brew install openssl@3 ninja ccache
cmake --preset release -DCMAKE_PREFIX_PATH="$(brew --prefix openssl@3)" -DFALCON_BUILD_LAUNCHER=ON
cmake --build --preset release -j 4
cmake --build --preset launcher -j 4
# -> dist/Falcon and dist-launcher/FalconLauncher.app
```

The macOS build in CI is unsigned. A distributable release must be signed and notarised as a whole
bundle; see [`docs/RELEASE.md`](docs/RELEASE.md).

### Tests

The `check` preset builds and runs every test suite through CTest:

```sh
cmake --build --preset check -j 4
```

Tests that need the game's data skip themselves when it is not present. On a headless Linux machine,
run the GUI-dependent checks under Xvfb, as CI does:

```sh
xvfb-run -a cmake --build --preset check -j 4
```

### Accounts

The account page offers both kinds of account on the same screen:

- **Microsoft**. Opens Microsoft's own sign-in page. Your profile name, skin, capes, and online-mode
  servers work. The client started for this account checks with Mojang that the account owns
  Minecraft: Java Edition.
- **Offline**. Type a player name (3 to 16 letters, numbers, or underscores) and play as a local
  player. No Microsoft account and no ownership check are involved. The player ID is derived from the
  name, so worlds and inventories stay attached to it. Singleplayer and offline-mode servers work;
  online-mode servers need a Microsoft account.

The launcher remembers the last choice. **Sign out** returns to the account page, where either kind
can be chosen again. `--offline [name]`, `FALCON_OFFLINE=1`, and `FALCON_OFFLINE_NAME=<name>` skip
the page and start directly as that local player. Both clients are embedded in the launcher; the one
that matches the account is installed and started.

### Build options

| Option | Default | Purpose |
| --- | --- | --- |
| `FALCON_BUILD_LAUNCHER` | `ON` on Windows/macOS, `OFF` elsewhere | Add the `falcon_launcher` target |
| `FALCON_VULKAN` | `ON` except macOS | Build the Vulkan renderer |
| `FALCON_WASM_MODS` | `ON` | Build the WebAssembly mod support |
| `FALCON_BUILD_TESTS` | `ON` | Add the test targets used by the `check` preset |
| `FALCON_STATIC_OPENSSL` | `OFF` | Link OpenSSL statically on Linux |
| `FALCON_CONSOLE` | `OFF` | Keep a console window beside the game on Windows |
| `FALCON_WARNINGS_AS_ERRORS` | `OFF` | Turn compiler warnings into errors |

## Usage

### Launcher

1. Start `FalconLauncher`.
2. On the account page, sign in with Microsoft, or type a local player name and choose **Play
   offline**. With Microsoft, the password is entered on Microsoft's page, not in Falcon.
3. Press **Play**. On the first run the launcher downloads the game's files and Falcon's data
   tables, showing progress in the window.
4. The launcher starts `Falcon.exe` with the game directory and account information. The overview
   shows whether the game is running; the Mods, Shaders, and Logs tabs on the Home page, and the
   Settings page, remain available.

The launcher keeps its state in one folder per user:

| Platform | Folder |
| --- | --- |
| Windows | `%LOCALAPPDATA%\Falcon` |
| Linux | `$XDG_DATA_HOME/Falcon` (usually `~/.local/share/Falcon`) |
| macOS | `~/Library/Application Support/Falcon` |

Set `FALCON_LAUNCHER_HOME` to use a different folder.

### Running the client directly

After the launcher has installed the game, running `dist/Falcon.exe` (or `dist/Falcon`) is enough:
the client finds the launcher's assets automatically on Windows. To use another copy of the game's
files, pass an unpacked assets folder, one that contains `minecraft/`:

```sh
# Windows
Falcon --assets "C:\path\to\assets"
# Linux and macOS
Falcon --assets "/path/to/assets"
```

The search order is `--assets`, then `FALCON_ASSETS_DIR`, then the Falcon launcher's installed
assets, then (on Windows) the newest unpacked 26.4 assets tree found under `%APPDATA%`.

Use `--data <dir>` for Falcon's data tables when they are not next to the assets folder, and
`--game-dir <dir>` to use a separate `.minecraft` folder for options, worlds, and resource packs.
The launcher passes all of these automatically.

### Selected command-line options

Run `Falcon --help` for the complete client list and see [`launcher/README.md`](launcher/README.md)
for the launcher's development and self-test flags.

| Flag | Description |
| --- | --- |
| `--assets <dir>` | Unpacked game assets (the folder containing `minecraft/`) |
| `--data <dir>` | Falcon data tables and the game's `data/` folder |
| `--game-dir <dir>` | The `.minecraft` folder to use |
| `--play <folder>` | Open a world from `<game dir>/saves` immediately |
| `--connect <host[:port]>` | Join a server at startup (one that does not check accounts) |
| `--graphics-api <opengl-or-vulkan>` | Override the Graphics API setting for this run |
| `--capture <file.png>` | Render one frame to a PNG and exit |
| `--seed <n>` | Fix the random splash text |
| `--mem-report` | Print memory use after each loading step |
| `--help` | Show all client options |

Launcher flags include `--offline [name]` (start as a local player), `--mock [state]`,
`--screenshot <file.png>`, `--selftest-signin`, `--selftest-tables <dir>`, `--selftest-install <dir>`,
`--selftest-mods <dir>`, `--selftest-update <dir>`, `--verify-signature <file>`, and `--devtools`.

## Roadmap and known limitations

Falcon is under active development, and there is no fixed release schedule. The issue tracker and the
documents under [`docs/`](docs) are the source of truth. The main unfinished areas are:

- **Renderers:** a Metal backend for macOS, fuller Vulkan parity, and continued work on Iris/OptiFine
  shader-pack compatibility.
- **Content:** the remaining mobs, world-generation features and structures, redstone components,
  and some in-game screens and windows.
- **Multiplayer:** broader testing, especially against online-mode servers, plus the server features
  that are still missing.
- **Platforms:** native Apple silicon builds and signed/notarised macOS releases.
- **Launcher:** packaging, signing, and installation polish.

Known limitations:

- Minecraft Realms is not implemented; the Realms button is locked.
- LAN world discovery is not implemented.
- Shader packs are OpenGL-only and remain a preview. The Vulkan renderer runs its own built-in
  shaders and ignores a selected pack.
- Vulkan requires a Vulkan 1.3 device; OpenGL is used when Vulkan is unavailable.
- Arbitrary Java `.jar` mods are not run as Java mods. The JVM bridge reads Fabric/Quilt metadata
  and a subset of bytecode, and Mixins are read but not applied. The supported native mod format is
  WebAssembly.
- Some mobs, structures, features, and gameplay systems are still missing; the per-area documents
  list exactly what is and is not implemented.
- Online-mode multiplayer is implemented but has been tested less than offline mode.
- The macOS build is unsigned and currently Intel-only; Apple silicon runs it through Rosetta.

## Contributing

Contributions are welcome. Read [`CONTRIBUTING.md`](CONTRIBUTING.md) before starting, and open an
issue (or comment on an existing one) before a large change.

In short:

- Keep the `check` preset green and compiler warnings at zero.
- Windows and Linux both have to build; CI also builds and tests macOS.
- Do not add Minecraft assets, code, or extracted game data to the repository. Falcon reads those
  files from the player's own installation at run time.
- Do not remove the ownership check from the client built for Microsoft accounts, and keep the
  local-player client a separate build.
- For world-generation changes, use the reference-comparison tools under [`tools/terrain/`](tools/terrain/README.md)
  and include the numbers in the pull request.
- A shader change needs its Vulkan twin; see [`docs/RENDERING.md`](docs/RENDERING.md).

More detail:

- [`docs/RENDERING.md`](docs/RENDERING.md): renderers, shader packs, LODs, and graphics debugging.
- [`docs/GAMEPLAY.md`](docs/GAMEPLAY.md): world, mobs, dimensions, and survival systems.
- [`docs/UI.md`](docs/UI.md): the UI library and screen construction.
- [`docs/JVM.md`](docs/JVM.md) and [`docs/jvm-bridge.md`](docs/jvm-bridge.md): the Java bytecode bridge.
- [`docs/mods/`](docs/mods): the WebAssembly mod API and its sandbox.
- [`docs/LOGS.md`](docs/LOGS.md) and [`docs/RELEASE.md`](docs/RELEASE.md): logging and release builds.

## Credits

Falcon was created by **itarqos5**. The original repository is
[github.com/itarqos5/Falcon](https://github.com/itarqos5/Falcon), and the main credit for the project
belongs there. This repository is a modified copy of that work.

## License

Falcon is licensed under the [Apache License, Version 2.0](LICENSE). It contains no Minecraft assets
or game code. Minecraft is a trademark of Mojang AB / Microsoft; Falcon is not affiliated with them.
