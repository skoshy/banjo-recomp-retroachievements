# Banjo-Kazooie: Recompiled — RetroAchievements (Casual Mode)

An extensive RetroAchievements integration mod for [**Banjo: Recompiled**](https://github.com/BanjoRecomp/BanjoRecomp), targeting the official [**Banjo-Kazooie** achievement set (#10210)](https://retroachievements.org/game/10210) in **Casual Mode**.

> **Note:** This entire mod was created with AI assistance.

---

## RetroAchievements Policy Compliance

This mod strictly follows the RetroAchievements policy for recompilations and decompilations:

1. **Casual Mode Only**: `rc_client_set_hardcore_enabled(client, 0)` is hardcoded across initialization, login, game load, and runtime option updates. In addition, the native HTTP adapter inspects outgoing API requests and blocks any request attempting to pass `h=1`. Hardcore unlocks can never be submitted.
2. **Official Set As-Is**: Loads the official RetroAchievements set for *Banjo-Kazooie* (Game ID `10210`) using the USA Rev 0 hash (`b29599651a13f681c9923d69354bf4a3`), matching Banjo: Recompiled's required USA 1.0 ROM.
3. **Clear, Identifiable `User-Agent`**: Every network request sends an identifiable User-Agent header in the format:
   ```
   BanjoRecompRA/0.1.0 (<OS> <Version>) rcheevos/<version>
   ```
   For example: `BanjoRecompRA/0.1.0 (Windows 11) rcheevos/12.5.0`, `BanjoRecompRA/0.1.0 (macOS 15.3) rcheevos/12.5.0`, or `BanjoRecompRA/0.1.0 (Linux) rcheevos/12.5.0`.

---

## Features

- **Real-Time Achievement Evaluation**: Powered by official [`rcheevos`](https://github.com/RetroAchievements/rcheevos) (`v12.5.0`), reading Banjo: Recompiled's N64 RDRAM directly in lockstep with game frames.
- **Toast Notification System**: Queued achievement unlock popups, game load summary banner, completion banners, and disconnect/reconnect notices with smooth fade animations, configurable corner placement, and configurable duration.
- **Official Achievement Badges**: Asynchronous badge downloader and disk cache (`<mod_folder>/retroachievements/badges/`) using `stb_image`, resizing and uploading 64×64 RGBA32 icons to RecompUI.
- **Offline Casual Mode & Paced Sync**: Once you sign in online at least once, the official achievement set, your unlock progress, and achievement badges are cached per-user in `<mod_folder>/retroachievements/offline/`. Playing offline queues Casual Mode unlocks (`h=0`) into a SHA-256 hash-chained local ledger (`pending_ledger.json`) and automatically syncs them serially (paced at 1 request per 1.5s, deduplicating against server state) when you reconnect or click **Reconnect & Sync**.
- **Challenge & Progress Indicators**: Live badge strip for active timed/no-hit challenge achievements plus a real-time progress tracker bar for measured achievements.
- **Live Rich Presence**: Optional on-screen Rich Presence HUD bar and live status display inside the overlay.
- **Interactive In-Game Overlay**:
  - Automatically opens on startup when you are not signed in (configurable via **Startup Login Prompt**), or toggle anytime with **D-Up** (`I` key on keyboard by default).
  - **Built-in Notification Tester**: Click **Test Notifications** on either the Sign-In or Account & Session screen to preview the unlock toast, progress bar, challenge icon, and Banjo-Kazooie unlock sound immediately.
  - **Sign-In Form**: Enter your RetroAchievements username and password once. Passwords are never saved to disk—only the session token is stored in `<mod_folder>/retroachievements/ra_session.json` (`0600` permissions on POSIX) for automatic sign-in on future launches.
  - **Achievements Browser**: Overall completion progress bar, 6-mode filter (`All`, `Locked`, `Unlocked`, `Active`, `Missable`, `Progression`), paginated cards with unlocked/locked badges, rarity percentages, type tags, and live measured progress.
  - **Account & Session Panel**: View active User-Agent, connection state, Game ID (`10210`), ROM hash, reload the achievement set, or sign out (clears saved token).
- **Authentic Banjo-Kazooie Audio**: Plays in-game sound cues (`Jiggy Fanfare`, `Note Chime`, `Jinjo Chime`, or `Silent`) on unlocks.

---

## Installation

Because this mod combines a `.nrm` code mod with a native external library (`rcheevos` + HTTPS networking), **both** files must sit side-by-side inside Banjo: Recompiled's `mods/` directory:

1. Download the release archive (or build from source below).
2. Open Banjo: Recompiled's `mods/` folder.
3. Copy **both** of the following files directly into `mods/`:
   - `bk_retroachievements.nrm`
   - Your platform's native library:
     - **Windows**: `bk_retroachievements_extlib.dll`
     - **macOS**: `bk_retroachievements_extlib.dylib`
     - **Linux**: `bk_retroachievements_extlib.so`
4. Launch Banjo: Recompiled, enable **RetroAchievements (Casual Mode)** in the Mods menu, and start the game—the sign-in overlay opens automatically if you aren't signed in yet (or press **D-Up** / **`I`** anytime).

> **Important**: `N64ModernRuntime` loads the native library from the same directory as `bk_retroachievements.nrm` without a `lib` prefix (`bk_retroachievements_extlib.*`). Do not rename the files or place them in subfolders.

---

## Configuration Options

All options can be customized live in Banjo: Recompiled's **Mod Config** menu:

| Option | Default | Description |
| :--- | :--- | :--- |
| **Auto Sign-In** | `Enabled` | Automatically sign in on boot using the saved session token. |
| **Startup Login Prompt** | `Open Overlay` | Prompt to sign in at boot (`Open Overlay`, `Banner Only`, `Disabled`). |
| **Overlay Hotkey** | `D-Up (I key)` | Shortcut to toggle the overlay (`D-Up (I key)`, `L + D-Up (E+I)`, `L + Z (E+Q)`, `L + R + D-Up (E+R+I)`). |
| **Toast Position** | `Top-Right` | Screen corner for popups (`Top-Right`, `Top-Left`, `Bottom-Right`, `Bottom-Left`). |
| **Toast Duration (s)** | `4.5` | Popup visibility duration (`2.0` to `10.0` seconds). |
| **Show Game Load Banner** | `Enabled` | Show summary banner when Banjo-Kazooie (#10210) loads. |
| **Challenge Indicators** | `Enabled` | Show active challenge badges in the bottom-right corner. |
| **Progress Indicators** | `Enabled` | Show measured progress bar when incremental achievements update. |
| **Rich Presence HUD** | `Disabled` | Show live Rich Presence on screen (`Disabled`, `Top-Left`, `Bottom-Left`). |
| **Unlock Sound** | `Jiggy Fanfare` | Sound cue on unlock (`Jiggy Fanfare`, `Note Chime`, `Jinjo Chime`, `Silent`). |
| **Encore Mode** | `Disabled` | Re-evaluate already-unlocked achievements locally each session. |
| **Show Unofficial** | `Disabled` | Include unofficial achievements in evaluation and the browser. |
| **Offline Mode & Sync** | `Enabled` | Cache set #10210 locally for offline Casual Mode play and paced sync on reconnect. |
| **Verbose Logging** | `Disabled` | Enable detailed `rcheevos` diagnostic logs on stderr. |

---

## Building from Source

### Prerequisites

- **CMake** (>= 3.20) & **C++20 compiler** (Clang / GCC / MSVC)
- **MIPS Clang + LLD** (LLVM 18+ with MIPS target; on macOS `brew install llvm` provides `clang` and `ld.lld` since Apple Clang does not include the MIPS backend)
- **`RecompModTool`** from [N64Recomp](https://github.com/N64Recomp/N64Recomp)
- **Linux/macOS**: `libcurl` development headers (`libcurl4-openssl-dev` on Ubuntu/Debian; included in macOS SDK)

### Build & Test

```bash
git clone --recursive https://github.com/skoshy/banjo-recomp-retroachievements.git
cd banjo-recomp-retroachievements

# Build native extlib, run unit/integration tests, build mod.elf, and package .nrm (if RecompModTool is available)
./scripts/build.sh
```

> **Note on `bk-decomp` submodule:** Clicking `bk-decomp` in GitHub's web UI returns a 404 because GitHub does not resolve non-GitHub submodule links in its file browser—`bk-decomp` is hosted on [GitLab](https://gitlab.com/banjo.decomp/banjo-kazooie). Cloning with `git clone --recursive` and CI builds fetch it normally.

Or run steps individually:

```bash
# 1. Build native external library and run verification suite
cmake -S extlib -B extlib/build -DCMAKE_BUILD_TYPE=Release
cmake --build extlib/build -j
ctest --test-dir extlib/build --output-on-failure

# 2. Build MIPS mod ELF & package .nrm
make
RecompModTool mod.toml build
```

---

## Architecture

- [`include/ra_ipc.h`](include/ra_ipc.h) — Shared 4-byte-aligned C ABI structs shared between MIPS32 and 64-bit host code.
- [`extlib/`](extlib/) — Cross-platform native C++20 library (`rcheevos` runtime, WinHTTP / libcurl async HTTP pool, token-only session store, `stb_image` badge cache, MIPS RDRAM/ABI marshaling).
- [`src/`](src/) — MIPS mod hooks (`baMotor_80250C08`, `recomp_on_init`), RecompUI HUD & interactive overlay, controller hotkeys, and Banjo-Kazooie audio cues.
- [`extlib/tests/test_main.cpp`](extlib/tests/test_main.cpp) — Automated verification suite testing dynamic library symbol resolution, MIPS byte-swapping, Casual Mode enforcement, User-Agent compliance, and full end-to-end achievement/badge flows against a local mock RA server.

---

## Credits

- [**Banjo: Recompiled**](https://github.com/BanjoRecomp/BanjoRecomp) & [**N64: Recompiled**](https://github.com/N64Recomp/N64Recomp)
- [**Banjo-Kazooie Decompilation**](https://gitlab.com/banjo.decomp/banjo-kazooie)
- [**RetroAchievements / rcheevos**](https://github.com/RetroAchievements/rcheevos)
- [**stb_image**](https://github.com/nothings/stb)

---

## License

This project is licensed under the **GNU General Public License v3.0 (GPL-3.0)** — see [`LICENSE`](LICENSE) for the full license text.

Third-party dependency licenses and copyright notices are documented in [`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md).
