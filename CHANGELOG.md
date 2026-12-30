# Changelog

All notable changes to **AllieWays - Engine Save Manager** will be documented in this file, grouped by **release asset** for direct copy-paste into Nexus Mods file changelogs.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

---

## [1.2.0] - 2026-12-29

### `AllieWays-Fallout4-EngineSaveManager-F4SE-v1.2.0.zip`
- **Initial public AllieWays release** (`AllieWays_EngineSaveManager.dll`).
- Native F4SE rotating save manager for Fallout 4 (`1.11.240.0` AE) — **0 ESP/ESL slots, 0 Papyrus scripts, Survival Mode compatible**.
- Main-thread safe-point hook (`Main::OnIdle → BGSSaveLoadManager::UpdateQueuedTasks`, `0x00C33E6E`) to avoid `BSJobThread` AB-BA deadlocks.
- Character-linked rotating save filenames (`1–50` slots) via `BGSSaveLoadManager::BuildSaveGameFileName` (`0x00BFCB20`).
- **10 configurable event/timer triggers** (`combatEnd`, `workshopExit`, `questComplete`, `questStage`, `locationDiscovered`, `locationCleared`, `sleepStop`, `waitStop`, `loadScreen`, `periodic`) + bindable manual hotkey.
- **Runtime vanilla autosave & exit-save suppression** (`bSaveGameOnQuitToMainMenu=0`) in RAM without modifying disk INIs.
- **Zero-offset `SaveCoordinator` runtime bridge** ensuring clean coexistence between `FastSavingFallout.dll` (Faster Saves) and `OpenPapyrusF4.dll` (Faster Papyrus) for both sync and async VM saves.
- **Live DearModdingUI settings page & telemetry** (next slot, last save ms, cooldown/periodic timers, pending save state, and `SaveCoordinator` bridge state).
- Automatic cleanup of 0-byte `.fos.tmp` orphan files after load or failed save attempts.
