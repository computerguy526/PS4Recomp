# PS4Recomp

A macOS Apple Silicon ahead-of-time (AOT) static recompiler that translates PlayStation 4 (x86-64 ELF) binaries into native ARM64 executables and standalone `.app` bundles. No JIT, virtual machines, or MoltenVK required.

|                                                                   |                                                                          |
| :---------------------------------------------------------------: | :----------------------------------------------------------------------: |
|               ![Blood 1](images/blood_test_01.jpg)                |                   ![Blood 2](images/blood_test_02.jpg)                   |
|         ![Last Of Us Remastered](images/last_test_01.jpg)         |                  ![Yakuza 2](images/yakuza_test_02.jpg)                  |
| ![Drake’s Fortune — seaplane cabin](images/uncharted_test_01.jpg) | ![Drake’s Fortune — island shore and boat](images/uncharted_test_02.jpg) |
| ![Marvel's Spider-Man, web swinging over the city](images/spiderman_test_01.jpg) | ![Marvel's Spider-Man, Times Square](images/spiderman_test_02.jpg) |

---

## Highlights

- **Native ARM64 Assembly AOT**: Direct AMD64 to ARM64 assembly translation with parallel Clang assembly and x86 Total Store Order (`-tso`) acquire/release memory semantics.
- **Metal 3 / 4 Graphics Backend**: GCN bytecode to MSL translation via `gcn-recompiler` and SPIRV-Cross, direct Metal render/compute pipelines, frame pacing, and zero-copy UMA physical direct memory aliasing.
- **Orbis Kernel & Subsystems**: Multi-module TLS, fiber-aware pthread synchronization primitives, event queues (`libkernel` equeues), asynchronous I/O, and virtual filesystem virtualization (`/app0`).
- **Media & Hardware Integration**: 48 kHz multi-channel host audio mixer (`libSceAudioOut`), ATRAC9 audio decoding (`libSceAjm`), VideoToolbox hardware H.264 and HEVC cutscene decoding (`libSceVideodec`, `libSceVideodec2`, `libSceVdecsw`), and native GameController support (`libScePad`).
- **macOS Bundle Packaging**: Automatic generation of self-contained macOS `.app` bundles with resource staging and ad-hoc code-signing.

---

## Compatibility Status

