<div align="center">
  <img src="docs/assets/banners/allieways-esm-banner-slim.jpg" alt="AllieWays - Engine Save Manager" width="100%" />
</div>

# AllieWays - Engine Save Manager

[![AllieWays](https://img.shields.io/badge/AllieWays-Modding%20Studio-7C5CFF)](https://github.com/AllieWays)
[![Release](https://img.shields.io/github/v/release/AllieWays/Fallout4-EngineSaveManager)](https://github.com/AllieWays/Fallout4-EngineSaveManager/releases)

Native F4SE rotating save manager for **Fallout 4** (`1.11.240.0` AE) — **no ESP, no Papyrus scripts, works in Survival Mode**, with live in-game control via **DearModdingUI** and a zero-offset runtime compatibility bridge for **Faster Saves** (`FastSavingFallout.dll`) + **Faster Papyrus** (`OpenPapyrusF4.dll`).

> **Positioning:** EngineSaveManager does *not* replace Fallout 4's binary save writer (`BGSSaveLoadManager::SaveGame`). Raw save-write speed comes from Faster Saves / Faster Papyrus — EngineSaveManager delivers **safe scheduling, full in-game trigger control, runtime vanilla autosave suppression, and verified Faster Saves + Faster Papyrus coexistence**.

## Key Numbers

- **0** ESP/ESL plugin slots
- **0** Papyrus scripts or VM overhead
- **0** disk INI edits (runtime RAM suppression)
- **10** configurable event/timer triggers (`combatEnd`, `workshopExit`, `questComplete`, `questStage`, `locationDiscovered`, `locationCleared`, `sleepStop`, `waitStop`, `loadScreen`, `periodic`) + bindable manual hotkey
- **1–50** character-linked rotating save slots
- **2.0s** post-menu settle window + **≤45ms** smooth-frame gate for automatic saves (**5.0s** fallback cap; **0.35s** manual post-menu settle)
- **100%** live telemetry in DMUI (next slot, last save duration in ms, cooldown/periodic timers, pending save state, and `SaveCoordinator` bridge state)

## Why It's Safer Than Vanilla & Scripted Autosavers

- **Main-thread safe-point hook**: Hooks `Main::OnIdle → BGSSaveLoadManager::UpdateQueuedTasks` (`0x00C33E6E`) instead of dispatching via `F4SE::TaskInterface::AddTask` on `BSJobThread` workers, avoiding AB-BA deadlocks during save execution.
- **Character-linked rotation**: Builds filenames via `BGSSaveLoadManager::BuildSaveGameFileName` (`0x00BFCB20`) so rotating saves appear under **Load → Select Character** and only prune older slots belonging to the same character.
- **Runtime `SaveCoordinator` bridge**: Detects when both `FastSavingFallout.dll` and `OpenPapyrusF4.dll` are loaded and re-chains `IVMSaveLoadInterface::SaveGame` (`vt2[1]`) at `kPostLoad` so both synchronous and async background-thread VM saves invoke `OpenPapyrusF4::Hook_SaveGame` cleanly around vanilla `VirtualMachine::SaveGame` — preventing dropped Papyrus timers and Save #2+ deadlocks.
- **Orphan cleanup**: Removes 0-byte `.fos.tmp` remnants after load or failed save attempts.

## Recommended INI Tweaks

EngineSaveManager suppresses vanilla autosaves and exit saves (`bSaveGameOnQuitToMainMenu=0`) in RAM at runtime without touching your disk INIs. For belt-and-suspenders coverage (e.g. before F4SE finishes initializing or on quit-to-desktop edge cases), you can also add under `[General]` in `Fallout4Custom.ini`:

```ini
[General]
bSaveGameOnQuitToMainMenu=0
```

## Building

Requires [xmake](https://xmake.io/) (`3.0+`), MSVC x64, and `glaze` (fetched automatically via xmake-repo).

By default, [xmake.lua](xmake.lua) resolves sibling checkouts (`../TimeScaleGuard/lib/commonlibf4rd` and `../DearModdingUI-API/include`). Override via environment variables for standalone or CI builds:

```powershell
$env:COMMONLIBF4RD_DIR = "path/to/commonlibf4rd-xmake"
$env:DMUI_API_DIR      = "path/to/DearModdingUI-API/include"
xmake f -m release -a x64 -y
xmake build -y
```

## Requirements

- Fallout 4 (`1.11.240.0` AE)
- F4SE
- DearModdingUI (for the in-game settings page, telemetry row, and hotkey binding)
- Optional: `FastSavingFallout.dll` (Faster Saves) and/or `OpenPapyrusF4.dll` (Faster Papyrus)

## Recommended Mods
- **DearModdingUI** — Required for the live in-game settings page, telemetry readout, and hotkey binding.
- **Faster Saves (`FastSavingFallout.dll`)** & **Faster Papyrus (`OpenPapyrusF4.dll`)** — Optional; `SaveCoordinator` automatically bridges both for fast, deadlock-free saves.

## Credits & Inspiration
- **[AbbieDoobie / commonlibf4rd-xmake](https://github.com/AbbieDoobie/commonlibf4rd-xmake)** & **CommonLibF4RD** — F4SE plugin foundation.
- **[Dear-Modding-FO4 / DearModdingUI-API](https://github.com/Dear-Modding-FO4/DearModdingUI-API)** — Clean in-game settings and live telemetry UI.
- **[glaze](https://github.com/stephenberry/glaze)** — Fast header-only JSON/config serialization.

## AI Usage Disclosure
Directed, tested, and verified in-game by Allison Payne (**AllieWays**) with AI coding assistance and AI-generated brand/media assets. All code is open-source under MIT and built directly from public source via GitHub Actions.

## License

[MIT](LICENSE) — © 2026 Allison Payne (AllieWays)
