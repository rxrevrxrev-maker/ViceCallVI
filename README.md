# ViceCallVI

Standalone native `.dll` smartphone mod for **GTA VI Xbox Series `1.0.2.1` (PC via VODKA)** that lets you open a Vice City neon-styled phone overlay (`F11`), call adult club and bar dancers from Leonida / Vice City venues, switch their dance styles live, call them closer, or dismiss them.

**[Русская инструкция (README.ru.md)](README.ru.md)**

## Features
- **Smartphone Overlay (`F11` / `Esc`) & Quick Call (`F12`):** external transparent `D3D11 + Dear ImGui` window — zero hooks on `dxgi.dll` or `d3d12.dll`. Press **`F12`** anywhere (beach, outdoors, street) to summon a dancer right in front of you without opening the phone.
- **Spawns Right In Front of You:** defaults to `spawn_in_front=1`, `spawn_distance=4.0 m` so dancers appear clearly right where you are looking on beaches or in open nature.
- **7 Groups & 21 Contacts (Resort, Swimwear, Activewear & Clubs):** vanilla GTA VI swimwear/beach/yoga/activewear models (*Resort / VIP*) plus *Delights Cabaret*, *Jack of Hearts*, *NINE1NINE*, *Lounge Jagua Club*, *Voodoo Tiki*, and *Effluvia* (runtime validated via `IS_MODEL_VALID` + `IS_MODEL_A_PED` with fallbacks).
- **25 Real GTA VI Dance Scenarios + Auto-Mix:** includes energetic party, festival, rave, cocktail, samba, street bounce, twerk, techno, hip-hop, Latin, rock, and flirty dances with optional automatic dance rotation every `16 s`.
- **Up to 3 Active Dancers:** semicircle spacing in front of the player, live dance switching, "Come closer", "Dismiss one", and "Dismiss all" (`DELETE_ENTITY` + `SET_MODEL_AS_NO_LONGER_NEEDED`).
- **Coexistence-Safe Hook:** installs a 15-byte epilogue hook on the unique script runner epilogue at `RVA 0x3DE20BF` (preserving all arguments and `RAX`) — no overlap with `GodAmmoVI` (`0x3DE2550`), `FlyTeleportVI` (`0x3DE7D6E`), or `BurnoutDriftVI` (`0x5190540`). HUD pill renders at top-right `y=104`.
- **Static CRT (`/MT`):** no external Visual C++ Redistributable required.
- **Russian & English UI:** defaults to Russian, switchable live in the `Opts` tab and persisted in `ViceCallVI.ini`.

## Installation
1. Download `ViceCallVI.dll` from the **[Releases](../../releases/latest)** page.
2. Copy `ViceCallVI.dll` into your VODKA mods folder:
   ```text
   %LOCALAPPDATA%\VODKA\mods\ViceCallVI.dll
   ```
3. Launch GTA VI `1.0.2.1` via VODKA.
4. Press **`F11`** in-game to open or close the phone (**`Esc`** closes it).

## Controls & Tabs
| Action | Control |
|---|---|
| Open / close phone | `F11` |
| Quick-call dancer right in front of you | `F12` |
| Close phone | `Esc` |
| Browse clubs & call dancers | **Clubs** tab (`Call` / `Call Random Dancer`) |
| Switch dance style live | **Dance** tab |
| Manage active dancers | **Live(n)** tab (`Next Dance`, `Come`, `Dismiss`) |
| Language, limits, distances, diagnostics | **Opts** tab |

## Configuration (`ViceCallVI.ini`)
Created automatically next to `ViceCallVI.dll` on first launch:
- `language` (`0` = Russian, `1` = English)
- `toggle_vk` (default `0x7A` = `F11`)
- `quick_call_vk` (default `0x7B` = `F12`)
- `dismiss_all_vk` (default `0` = unbound)
- `max_dancers` (`1..3`, default `3`)
- `spawn_distance` (`2..25` m, default `4.0`)
- `dance_stop_dist` (`1.2..5.0` m, default `2.2`)
- `approach_speed` (`0.8..2.5`, default `1.8`)
- `spawn_in_front` (`1` / `0`, default `1`)
- `auto_mix_dance` (`1` / `0`, default `1`)
- `mix_interval_s` (`6..60` s, default `16.0`)
- `show_hud_pill` (`1` / `0`, default `1`)
- `only_when_focused` (`1` / `0`, default `1`)

## Current Limitations & Status
- **Walk-up arrival only (v1.0.4):** dancers spawn right in front of the camera (or behind if `spawn_in_front=0`), walk to you (`TASK_GO_TO_ENTITY`), turn to face you (`TASK_TURN_PED_TO_FACE_ENTITY`), and start dancing (`TASK_START_SCENARIO_AT_POSITION`). Car arrival will be considered once `CREATE_VEHICLE` is verified in `1.0.2.1`.
- **Offline verification completed:** clean Release `/MT` build compiles cleanly, `call_state_tests` passes, `dumpbin /dependents` shows Windows system DLLs only, `RVA 0x3DE20BF` is unique (fixing the v1.0.2 ABI stack mismatch and the `RVA 0x3DE1F10` arg5/arg6 forwarding bug), and all `19/19` native stubs + `EntityToGuid` / `GuidToEntity` helper chains were verified against `game_scarlett_master.exe` (`1.0.2.1`).
- **Diagnostics:** if a dancer fails to spawn or hangs on `Spawning...` during live testing, check `%LOCALAPPDATA%\VODKA\mods\ViceCallVI.log` — it logs hotkey presses, script ticks, player readiness, model validity, `CREATE_PED` raw handle bytes, and resolved `EntityGuid` pairs.

## Build from Source
Requires Windows x64, Visual Studio 2022 Build Tools (MSVC C++20), CMake 3.20+, and Ninja:
```powershell
git clone https://github.com/rxrevrxrev-maker/ViceCallVI.git
cd ViceCallVI
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build --output-on-failure -V
```
Output DLL: `build\ViceCallVI.dll`.

## Disclaimer & License
- Single-player offline hobby mod for adult consenting in-game club dancer scenarios only. No copyrighted game binaries or assets are included in this repository.
- Source code is licensed under the [MIT License](LICENSE). Third-party **Dear ImGui v1.91.9b** (`third_party/imgui/`) is distributed under its own MIT license (`third_party/imgui/LICENSE.txt`).