> PS4Recomp operates **exclusively on decrypted and extracted game folders** (`eboot.bin` and assets). For dumping/extracting PKG files on macOS using **[ps4-pkg-tools](https://github.com/xXJSONDeruloXx/ps4-pkg-tools)**

| Title | Title ID | Engine / Type | Status | Notes |
| --- | --- | --- | --- | --- |
| **Yakuza 0** | `CUSA05070` | Kiwami Engine | **Playable** | Starts, settings works, cutscenes and gameplay works in first mission |
| **Driveclub** | `CUSA00093` | Evolution Engine | **Playable** | Cutscenes and gameplay works |
| **Gravity Rush Remastered** | `CUSA01113` | SIE Japan Studio | **Playable** | Boots, menus, cutscenes, gravity shift via DualSense gyro |
| **Uncharted: The Nathan Drake Collection** | `CUSA02343` | Naughty Dog Engine | **Playable** | Tested in _Drake’s Fortune_ only: intro, cutscenes, gunplay, HUD and 2D overlays at 1080p; the other collection entries are untested. |
| **The Order: 1886** | `CUSA00785` | RAD Engine 4.0 | **Playable** | Menus, sound and the first level. Other levels untested |
| **The Last of Us Remastered** | `CUSA00557` | Naughty Dog Engine | **In-Game** | Boots, renders 3D graphics and audio |
| **The Last Guardian** | `CUSA03627` | Ico Japan Studio | **In-Game** | Boots, renders 3D graphics |
| **Catherine: Full Body** | `CUSA14836` | Atlus Engine | **In-Game** | Starts. Has a graphic artifacts |
| **Bloodborne: Game of the Year Edition** | `CUSA03173` | FromSoftware Engine | **In-Game** | Starts, settings, cutscenes and character editor works. The gameplay starts. Has a graphic artifacts |
| **Hollow Knight: Silksong** | `CUSA39420` | Unity 6 | **In-Game** | 60 FPS on base M1 |
| **Hogwarts Legacy** | `CUSA12824` | Unreal Engine 4 | **In-Game** | Starts. Has a graphic artifacts |
| **Wipeout Omega Collection** | `CUSA07671` | Clever Beans / EPOS | **In-Game** | Menus, sound and the first race. Other tracks untested |
| **inFamous First Light** | `CUSA00575` | in-house 3D engine | **In-Game** | Menus, sound and the first level. Other levels untested |
| **inFamous Second Son** | `CUSA00004` | in-house 3D engine | **In-Game** | Menus, sound and the first level. Other levels untested |
| **Killzone: Shadow Fall** | `CUSA00190` | Decima Engine | **In-Game** | Menus, sound and the first level. Other levels untested |
| **Shadow of the Colossus** | `CUSA08034` | in-house | **In-Game** | US 1.00. Plays at the game's 30 fps mode on an M4 Pro, see [Fork additions](#fork-additions-cusa08034-bring-up). Other versions untested |
| **Marvel's Spider-Man** | `CUSA02299` | Insomniac Engine | **Playable** | Base 1.00 + update 1.18. Locked 30 fps (the console's rate), MetalFX to 4K, tessellation on Metal. Light/dark band on the ground fixed (NaN fog coordinates). See [Second title](#second-title-cusa02299) |
---

## Quick Start

### Prerequisites

- **macOS**: Apple Silicon (M1 / M2 / M3 / M4)
- **Go**: 1.27.1+
- **Xcode Command Line Tools**: `xcode-select --install`
- **Build Tools & Libraries**:
  ```bash
  brew install cmake ninja freetype ffmpeg
  ```

### Build from Source

```bash
# 1. Clone repository with submodules
git clone --recursive https://github.com/wie-project/PS4Recomp.git
# (this fork, with the additions described under "Fork additions" below:
#  git clone --recursive https://github.com/computerguy526/PS4Recomp.git)
cd PS4Recomp

# 2. Build standalone ps4-recomp binary
./scripts/build.sh
```

`scripts/build.sh` automatically checks submodules, builds required C/C++ static libraries (`gcn-recompiler`, `spirv-cross`, `libatrac9`), embeds runtime assets, and produces a single self-contained executable at `bin/ps4-recomp`.

Debug symbols: `./scripts/build.sh --debug` (or `PS4RECOMP_DEBUG=1`) keeps the symbols of `bin/ps4-recomp` and builds `gcn-recompiler` with debug info. A recompiled game gets debug symbols from `ps4-recomp -g`: the runtime and the generated code are compiled with `-g`, local symbols stay in the binary, and `<App>.app.dSYM` is written next to the bundle for lldb, Instruments and crash reports.

---

## Usage

### Analyze an Executable or Game Folder

Inspect CFG, control flow, instruction compatibility, and referenced PRX modules:

```bash
./bin/ps4-recomp analyze path/to/game
# or directly on eboot.bin:
./bin/ps4-recomp analyze path/to/game/eboot.bin
```

### Recompile & Build Game

PS4Recomp automatically finds `eboot.bin` and game assets in the provided game directory:

```bash
# Basic compilation to native ARM64 macOS .app bundle:
./bin/ps4-recomp build path/to/game -o path/to/build

# Fully standalone macOS .app bundle (bundles all game assets and dylibs for distribution):
./bin/ps4-recomp build path/to/game -o path/to/build --standalone

# Compile and immediately run the game:
./bin/ps4-recomp build path/to/game -o path/to/build -run
```

Once built, launch the game by double-clicking `<GameName>.app` in Finder, or run from terminal:

```bash
./build/ps4_app
```

In this fork, start a title that has a profile with `scripts/play.sh <TITLE_ID> <build-dir>` instead (see "Fork additions"):
it applies the title's settings and prepares its shaders on the first start.

### Settings

The first launch of a game asks for its language, PS4 Pro mode, MetalFX upscaling, the FPS counter and controller vibration. The window is in your macOS language and offers the languages the game's data names (its trophy packs; every PS4 language when they are missing). Open it again with **⌘,** in the game, or by holding **Option** at launch. Upscaling, the FPS counter and vibration change at once; language and PS4 Pro mode need a restart, which the window offers.

### App parameters

`libSceAppContent` reads `USER_DEFINED_PARAM_1` through `USER_DEFINED_PARAM_4` from the game's `sce_sys/param.sfo`. If a dump has incorrect or missing metadata, launch the recompiled executable with `PS4_APPPARAM_USER1` set to the expected integer. `PS4_APPPARAM_USER2` through `PS4_APPPARAM_USER4` override the corresponding fields.

### Key CLI Options

| Flag                    | Description                                                                   | Default       |
| ----------------------- | ----------------------------------------------------------------------------- | ------------- |
| `-o`, `-out <dir>`      | Output directory for generated code, runtime, and `.app` bundle               | `"build"`     |
| `-e`, `-elf <file/dir>` | Path to input PS4 ELF binary or extracted game directory                      | Positional    |
| `-c`, `-compile`        | Compile emitted assembly to native ARM64 binary with Clang                    | `true`        |
| `-j`, `-jobs <num>`     | Number of parallel Clang assembler workers                                    | `NumCPU`      |
| `-O`, `-opt <level>`    | Clang optimization level (`0`, `1`, `2`, `3`, `s`, `z`)                       | `"2"`         |
| `-r`, `-run`            | Run the compiled binary after successful compilation                          | `false`       |
| `--standalone`          | Create a self-contained macOS `.app` bundle with bundled dylibs and resources | `false`       |
| `--tso`                 | x86 Total Store Order memory model (acquire/release semantics)                | `true`        |
| `--app-dir <dir>`       | Host directory mapping to `/app0` for game assets                             | Auto-detected |
| `--asan`                | Compile runtime with AddressSanitizer and LeakSanitizer                       | `false`       |
| `-g`, `--debug`         | Debug symbols: clang `-g`, local symbols kept, `<App>.app.dSYM` written       | `false`       |
| `--patches <xml>`       | shadPS4-format patch XML applied to the executable before analysis            | —             |
| `--patch <name>`        | Name (`Metadata Name`) of a patch set in `--patches` to apply; repeatable     | —             |

### Game Patches

`build` can apply game patches written in the shadPS4 patch XML format. The selected patch sets are written into the executable's ELF image before anything reads it, so patched code is discovered and lifted like any other code and patched data lands in `guest_image.bin`. Nothing is patched at run time.

```bash
./bin/ps4-recomp build path/to/CUSAxxxxx -o path/to/build \
    --patches path/to/CUSAxxxxx.xml \
    --patch "Skip Intro" --patch "60 FPS"
```

- Only the sets named with `--patch` are applied, in that order; the XML `isEnabled` attribute is ignored.
- The build fails unless the file's `<TitleID>` contains the game's `TITLE_ID`, each set exists exactly once for the game's `APP_VER` (both from `sce_sys/param.sfo`), and its `AppElf` names the binary being built.
- Addresses follow shadPS4: a line at `Address` writes guest address (`p_vaddr`) `Address - 0x400000`. Every line must fall inside the file-backed part of a loadable segment (not `.bss`, not unmapped space), must not overlap another line or a relocation target, and must use a supported type: `bytes` (hex string), `byte`, `bytes16`, `bytes32`, `bytes64` (integer, `0x` hex or decimal, little-endian), `float32`, `float64` (little-endian) or `utf8` (NUL-terminated). Pattern-scan types (`mask`, `mask_jump32`) and `utf16` are rejected.
- The applied writes (patch address, guest address, file offset, old and new bytes) are recorded in `patch_report.txt` in the output directory, and with `--json` the `done` event lists the applied set names.

---

## Controls & Input Mapping

PS4Recomp provides native game controller support via Apple's GameController framework (DualShock 4, DualSense, Xbox Wireless, and Nintendo Switch controllers are detected automatically over Bluetooth or USB). A DualShock 4 or DualSense touch pad reports its click and up to two finger positions, like the PS4 pad (1920x943, each new finger gets a new id).

Rumble (`scePadSetVibration`) works on every controller whose GameController profile has haptics (DualShock 4, DualSense, Xbox Wireless): the large and small motor drive the left and right grip. It is off by default: turn it on with **Controller vibration** in the settings window (**⌘,**), which saves the choice for that game, or with `PS4_VIBRATION=1`.

When playing without a physical controller, built-in keyboard emulation is active whenever the game window is focused:

### Keyboard to DualShock 4 Mapping

The layout is made for a laptop keyboard: the left hand rests on `WASD`, the right hand on the arrow keys. Every input has exactly one key, and none needs `Fn`, a numeric keypad or a key combination. Controls on the left side of the pad sit under the left hand, controls on the right side under the right hand.

| PS4 Controller Input       | Key                        | Where / Why                                             |
| -------------------------- | -------------------------- | ------------------------------------------------------- |
| **Left Stick**             | `W` `A` `S` `D`            | Movement                                                |
| **Right Stick**            | `↑` `←` `↓` `→`            | Camera, right hand                                      |
| **Cross (✕)**              | `Space`                    | Left thumb; jump / confirm                              |
| **Square (◻)**             | `F`                        | Face buttons form a diamond like the pad's:             |
| **Triangle (△)**           | `T`                        | `T` on top, `F` left, `G` right,                        |
| **Circle (◯)**             | `G`                        | `Space` at the bottom                                   |
| **L1** / **R1**            | `Q` / `E`                  | The keys left and right of `W`                          |
| **L2** / **R2**            | `Left Shift` / `Right Shift` | The Shift key on the trigger's side (full pull)       |
| **L3** / **R3**            | `Left Option` / `Right Option` | Thumbs, as on the pad                               |
| **D-Pad ← ↑ ↓ →**          | `1` `2` `3` `4`            | Same order as a MacBook's arrow row                     |
| **Options**                | `Escape`                   | Pause menu                                              |
| **Touch Pad Click**        | `Tab`                      | Finger on the left half                                 |
| **Touch Pad Click (right)**| `` ` `` (Backtick)         | Finger on the right half                                |
| **Motion: Tilt Sideways**  | `H`                        | Hold the pad rolled 90° right                           |
| **Motion: Shake**          | `N`                        | SixAxis shake (1g at 6 Hz) while held                   |
| **Quit Application**       | `Cmd + Q`                  | Cleanly terminate runtime                               |

By default a controller drives the game only while its window is the active app. `PS4_PAD_BACKGROUND=1` reads it whatever app is in front (on in the `CUSA02299` profile: a game started from a launcher can open without the focus); `PS4_PAD_BACKGROUND=0` turns that off again. `PS4_PAD_LOG=1` logs every change of the buttons the game reads, with the time since the start, on the same clock as the long-frame (`hitch:`) lines.

Keys held when the game window loses the focus (for example on `Cmd + Tab`) are released. A connected controller and the keyboard work at the same time. Keys reach the game at the next tick of the window's event timer (every 8 ms, which macOS may delay by up to 2 ms); `PS4_KEY_PUMP_STRICT=1` (off by default) ticks every 2 ms on time (`PS4_KEY_PUMP_MS=1..8` sets the period), about 3 ms less key latency for +0.6 % of a core.

### Mouse, Microphone and Network

- **Mouse (`libSceMouse`)**: off by default, as in shadPS4 (`use_mice_as_mice`). Run with `PS4_MOUSE=1` to use the host mouse as a PS4 mouse: once the game initializes the library, the cursor is hidden and captured in the game window, and motion, the five buttons and the wheel reach the game. Without it, games see a disconnected mouse.
- **Microphone (`libSceAudioIn`)**: input ports capture the default macOS input device (macOS asks for microphone permission on first use). Run with `PS4_AUDIO_IN=none` to disable capture; ports then deliver silence and report no device.
- **Camera (`libSceCamera`)**: no camera by default, as in shadPS4 (`camera_id` -1): `sceCameraIsAttached` reports none and hardware calls answer `NOT_CONNECTED`. Run with `PS4_CAMERA=<index>` to use a macOS video capture device (0 is the first, built-in cameras before external ones) as the PlayStation Camera; frames are captured with AVFoundation at 1280x800 and delivered as YUV422, RAW16 or RAW8 per the game's config (macOS asks for camera permission on first use).
- **Network state (`libSceNetCtl`)**: disconnected by default, as in shadPS4 (`isConnectedToNetwork`): games see no connection and `sceNetCtlGetInfo` answers `NOT_CONNECTED`. Run with `PS4_NETWORK=1` to report the host connected: the state is IP-obtained and the address, netmask, gateway and hardware address are those of the host interface that routes to the Internet. There is no signaling server, so the NAT information has no STUN result either way.
- **P2P sockets (`libSceNet`)**: `SOCK_DGRAM_P2P` and `SOCK_STREAM_P2P` sockets share one UDP socket, as in shadPS4: datagrams with virtual ports, TCP over UDP, and the keys, AES-CFB encryption and HMAC-SHA1 signatures NP installs. It starts with the first P2P socket on UDP port `PS4_P2P_PORT` (shadPS4's `p2p_port`: default 3658, the PS4's; 0 for any free port), or one of the next 16 ports when that one is taken.
- **HTTP (`libSceHttp`, `libSceHttp2`)**: as in shadPS4, requests go out only with `PS4_NETWORK=1` (through the system libcurl); disconnected, every request fails as a name resolution failure. `PS4_HTTPS_DISABLED=1` turns off server certificate verification (shadPS4's forced-HTTPS-disabled setting). Host overrides send chosen endpoints elsewhere, e.g. to a private server: a JSON object such as `{"api.example.com": "http://localhost:8080", "*": "http://localhost:8080"}` (keys `scheme://host:port`, `host:port`, `host` or `*`) in `host_overrides/<TITLE_ID>.json` for one game or `host_overrides.json` for all, under `~/Library/Application Support/PS4Recomp` (`$PS4RECOMP_DATA_DIR`), or at the path in `PS4_HTTP_HOST_OVERRIDES_JSON`. `PS4_HTTP_LOG=1` logs the library's calls.
- **USB storage (`libSceUsbStorage`)**: one virtual USB drive, as in shadPS4: the folder `~/Library/Application Support/PS4Recomp/mnt/usb0` (`$PS4RECOMP_DATA_DIR/mnt/usb0`) is created at startup and mounted at `/mnt/usb0`; games see the drive while that folder exists and list or map its files there.

### Licenses

`libSceNpEntitlementAccess` reads the SKU flag and add-on content entitlement keys from license files copied from a console, as shadPS4 does: place `<service id>.idx` with its `<service id>.rif` container (or a single `<service id>.rif`) in `~/Library/Application Support/PS4Recomp/licenses` (`$PS4RECOMP_DATA_DIR/licenses` when that variable is set). A game application (`CATEGORY` `gd`) needs no license for its SKU flag.

`libSceAppContent` also lists the license-only add-ons (content type `0x1C00`) of these license files, for the game's own service and for each service its `param.sfo` links through `SERVICE_ID_ADDCONT_ADD_1`..`7`.

### Add-on content

`libSceAppContent` finds add-ons (DLC) as shadPS4 does, per service: unpacked add-on folders, each with its `sce_sys/param.sfo` (`CATEGORY` `ac`), go in `addcont/<title id>` next to the game directory, for example `addcont/CUSA01234/<add-on>` beside `CUSA01234/`. The game's own add-ons may also be placed in `<game directory>/addcont`. A linked service's add-ons go under its own title id (the `CUSAXXXXX` part of `SERVICE_ID_ADDCONT_ADD_<n>`). The entitlement key of an add-on comes from its `sce_sys/license.info` (or `sce_sys/license.dat`). `.zar` add-on archives are not read.

### User

The runtime logs in one user, the initial user on player 1, as shadPS4 does with one controller. Its name is the macOS account name, and libSceUserService reports its login once when the game starts.

### shadNet (online)

As in shadPS4, the user can sign in to a shadNet server (shadPS4's replacement for PSN). Put the account in `~/Library/Application Support/PS4Recomp/shadnet.json` (`$PS4RECOMP_DATA_DIR/shadnet.json`, or the file `PS4_SHADNET_CONFIG` names):

```json
{
  "enabled": true,
  "server": "shadnet.example.org:31313",
  "npid": "MyOnlineId",
  "password": "...",
  "token": "",
  "appear_offline": false,
  "np_country": "us",
  "np_language": "en",
  "np_age": 13,
  "np_date_of_birth": "2000-01-01"
}
```

The NP handler probes the server, signs the user in when the game first uses `libSceNpManager` and keeps the session (reconnecting after a dropped connection). `libSceNpManager` then reports the user signed in, with the account's NP id and account id, PS Plus granted, and the profile values above (shadPS4's defaults when missing). Without the file, with `"enabled": false`, or when the server is unreachable or speaks another protocol version, everything behaves as shadPS4 without a shadNet sign-in: the player is signed out, and `sceNpCheckCallback` reports the signed-out state to the NP state callbacks once the game has read the login event. The signed-in user's server requests go to the shadNet session: `libSceNpAuth` authorization codes (the ID token is shadPS4's fixed placeholder), `libSceNpUtility` online id lookups, the `libSceNpScore` rankings, scores, board info and game data, and the `libSceNpTus` title user storage (variables and data blobs per slot, by NP id, account id or virtual user, for one user, several users or the friend list) and `libSceNpTss` title small storage. Score, TUS and TSS requests carry the title's NP communication id from `sce_sys/npbind.dat` (selected by the title context's service label, as shadPS4 guesses it); a title without one gets `SCE_NP_COMMUNITY_ERROR_INVALID_ARGUMENT`. A request still waiting for its reply when the session ends completes with `SCE_NP_ERROR_SIGNED_OUT`. The client and its protobuf tables follow shadPS4's `src/shadnet` (`go run ./cmd/shadnet-protogen` regenerates `pkg/runtime/modules/shadnet/shadnet_pb.{h,c}` from `tools/shadps4/src/shadnet/shadnet.proto`). shadPS4's on-screen shadNet notifications (friend requests, a full matchmaking service) are written to the log.

### Store dialog

`libSceNpCommerce` opens a native window in place of the PlayStation Store, as shadPS4 does: it shows what the game asked for (store category, product, code redemption, checkout, downloads or Plus) and offers the mode's action ("Simulate purchase", "Redeem code", "Join Plus") or Close. The action only reports a purchase to the game; nothing is bought or downloaded. The store icon a game requests is drawn over the bottom of the game window.

### Invitation and profile dialogs

`libSceInvitationDialog` and `libSceNpProfileDialog` open native windows like shadPS4's. They do not use the shadNet session yet, so these windows show what shadPS4 shows without a shadNet sign-in. The invitation dialog has no friends to pick and no pending invitations, and its Send delivers nothing. The profile dialog shows the target player with "This player's profile could not be loaded." and a Close button.

### HLE limitations

The font glyph generation, deletion and outline shims are unsupported; they report an error or return a null outline. The NP Web API request-header shim reports that it is not implemented. `sceKernelMunlock` unlocks host pages, but the existing `sceKernelMlock` shim does not yet lock them.

---

## Project Structure

```text
├── cmd/
│   ├── ps4-recomp/              # Main CLI entry point
│   └── lifter-difftest-asm/     # AMD64 vs ARM64 differential test harness
└── pkg/
    ├── analyzer/                # Reachable CFG & instruction coverage analyzer
    ├── disasm/                  # Instruction decoder & jump-table recovery
    ├── elfloader/               # ELF64/PRX parser & multi-module TLS linker
    ├── lifter/                  # AMD64 to ARM64 assembly lifter (TSO, SIMD, FPU)
    ├── emitter/                 # Assembly partitioner, bridge trampolines & NID shims
    └── runtime/                 # Host runtime & Orbis/POSIX kernel ABI
        ├── core/                # Guest context & Mach-O crash handlers
        ├── kernel/              # Direct memory, sync pools, threading, VFS
        └── modules/             # HLE modules (VideoOut, AudioOut, GnmDriver, Pad, etc.)
```

---

## Fork additions (CUSA08034 bring-up)

This fork adds the work done to bring up one title (`CUSA08034`, US 1.00) on top of upstream. All of it is split into
reviewable pull requests as well; the fork has it all in one place so that you can build and try it.

### What is added

- **GNM driver**: Metal 4 as default where the GPU supports it, a shader library store and pipeline archive that are filled
  before play and by every session, a record of shaders and pipelines by what the game says they are, compute hazard barriers,
  a CPU path for a title's replicate-fill compute kernel, fast clears by CP DMA, less CPU work per draw, a notice in the window
  corner while shaders compile. Most of it is behind `PS4_GNM_*` switches that are off unless a profile turns them on.
- **Translator fixes** (documented in `docs/gcn-recompiler-custom-patches.md`): a lane outside EXEC keeps its bit of a saved mask
  (this one changes every title's translation), lanes a small workgroup leaves out, scalar loads through computed pointers, tables
  of textures whose index nothing bounds (these three are off unless switched on).
- **Video out**: frame pacing by the display or by the title's own step counter, the title's 60 fps and 900p modes (off), window
  placement (`PS4_WINDOW_SCREEN`, `PS4_WINDOW_PERCENT`), frame rate in the window title (`PS4_TITLE_FPS=1`).
- **Audio**: VAG and HE-VAG waveforms, delay and submixer effects, reverb racks (`PS4_NGS2_REVERB=1`).
- **Pad**: Switch Pro buttons by position, hot-plug, stick calibration; the pad is read without window focus.
- **Quit**: a save that is being written is finished first; SIGTERM quits like the close button.
- Pad, window placement, audio, quit, the three switched translator fixes and pacing are in upstream now (pull requests
  #129 to #134); the fork merges upstream to keep them the same.
- **Title profiles**: `profiles/<TITLE_ID>.env` holds the settings that make a title play well, `scripts/play.sh` starts a built
  game with them. Your own environment variables win over the file.

### What you need

- A Mac with Apple silicon and Metal 4. We tested only on an M4 Pro with 24 GB under macOS 27.
- Memory: the game peaked at about 7.2 GB on the first start and 6.7 to 7.4 GB while playing (measured on that Mac). 16 GB
  should be fine. On 8 GB, try the experimental 8 GB mode below (not tested on a real 8 GB Mac).
- The build tools of the Quick Start above.
- Your own extracted game folder for `CUSA08034` (`eboot.bin` and assets, US 1.00); see "Getting your game folder" below.

### Getting your game folder

This project starts from a folder, not from a game package, and it has no tool for game packages.
Make the folder from your own copy of the game; the note at the top of this README links a third-party tool for
extracting packages on macOS. Use it at your own responsibility and only on games you own.

What the folder must look like (names as on the disc or package, case as is):

```
CUSA08034/
├── eboot.bin          the game program (plain ELF or fake-signed SELF; not encrypted)
├── sce_sys/
│   └── param.sfo      title ID and version
└── ...                the game's data files, left as they came out of the package
```

Quick self-check before building:

```bash
strings path/to/CUSA08034/sce_sys/param.sfo | grep -E 'CUSA08034|^0[0-9]\.[0-9]+$'
```

Among its lines you should see `CUSA08034` and `01.00`. Tested version: CUSA08034 (US), version 01.00, no update installed. Other
regions and versions are not tested; their profile settings and shader rules may not fit. If `ps4-recomp build` stops
with an error reading `eboot.bin` or its SELF, the file is most likely still encrypted; extract the folder again.

### Build and run

```bash
git clone --recursive https://github.com/computerguy526/PS4Recomp.git
cd PS4Recomp
./scripts/build.sh
./bin/ps4-recomp build path/to/CUSA08034 -o build
./scripts/play.sh CUSA08034 build
```

Build times depend on what your Mac has built before. On an M4 Pro, `./scripts/build.sh` takes under a minute when the Go and
clang caches are warm and up to about 25 minutes on a clean machine; `ps4-recomp build` of the game took about 1.5 minutes warm
and about 20 minutes cold at background priority. `scripts/build.sh` uses every CPU core. `./scripts/play.sh CUSA08034 build --dry-run`
prints the settings and starts nothing.

The first launch opens a settings window (language and other options) and waits for it. For a start without anyone at the
keyboard, set the language beforehand: `PS4_LANG=en ./scripts/play.sh CUSA08034 build` (or `PS4_NO_DIALOGS=1` for no windows
at all). The build records the absolute path of the game folder; if you move the folder, set `PS4_APP_DIR=<new path>` for
`scripts/play.sh`. Close the window (or press Cmd+Q) to quit, so that the
game finishes its save and the caches are written.

**The first start prepares shaders from your own game files; it takes about 15 minutes on an M4 MacBook Pro; later starts are fast.**
This is on by default. `scripts/play.sh` runs `bin/gnm-extract` (built by `scripts/build.sh`) once: it reads the shader files in
your game folder (the game's own compressed archives, decoded by the game's own decompression code in the translated program; no
decryption, and no game data is shipped or leaves your machine), then the game compiles what it found before it draws, behind a
"PREPARING SHADERS ... ONE TIME ONLY" card in the window's corner. Measured on an M4 Pro: reading 2 min, then 30,520 shaders and
pipelines (12,861 shaders, 17,659 pipelines), about 12 minutes; the card and the terminal count them down against that one total.
It does not find everything: a few shaders and pipelines it could not predict still compile while you play (about 180 over the
first 20 minutes, about 80 on the next start in a new area), so short hitches are possible; each one compiles only once.
`PS4_NO_FIRST_RUN_EXTRACT=1 ./scripts/play.sh CUSA08034 build` skips it.

What you see in the terminal during the first start:
- `extract <done> <total> ...` lines while `gnm-extract` reads the game files (about 2 minutes).
- One line `[gcn C] spirv_emit_context.cpp:...: Assertion Failed!` near the end of the reading: one program the translator
  cannot handle. It is skipped, and the reading goes on and ends normally.
- `[gnm-prepare] before play: 30520 shaders and pipelines to make ready ...`, then about every 10 seconds
  `[gnm-prepare] N of 30520 shaders and pipelines ready (P %)` for about 12 minutes; the progress card in the game window's
  corner shows the same count. This is not a hang.
- `[gnm-gate] ... verdict=FAIL` at the end of a session: our internal check for shader compiles during play, which is strict
  (any compile counts). It is not an error of the game.

Disk: about 2 GB for the shader caches in `~/Library/Caches/PS4Recomp/<TITLE_ID>`, about 1.3 GB for the game build folder and
about 200 MB for the tool.

### 30 or 60 fps

The game has its own 60 fps mode (made for the PS4 Pro). `scripts/play.sh` picks it by itself: the profile sets
`PS4_GAME_FPS=auto`, which means 60 fps on a Mac with 32 or more GPU cores (Max and Ultra chips) and the game's 30 fps mode
on every other Mac. It prints one line saying which and why. `PS4_GAME_FPS=30` or `PS4_GAME_FPS=60` in your shell forces one,
`PS4_GAME_FPS_AUTO_MIN_CORES=<n>` moves the limit. The game's physics follow the frames really reached, so a heavy scene below
60 fps runs at normal speed, only less smoothly; if that looks uneven, force 30.

### Numbers (one machine, one version)

Measured on an M4 Pro laptop (24 GB, macOS 27), 1080p, the game's own 30 fps mode, with the shader caches already built:

| Run | Result |
|---|---|
| 20 s of the camera turning in the first area | 29.6 fps, minimal shader compiles while playing |
| a jump to one of the later areas, 80 s | 30.0 fps, GPU 18 ms a frame, minimal shader compiles while playing |
| footprint (memory the process really uses), those two runs | 7.8 GB and 6.7 GB at the end |

Heavy scenes are slower. With an earlier build of this work, scenes of about 5,400 draws and dispatches a frame ran at 31 fps
and scenes of about 10,600 at 16.6 fps. Longer sessions use more memory than these short runs; plan for up to about 13 GB.
These are single runs, not averages.

### Known faults

- The first run of a new area stutters until its shaders are built; the first-start preparation covers most of the game but not all of it.
- A little more pop-in than on a console is possible in places not visited before.
- Settings for other versions of the game will need other values: the pacing setting holds the address of one version's step counter.
- Other titles are not changed by the profile, but `Metal 4 default` and the lane-mask translator fix apply to every title.
- Tests that need a GPU (`tests/gnm_metal_test`, `tests/gnmdriver/gpu`) are run by hand, not by `go test`.

### 8 GB mode (experimental)

`PS4_8GB=1 ./scripts/play.sh <TITLE_ID> build` adds `profiles/8gb/<TITLE_ID>.env` (`CUSA08034` and `CUSA02299`) to the
title profile: a smaller GPU budget and texture cache, slightly softer large textures, evicted textures kept as purgeable
memory, MetalFX output at the game's resolution instead of 4K; for `CUSA08034` the game's smaller render set made at
1280x720, a 30 fps cap and the memory words of mac-1.1.4; for `CUSA02299` the compute tessellator once the mesh tessellator
runs out of memory, a 1280x720 dynamic-resolution floor and (mac-1.1.5) faster compute kernels on M1/M2; for both titles
a faster permutation lookup. Off by default; on a Mac with 8 GB or less `scripts/play.sh` prints a hint. Measured on a 24 GB Mac with
a memory-limited simulator (mac-1.1.3) and on an 8 GB M2 (mac-1.1.4, mac-1.1.5); see CHANGELOG.md for the numbers.

### Second title: CUSA02299

The fork also plays `CUSA02299` (base 1.00 with update 1.18). What it needed (tessellation on Metal, compressed
reflection arrays, GPU timer labels, cache fixes) is described in
[docs/open-world-title-lessons.md](docs/open-world-title-lessons.md); `profiles/CUSA02299.env` holds its settings.

**Game versions.** Each title is tested with one version, recorded in `profiles/<TITLE_ID>.tested`: `CUSA02299` base 1.00
+ update 1.18 (`APP_VER` 01.18), `CUSA08034` 1.00 without update. Other versions may crash (typically "Unresolved
indirect jump/call"). `build-game.sh` and `play.sh` read `APP_VER` from `sce_sys/param.sfo` and warn about another one;
they do not block. Include the game line of the crash log in a report.

You need your own extracted base game folder and your own extracted update folder (see "Getting your game folder";
the same rules apply). `scripts/build-game.sh` lays the update over the base (APFS clones, no extra disk) and
translates the result:

```bash
./scripts/build.sh
./scripts/build-game.sh path/to/CUSA02299-base path/to/CUSA02299-update sm
./scripts/play.sh CUSA02299 sm/build
```

- Frame rate: the game is locked to 30 fps, as on the console (`PS4_FLIP_RATE_MIN=1`). Do not unlock it.
- Picture: the game's 1920x1080 output is upscaled by MetalFX to 3840x2160 (`PS4_UPSCALE_DEFAULT=metalfx`,
  `PS4_UPSCALE_FACTOR=2`); the settings window can turn it off.
- Shaders: the first start prepares the shaders and pipelines of `shaderlists/CUSA02299.guest.list` (what play met on
  the test machines; hashes, pipeline state and descriptors, no game code) from your own game files before the game
  draws. Measured on an M4 Pro from an empty home: reading the game files 3 s, preparing 92 s (2,014 shaders,
  63 tessellation sets, 25 mesh functions, 3,627 pipelines), then 0 shader compiles while playing. A place the list does
  not cover still compiles once while you play; every later start prepares what earlier sessions recorded.
- Fixed: a camera-locked light/dark line on roads while moving. A fog pass samples its volume at a coordinate that is
  NaN near the camera; the console reads the first slice there and Metal the last one. The profile turns on
  `PS4_GNM_NAN_COORDS=1`, which reads a NaN sample coordinate as 0 as the console does.

Measured on an M4 Pro MacBook Pro (24 GB, AC power), a 330 s scripted route through the city after
the shaders were prepared: frame time p95 33.3 ms, p99 41.7 ms, 1.2 % of frames later than 33.3 ms, GPU time
13.2 ms per frame of the 33.3 ms budget, peak memory 9.5 GB. MetalFX to 3840x2160 costs about 0.8 ms of GPU per
frame and kept the 30 fps lock in an in-run on/off A/B (0.6 % late frames on, 0.8 % off).

### Benchmarks (release mac-1.1.0)

One M4 Pro MacBook Pro (24 GB, AC power, macOS 27), shaders prepared, scripted routes, single runs per arm. Changes per
release are in [CHANGELOG.md](CHANGELOG.md).

| Title | Route | Frame time p95 / p99 | Frames later than 33.3 ms | GPU per frame | Peak memory | Shaders compiled while playing |
|---|---|---|---|---|---|---|
| `CUSA02299` | 330 s through the city, 30 fps lock, MetalFX to 4K | 33.3 / 41.7 ms | 1.2 % | 13.2 ms | 9.5 GB | 0 |
| `CUSA08034` | 175 s, same route as the previous release | 39.6 / 43.8 ms | 9.7 % (previous release 7.5-7.7 %) | see "Numbers" above | see "Numbers" above | 0 |

`CUSA08034` against the previous fork release on the same route (A-B-A): within run-to-run noise; p99 and the worst
frame were better (43.8 vs 43.8-47.9 ms, 167 vs 200-250 ms). A fresh clone built with the README steps only prepared
both titles before the first frame and compiled no shader while playing.

## Contributing Guidelines

- **English only**: All code comments, documentation, and commit messages must be written in English.
- **Strict verification**: All modifications must pass `go test -count=1 ./...` and `go vet ./...` cleanly with zero regressions. No artificial stubs returning 0 where honest implementation is required.
- **Clean code & low allocations**: Profile with Go analysis tools to ensure minimal allocations and memory safety.

---

## Credits & Acknowledgements

Special thanks to the open-source PlayStation emulation and research communities:

- **[shadPS4](https://github.com/shadps4-emu/shadPS4)** — HLE module architecture and system behavior documentation.
- **[OpenOrbis](https://github.com/OpenOrbis)** — Open-source PS4 toolchain and reverse engineering.
- **[ps4libdoc](https://github.com/idc/ps4libdoc)** — Symbol dictionaries and NID-to-name mappings.
- Forks of the project, which help to develop it further

---

## Legal Notice

PS4Recomp is an independent educational and research project into ahead-of-time binary translation. It does not distribute, bundle, or contain any copyrighted PlayStation 4 system libraries, firmware files, or proprietary encryption keys. "PlayStation", "PlayStation 4", "PS4", and "Orbis OS" are registered trademarks of Sony Interactive Entertainment Inc. All commercial game titles and assets belong to their respective owners.

---

## License

[GPL-2.0](LICENSE)
