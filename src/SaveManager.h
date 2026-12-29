#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <variant>

#ifndef WIN32_LEAN_AND_MEAN
#	define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include <ShlObj.h>
#include <Windows.h>

#include "Config.h"
#include "SaveCoordinator.h"
#include "SaveEvents.h"

namespace ESM
{
	enum class TriggerKind
	{
		kCombatEnd,
		kWorkshopExit,
		kQuestComplete,
		kQuestStage,
		kLocationDiscovered,
		kLocationCleared,
		kSleepStop,
		kWaitStop,
		kLoadScreen,
		kPeriodic,
		kManualHotkey,
		kManualUIButton
	};

	[[nodiscard]] constexpr std::string_view TriggerDisplayName(TriggerKind a_kind) noexcept
	{
		switch (a_kind) {
		case TriggerKind::kCombatEnd:
			return "Combat End";
		case TriggerKind::kWorkshopExit:
			return "Workshop Exit";
		case TriggerKind::kQuestComplete:
			return "Quest Completed";
		case TriggerKind::kQuestStage:
			return "Quest Stage";
		case TriggerKind::kLocationDiscovered:
			return "Location Discovered";
		case TriggerKind::kLocationCleared:
			return "Location Cleared";
		case TriggerKind::kSleepStop:
			return "Sleep Finished";
		case TriggerKind::kWaitStop:
			return "Wait Finished";
		case TriggerKind::kLoadScreen:
			return "Load Screen Exit";
		case TriggerKind::kPeriodic:
			return "Periodic Timer";
		case TriggerKind::kManualHotkey:
			return "Manual Hotkey";
		case TriggerKind::kManualUIButton:
			return "Manual UI Button";
		}
		return "Unknown";
	}

	struct SaveRequest
	{
		TriggerKind kind{ TriggerKind::kManualHotkey };
		bool        ignoreCooldown{ false };
		bool        noResetCooldown{ false };
		bool        allowPauseMenu{ false };
		std::string detail{};
	};

	struct RuntimeStatus
	{
		bool         inGameplay{ false };
		bool         inCombat{ false };
		bool         hasPendingSave{ false };
		std::string  pendingReason{};
		std::int64_t nextSlot{ 1 };
		std::string  nextSlotName{};
		std::string  lastSavedSlot{};
		std::string  lastTrigger{};
		std::uint64_t totalSaves{ 0 };
		double       cooldownRemainingSec{ 0.0 };
		double       periodicRemainingSec{ 0.0 };
		double       lastSaveDurationMs{ 0.0 };
		std::size_t  suppressedIniCount{ 0 };
		std::string  bridgeSummary{};
	};

	class SaveManager final :
		public RE::BSTEventSink<ESM::Events::TESCombatEvent>,
		public RE::BSTEventSink<ESM::Events::TESLocationClearedEvent>,
		public RE::BSTEventSink<ESM::Events::TESSleepStopEvent>,
		public RE::BSTEventSink<ESM::Events::TESWaitStopEvent>,
		public RE::BSTEventSink<ESM::Events::TESQuestStageEvent>,
		public RE::BSTEventSink<ESM::Events::BGSLocationDiscoveryEvent>,
		public RE::BSTEventSink<RE::Workshop::WorkshopModeEvent>,
		public RE::BSTEventSink<RE::MenuOpenCloseEvent>
	{
	public:
		static SaveManager& GetSingleton()
		{
			static SaveManager instance;
			return instance;
		}

		void InstallMainThreadHook()
		{
			if (_mainThreadHookAttempted.exchange(true)) {
				return;
			}

			// Hook Main::OnIdle's unique call to BGSSaveLoadManager::UpdateQueuedTasks (Fallout4.exe 1.11.240.0):
			//   0x00C33E6E: E8 CD AE FC FF -> call 0x00BFED40 (BGSSaveLoadManager::UpdateQueuedTasks)
			// Unlike F4SE::TaskInterface::AddTask (which executes on BSJobThread workers in FO4 and can AB-BA
			// deadlock BGSSaveLoadManager::SaveGame against Main::OnIdle's job/render barriers), this hook runs
			// strictly on the real Main Thread at the exact vanilla save/load safe point.
			REL::Relocation<std::uintptr_t> callSite{ REL::Offset(0x00C33E6E) };
			REL::Relocation<std::uintptr_t> expectedTarget{ REL::Offset(0x00BFED40) };

			const auto siteAddr = callSite.address();
			const auto* bytes = reinterpret_cast<const std::uint8_t*>(siteAddr);
			if (bytes[0] != 0xE8) {
				REX::WARN("EngineSaveManager: expected E8 CALL at 0x{:X} (found 0x{:02X}); main-thread save hook skipped"sv,
					siteAddr, bytes[0]);
				return;
			}

			std::int32_t rel32 = 0;
			std::memcpy(&rel32, bytes + 1, sizeof(rel32));
			const std::uintptr_t decodedTarget = siteAddr + 5 + static_cast<std::ptrdiff_t>(rel32);
			if (decodedTarget != expectedTarget.address()) {
				REX::WARN("EngineSaveManager: CALL at 0x{:X} targets 0x{:X} (expected 0x{:X}); main-thread save hook skipped"sv,
					siteAddr, decodedTarget, expectedTarget.address());
				return;
			}

			F4SE::AllocTrampoline(64);
			_origUpdateQueuedTasks = F4SE::GetTrampoline().write_call<5>(siteAddr, &Hook_UpdateQueuedTasks);
			_mainThreadHookInstalled.store(true, std::memory_order_release);
			REX::INFO("EngineSaveManager: hooked Main::OnIdle -> BGSSaveLoadManager::UpdateQueuedTasks @ 0x{:X} (target=0x{:X})"sv,
				siteAddr, decodedTarget);
		}

		void InstallSinks()
		{
			if (_sinksInstalled.exchange(true)) {
				return;
			}

			if (auto* src = ESM::Events::GetCombatEventSource(); src) {
				src->RegisterSink(static_cast<RE::BSTEventSink<ESM::Events::TESCombatEvent>*>(this));
			}
			if (auto* src = ESM::Events::GetLocationClearedEventSource(); src) {
				src->RegisterSink(static_cast<RE::BSTEventSink<ESM::Events::TESLocationClearedEvent>*>(this));
			}
			if (auto* src = ESM::Events::GetSleepStopEventSource(); src) {
				src->RegisterSink(static_cast<RE::BSTEventSink<ESM::Events::TESSleepStopEvent>*>(this));
			}
			if (auto* src = ESM::Events::GetWaitStopEventSource(); src) {
				src->RegisterSink(static_cast<RE::BSTEventSink<ESM::Events::TESWaitStopEvent>*>(this));
			}
			if (auto* src = ESM::Events::GetQuestStageEventSource(); src) {
				src->RegisterSink(static_cast<RE::BSTEventSink<ESM::Events::TESQuestStageEvent>*>(this));
			}
			if (auto* src = ESM::Events::GetLocationDiscoveryEventSource(); src) {
				src->RegisterSink(static_cast<RE::BSTEventSink<ESM::Events::BGSLocationDiscoveryEvent>*>(this));
			}
			if (auto* src = ESM::Events::GetWorkshopModeEventSource(); src) {
				src->RegisterSink(static_cast<RE::BSTEventSink<RE::Workshop::WorkshopModeEvent>*>(this));
			}
			if (auto* ui = RE::UI::GetSingleton(); ui) {
				ui->RegisterSink(static_cast<RE::BSTEventSink<RE::MenuOpenCloseEvent>*>(this));
			}

			REX::INFO("EngineSaveManager: event sinks registered"sv);
		}

		void OnPreLoadOrNewGame(bool a_isNewGame)
		{
			std::scoped_lock lock(_mutex);
			_inGameplaySession = a_isNewGame;
			_suppressNextLoadScreen = true;
			_loadingStartedInGame = false;
			_lastLoadTimestamp = std::chrono::steady_clock::now();
			_pendingSave.reset();
			_periodicElapsedSec = 0.0;
			_activeUnpausedSec = 0.0;
			_lastTickTimestamp.reset();
			_completedQuestIDs.clear();
			_lastQuestStages.clear();
			_clearedLocationIDs.clear();
		}

		void OnPostLoadGame()
		{
			std::size_t seededCompletedQuests = 0;
			std::size_t seededClearedLocations = 0;
			{
				std::scoped_lock lock(_mutex);
				_inGameplaySession = true;
				_lastLoadTimestamp = std::chrono::steady_clock::now();
				_pendingSave.reset();
				_periodicElapsedSec = 0.0;
				_activeUnpausedSec = 0.0;
				_lastTickTimestamp = _lastLoadTimestamp;
				_completedQuestIDs.clear();
				_lastQuestStages.clear();
				_clearedLocationIDs.clear();

				if (auto* dh = RE::TESDataHandler::GetSingleton(); dh) {
					for (const auto* quest : dh->GetFormArray<RE::TESQuest>()) {
						if (!quest) {
							continue;
						}
						if ((quest->data.flags & 0x0002U) != 0U) {
							_completedQuestIDs.insert(quest->GetFormID());
							++seededCompletedQuests;
						}
						if (quest->currentStage > 0) {
							_lastQuestStages.emplace(quest->GetFormID(), quest->currentStage);
						}
					}
					for (const auto* loc : dh->GetFormArray<RE::BGSLocation>()) {
						if (loc && loc->cleared) {
							_clearedLocationIDs.insert(loc->GetFormID());
							++seededClearedLocations;
						}
					}
				}
			}
			ApplyVanillaAutosaveSettings();
			const auto cfg = ConfigStore::GetSingleton().GetConfig();
			CleanOrphanedTempSaves(cfg.savePrefix);
			const auto nextSlot = FormatSlotLabel(ConfigStore::GetSingleton().PeekSlotNumber());
			REX::INFO(
				"EngineSaveManager: save loaded, gameplay session active (next slot: '{}', seeded {} completed quests, {} cleared locations)"sv,
				nextSlot,
				seededCompletedQuests,
				seededClearedLocations);
		}

		void OnGameLoaded()
		{
			InstallSinks();
			ApplyVanillaAutosaveSettings();
		}

		void ApplyVanillaAutosaveSettings()
		{
			const auto cfg = ConfigStore::GetSingleton().GetConfig();
			const bool suppressAutosaves = cfg.enabled && cfg.disableVanillaAutosaves;
			const bool suppressExitSaves = cfg.enabled && cfg.disableExitSaves;

			static constexpr std::array<const char*, 7> kBoolFalseNames{
				"bWorkshopAutoSaveOnExit:Workshop",
				"bWorkshopAutoSaveOnExit",
				"bSaveOnRest:SaveGame",
				"bSaveOnRest",
				"bSaveOnWait:SaveGame",
				"bSaveOnWait",
				"bSaveOnTravel:SaveGame"
			};
			static constexpr std::array<const char*, 3> kBoolFalseNames2{
				"bSaveOnTravel",
				"bSaveOnPause:SaveGame",
				"bSaveOnPause"
			};
			static constexpr std::array<const char*, 2> kBoolTrueNames{
				"bDisableAutoSave:SaveGame",
				"bDisableAutoSave"
			};
			static constexpr std::array<const char*, 2> kFloatZeroNames{
				"fAutosaveEveryXMins:SaveGame",
				"fAutosaveEveryXMins"
			};
			static constexpr std::array<const char*, 2> kExitSaveBoolFalseNames{
				"bSaveGameOnQuitToMainMenu:General",
				"bSaveGameOnQuitToMainMenu"
			};

			auto processCollection = [&](RE::INISettingCollection* a_coll) {
				if (!a_coll) {
					return;
				}
				auto applyBool = [&](const char* a_key, bool a_target, bool a_suppress) {
					auto* s = a_coll->GetSetting(a_key);
					if (!s || s->GetType() != RE::Setting::SETTING_TYPE::kBinary) {
						return;
					}
					const std::string keyName{ s->GetKey() };
					std::scoped_lock lock(_iniMutex);
					if (!_origIniValues.contains(keyName)) {
						_origIniValues.emplace(keyName, s->GetBinary());
					}
					if (a_suppress) {
						s->SetBinary(a_target);
						_suppressedKeys.insert(keyName);
					} else if (auto it = _origIniValues.find(keyName); it != _origIniValues.end()) {
						if (std::holds_alternative<bool>(it->second)) {
							s->SetBinary(std::get<bool>(it->second));
						}
						_suppressedKeys.erase(keyName);
					}
				};
				auto applyFloat = [&](const char* a_key, float a_target, bool a_suppress) {
					auto* s = a_coll->GetSetting(a_key);
					if (!s || s->GetType() != RE::Setting::SETTING_TYPE::kFloat) {
						return;
					}
					const std::string keyName{ s->GetKey() };
					std::scoped_lock lock(_iniMutex);
					if (!_origIniValues.contains(keyName)) {
						_origIniValues.emplace(keyName, s->GetFloat());
					}
					if (a_suppress) {
						s->SetFloat(a_target);
						_suppressedKeys.insert(keyName);
					} else if (auto it = _origIniValues.find(keyName); it != _origIniValues.end()) {
						if (std::holds_alternative<float>(it->second)) {
							s->SetFloat(std::get<float>(it->second));
						}
						_suppressedKeys.erase(keyName);
					}
				};

				for (const auto* k : kBoolTrueNames) {
					applyBool(k, true, suppressAutosaves);
				}
				for (const auto* k : kBoolFalseNames) {
					applyBool(k, false, suppressAutosaves);
				}
				for (const auto* k : kBoolFalseNames2) {
					applyBool(k, false, suppressAutosaves);
				}
				for (const auto* k : kFloatZeroNames) {
					applyFloat(k, 0.0F, suppressAutosaves);
				}
				for (const auto* k : kExitSaveBoolFalseNames) {
					applyBool(k, false, suppressExitSaves);
				}
			};

			processCollection(RE::INISettingCollection::GetSingleton());
			processCollection(RE::INIPrefSettingCollection::GetSingleton());
		}

		void RequestManualSave(bool a_fromUIButton, std::string_view a_detail = {})
		{
			const auto cfg = ConfigStore::GetSingleton().GetConfig();
			SaveRequest req{};
			req.kind = a_fromUIButton ? TriggerKind::kManualUIButton : TriggerKind::kManualHotkey;
			req.ignoreCooldown = true;
			req.noResetCooldown = !cfg.manualResetsCooldown;
			// BGSSaveLoadManager::SaveGame returns false while DearModdingUI_Menu/PauseMenu sits on UI::menuStack;
			// queuing with allowPauseMenu=false fires cleanly 0.35s after closing the menu with a live world thumbnail.
			req.allowPauseMenu = false;
			req.detail = std::string(a_detail);
			EnqueueSave(std::move(req), true);
		}

		void FlushPendingNow()
		{
			ScheduleMainThreadProcess();
		}

		void OnRenderFrameTick()
		{
			const auto now = std::chrono::steady_clock::now();
			const auto cfg = ConfigStore::GetSingleton().GetConfig();
			if (!cfg.enabled) {
				std::scoped_lock lock(_mutex);
				_lastTickTimestamp = now;
				return;
			}

			bool shouldTriggerPeriodic = false;
			bool shouldTryFlushPending = false;
			{
				std::scoped_lock lock(_mutex);
				double rawDt = 0.0;
				double dt = 0.0;
				if (_lastTickTimestamp) {
					rawDt = std::chrono::duration<double>(now - *_lastTickTimestamp).count();
					dt = std::clamp(rawDt, 0.0, 0.25);
				}
				_lastTickTimestamp = now;

				if (!_inGameplaySession && IsPlayerLoadedInWorld()) {
					_inGameplaySession = true;
				}

				if (_inGameplaySession && IsActivelyInWorld()) {
					_activeUnpausedSec += dt;
					if (cfg.periodic.enabled) {
						_periodicElapsedSec += dt;
						if (_periodicElapsedSec >= cfg.periodicIntervalMinutes * 60.0) {
							_periodicElapsedSec = 0.0;
							shouldTriggerPeriodic = true;
						}
					}
					if (_pendingSave.has_value() && !_taskQueued.load()) {
						const bool pendingManual =
							_pendingSave->kind == TriggerKind::kManualHotkey ||
							_pendingSave->kind == TriggerKind::kManualUIButton;
						if (pendingManual) {
							// Brief 0.35s post-menu settle so UI::menuStack teardown and camera focus finish cleanly.
							if (_activeUnpausedSec >= 0.35) {
								shouldTryFlushPending = true;
							}
						} else {
							// 2.0s post-menu/dialogue settle window + smooth-frame pacing (avoid saving on >45ms hitch frames,
							// with a 5.0s fallback cap if framerate is persistently below ~22 FPS).
							const bool settled = _activeUnpausedSec >= 2.0;
							const bool smoothFrame = (rawDt <= 0.045) || (_activeUnpausedSec >= 5.0);
							if (settled && smoothFrame) {
								shouldTryFlushPending = true;
							}
						}
					}
				} else {
					_activeUnpausedSec = 0.0;
				}
			}

			if (shouldTriggerPeriodic) {
				EnqueueSave(SaveRequest{
					.kind = TriggerKind::kPeriodic,
					.ignoreCooldown = cfg.periodic.ignoreCooldown,
					.noResetCooldown = cfg.periodic.noResetCooldown,
					.allowPauseMenu = false,
					.detail = {}
				});
			} else if (shouldTryFlushPending) {
				ScheduleMainThreadProcess();
			}
		}

		[[nodiscard]] RuntimeStatus GetStatus() const
		{
			const auto cfg = ConfigStore::GetSingleton().GetConfig();
			const auto st = ConfigStore::GetSingleton().GetState();
			const auto now = std::chrono::steady_clock::now();

			RuntimeStatus out{};
			{
				std::scoped_lock lock(_mutex);
				out.inGameplay = _inGameplaySession;
				out.hasPendingSave = _pendingSave.has_value();
				if (_pendingSave) {
					out.pendingReason = std::string(TriggerDisplayName(_pendingSave->kind));
				}
				if (_hasSavedYet && cfg.cooldownMinutes > 0.0) {
					const double elapsed = std::chrono::duration<double>(now - _lastSaveTimestamp).count();
					out.cooldownRemainingSec = (std::max)(0.0, cfg.cooldownMinutes * 60.0 - elapsed);
				}
				if (cfg.periodic.enabled) {
					out.periodicRemainingSec = (std::max)(0.0, cfg.periodicIntervalMinutes * 60.0 - _periodicElapsedSec);
				}
				out.lastSaveDurationMs = _lastSaveDurationMs;
			}
			if (const auto* player = RE::PlayerCharacter::GetSingleton(); player) {
				out.inCombat = player->IsInCombat();
			}
			out.nextSlot = ConfigStore::GetSingleton().PeekSlotNumber();
			out.nextSlotName = FormatSlotLabel(out.nextSlot);
			out.lastSavedSlot = st.lastSavedSlot;
			out.lastTrigger = st.lastTrigger;
			out.totalSaves = st.totalSaves;
			out.bridgeSummary = std::string(SaveCoordinator::GetSingleton().GetStateSummary());
			{
				std::scoped_lock lock(_iniMutex);
				out.suppressedIniCount = _suppressedKeys.size();
			}
			return out;
		}

		// ---- BSTEventSink overrides ----

		RE::BSEventNotifyControl ProcessEvent(
			const ESM::Events::TESCombatEvent& a_event,
			RE::BSTEventSource<ESM::Events::TESCombatEvent>*) override
		{
			if (a_event.newState != 0) {
				return RE::BSEventNotifyControl::kContinue;
			}
			const auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player) {
				return RE::BSEventNotifyControl::kContinue;
			}
			const bool involvesPlayer =
				(a_event.actor.get() == player) || (a_event.targetActor.get() == player);
			if (!involvesPlayer || player->IsInCombat()) {
				return RE::BSEventNotifyControl::kContinue;
			}

			const auto cfg = ConfigStore::GetSingleton().GetConfig();
			if (!cfg.enabled) {
				return RE::BSEventNotifyControl::kContinue;
			}

			if (cfg.combatEnd.enabled) {
				EnqueueSave(SaveRequest{
					.kind = TriggerKind::kCombatEnd,
					.ignoreCooldown = cfg.combatEnd.ignoreCooldown,
					.noResetCooldown = cfg.combatEnd.noResetCooldown,
					.allowPauseMenu = false,
					.detail = {}
				});
			} else {
				// Still flush any save that was deferred because of combat.
				bool hasPending = false;
				{
					std::scoped_lock lock(_mutex);
					hasPending = _pendingSave.has_value();
				}
				if (hasPending) {
					ScheduleMainThreadProcess();
				}
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		RE::BSEventNotifyControl ProcessEvent(
			const RE::Workshop::WorkshopModeEvent& a_event,
			RE::BSTEventSource<RE::Workshop::WorkshopModeEvent>*) override
		{
			if (a_event.start) {
				return RE::BSEventNotifyControl::kContinue;
			}
			const auto cfg = ConfigStore::GetSingleton().GetConfig();
			if (!cfg.enabled || !cfg.workshopExit.enabled) {
				return RE::BSEventNotifyControl::kContinue;
			}
			EnqueueSave(SaveRequest{
				.kind = TriggerKind::kWorkshopExit,
				.ignoreCooldown = cfg.workshopExit.ignoreCooldown,
				.noResetCooldown = cfg.workshopExit.noResetCooldown,
				.allowPauseMenu = false,
				.detail = {}
			});
			return RE::BSEventNotifyControl::kContinue;
		}

		RE::BSEventNotifyControl ProcessEvent(
			const ESM::Events::TESQuestStageEvent& a_event,
			RE::BSTEventSource<ESM::Events::TESQuestStageEvent>*) override
		{
			if (!a_event.formID) {
				return RE::BSEventNotifyControl::kContinue;
			}
			const auto cfg = ConfigStore::GetSingleton().GetConfig();
			if (!cfg.enabled || (!cfg.questComplete.enabled && !cfg.questStage.enabled)) {
				return RE::BSEventNotifyControl::kContinue;
			}
			{
				std::scoped_lock lock(_mutex);
				if (!_inGameplaySession) {
					return RE::BSEventNotifyControl::kContinue;
				}
			}

			const auto* quest = RE::TESForm::GetFormByID<RE::TESQuest>(a_event.formID);
			if (!quest) {
				return RE::BSEventNotifyControl::kContinue;
			}

			// QUEST_DATA::flags bit 1 (0x02) = Completed in Fallout 4
			const bool isCompleted = (quest->data.flags & 0x0002U) != 0U;

			if (isCompleted && cfg.questComplete.enabled) {
				bool firstCompletion = false;
				{
					std::scoped_lock lock(_mutex);
					firstCompletion = _completedQuestIDs.insert(a_event.formID).second;
				}
				if (firstCompletion) {
					EnqueueSave(SaveRequest{
						.kind = TriggerKind::kQuestComplete,
						.ignoreCooldown = cfg.questComplete.ignoreCooldown,
						.noResetCooldown = cfg.questComplete.noResetCooldown,
						.allowPauseMenu = false,
						.detail = std::format("{:08X}", a_event.formID)
					});
					return RE::BSEventNotifyControl::kContinue;
				}
			}

			if (cfg.questStage.enabled && a_event.stage > 0) {
				bool stageChanged = false;
				{
					std::scoped_lock lock(_mutex);
					auto [it, inserted] = _lastQuestStages.emplace(a_event.formID, a_event.stage);
					if (inserted || it->second != a_event.stage) {
						it->second = a_event.stage;
						stageChanged = true;
					}
				}
				if (stageChanged) {
					EnqueueSave(SaveRequest{
						.kind = TriggerKind::kQuestStage,
						.ignoreCooldown = cfg.questStage.ignoreCooldown,
						.noResetCooldown = cfg.questStage.noResetCooldown,
						.allowPauseMenu = false,
						.detail = std::format("{:08X}:{}", a_event.formID, a_event.stage)
					});
				}
			}

			return RE::BSEventNotifyControl::kContinue;
		}

		RE::BSEventNotifyControl ProcessEvent(
			const ESM::Events::BGSLocationDiscoveryEvent& a_event,
			RE::BSTEventSource<ESM::Events::BGSLocationDiscoveryEvent>*) override
		{
			if (!a_event.discovered) {
				return RE::BSEventNotifyControl::kContinue;
			}
			const auto cfg = ConfigStore::GetSingleton().GetConfig();
			if (!cfg.enabled || !cfg.locationDiscovered.enabled) {
				return RE::BSEventNotifyControl::kContinue;
			}
			EnqueueSave(SaveRequest{
				.kind = TriggerKind::kLocationDiscovered,
				.ignoreCooldown = cfg.locationDiscovered.ignoreCooldown,
				.noResetCooldown = cfg.locationDiscovered.noResetCooldown,
				.allowPauseMenu = false,
				.detail = {}
			});
			return RE::BSEventNotifyControl::kContinue;
		}

		RE::BSEventNotifyControl ProcessEvent(
			const ESM::Events::TESLocationClearedEvent& a_event,
			RE::BSTEventSource<ESM::Events::TESLocationClearedEvent>*) override
		{
			// Fallout4.exe+0x49EA20 (BGSLocation::UpdateClearedStatus) broadcasts TESLocationClearedEvent every time
			// an already-cleared location in the loaded cells re-evaluates its cleared status. Deduplicate against
			// _clearedLocationIDs (seeded on load, while allowing respawned locations whose cleared flag reset to false).
			if (!a_event.location || !a_event.location->cleared) {
				return RE::BSEventNotifyControl::kContinue;
			}
			const auto cfg = ConfigStore::GetSingleton().GetConfig();
			if (!cfg.enabled || !cfg.locationCleared.enabled) {
				return RE::BSEventNotifyControl::kContinue;
			}
			const auto locID = a_event.location->GetFormID();
			bool       newlyCleared = false;
			{
				std::scoped_lock lock(_mutex);
				if (!_inGameplaySession) {
					return RE::BSEventNotifyControl::kContinue;
				}
				for (auto it = _clearedLocationIDs.begin(); it != _clearedLocationIDs.end();) {
					const auto* tracked = RE::TESForm::GetFormByID<RE::BGSLocation>(*it);
					if (tracked && !tracked->cleared) {
						it = _clearedLocationIDs.erase(it);
					} else {
						++it;
					}
				}
				newlyCleared = _clearedLocationIDs.insert(locID).second;
			}
			if (!newlyCleared) {
				return RE::BSEventNotifyControl::kContinue;
			}
			// Ignore background/pre-population clears for locations the player is not currently inside
			// (matching either the player's current location or any ancestor via parentLoc).
			bool playerInLocation = false;
			if (const auto* player = RE::PlayerCharacter::GetSingleton(); player) {
				const auto* curLoc = player->GetCurrentLocation();
				for (int depth = 0; curLoc && depth < 16; ++depth) {
					if (curLoc == a_event.location || curLoc->GetFormID() == locID) {
						playerInLocation = true;
						break;
					}
					curLoc = curLoc->parentLoc;
				}
			}
			if (!playerInLocation) {
				REX::INFO("EngineSaveManager: skipping Location Cleared ({:08X}) save because player is elsewhere"sv, locID);
				return RE::BSEventNotifyControl::kContinue;
			}
			EnqueueSave(SaveRequest{
				.kind = TriggerKind::kLocationCleared,
				.ignoreCooldown = cfg.locationCleared.ignoreCooldown,
				.noResetCooldown = cfg.locationCleared.noResetCooldown,
				.allowPauseMenu = false,
				.detail = std::format("{:08X}", locID)
			});
			return RE::BSEventNotifyControl::kContinue;
		}

		RE::BSEventNotifyControl ProcessEvent(
			const ESM::Events::TESSleepStopEvent& a_event,
			RE::BSTEventSource<ESM::Events::TESSleepStopEvent>*) override
		{
			if (a_event.interrupted) {
				return RE::BSEventNotifyControl::kContinue;
			}
			const auto cfg = ConfigStore::GetSingleton().GetConfig();
			if (!cfg.enabled || !cfg.sleepStop.enabled) {
				return RE::BSEventNotifyControl::kContinue;
			}
			EnqueueSave(SaveRequest{
				.kind = TriggerKind::kSleepStop,
				.ignoreCooldown = cfg.sleepStop.ignoreCooldown,
				.noResetCooldown = cfg.sleepStop.noResetCooldown,
				.allowPauseMenu = false,
				.detail = {}
			});
			return RE::BSEventNotifyControl::kContinue;
		}

		RE::BSEventNotifyControl ProcessEvent(
			const ESM::Events::TESWaitStopEvent& a_event,
			RE::BSTEventSource<ESM::Events::TESWaitStopEvent>*) override
		{
			if (a_event.interrupted) {
				return RE::BSEventNotifyControl::kContinue;
			}
			const auto cfg = ConfigStore::GetSingleton().GetConfig();
			if (!cfg.enabled || !cfg.waitStop.enabled) {
				return RE::BSEventNotifyControl::kContinue;
			}
			EnqueueSave(SaveRequest{
				.kind = TriggerKind::kWaitStop,
				.ignoreCooldown = cfg.waitStop.ignoreCooldown,
				.noResetCooldown = cfg.waitStop.noResetCooldown,
				.allowPauseMenu = false,
				.detail = {}
			});
			return RE::BSEventNotifyControl::kContinue;
		}

		RE::BSEventNotifyControl ProcessEvent(
			const RE::MenuOpenCloseEvent& a_event,
			RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
		{
			if (a_event.menuName == "MainMenu"sv && a_event.opening) {
				std::scoped_lock lock(_mutex);
				_inGameplaySession = false;
				_pendingSave.reset();
				_loadingStartedInGame = false;
				_periodicElapsedSec = 0.0;
				return RE::BSEventNotifyControl::kContinue;
			}

			if (a_event.menuName == "LoadingMenu"sv) {
				if (a_event.opening) {
					std::scoped_lock lock(_mutex);
					_loadingStartedInGame = _inGameplaySession;
					return RE::BSEventNotifyControl::kContinue;
				} else {
					bool fireLoadScreen = false;
					{
						std::scoped_lock lock(_mutex);
						const auto now = std::chrono::steady_clock::now();
						const double sinceLoad = std::chrono::duration<double>(now - _lastLoadTimestamp).count();
						if (_suppressNextLoadScreen) {
							_suppressNextLoadScreen = false;
						} else if (_loadingStartedInGame && _inGameplaySession && sinceLoad >= 4.0) {
							fireLoadScreen = true;
						}
						_loadingStartedInGame = false;
					}
					if (fireLoadScreen) {
						const auto cfg = ConfigStore::GetSingleton().GetConfig();
						if (cfg.enabled && cfg.loadScreen.enabled) {
							EnqueueSave(SaveRequest{
								.kind = TriggerKind::kLoadScreen,
								.ignoreCooldown = cfg.loadScreen.ignoreCooldown,
								.noResetCooldown = cfg.loadScreen.noResetCooldown,
								.allowPauseMenu = false,
								.detail = {}
							});
						}
					}
					return RE::BSEventNotifyControl::kContinue;
				}
			}

			// Reset post-menu settle timer whenever any blocking or busy menu opens or closes; OnRenderFrameTick()
			// flushes deferred saves once gameplay has settled (0.35s manual, 2.0s+ smooth-frame auto) rather than
			// ambushing UI::menuStack teardown on the exact menu-close frame.
			if (a_event.menuName != "HUDMenu"sv &&
				a_event.menuName != "CursorMenu"sv &&
				a_event.menuName != "FaderMenu"sv &&
				a_event.menuName != "ButtonBarMenu"sv &&
				a_event.menuName != "DearModdingUI_Frame"sv) {
				std::scoped_lock lock(_mutex);
				_activeUnpausedSec = 0.0;
			}
			return RE::BSEventNotifyControl::kContinue;
		}

	private:
		SaveManager() = default;

		[[nodiscard]] static std::string FormatSlotLabel(std::int64_t a_slot)
		{
			return std::format("Autosave{}", a_slot);
		}

		// Builds a 100% native Fallout 4 character-linked save name via BGSSaveLoadManager::BuildSaveGameFileName
		// (RVA 0x00BFCB20 on 1.11.240.0):
		//   Autosave<slot>_<CharID>_<HexPlayerName>_<Location>_<Playtime>_<Timestamp>_<Level>_<Mode>
		// Returns { fullFileName, charID } so Fallout 4's Load -> Select Character menu links every rotating save
		// directly to the active character profile and slot rotation only replaces older saves of the same character.
		[[nodiscard]] static std::pair<std::string, std::string> BuildCharacterLinkedSaveName(
			void*        a_saveLoadMgr,
			std::int64_t a_slot)
		{
			using BuildName_t = void (*)(void* a_mgr, char* a_outBuf, bool a_useExistingSlot, std::uint32_t a_saveType);
			REL::Relocation<BuildName_t> buildNameFn{ REL::Offset(0x00BFCB20) };

			char nativeBuf[260]{};
			buildNameFn(a_saveLoadMgr, nativeBuf, false, 1U);  // 1 = Autosave

			std::string_view nativeView{ nativeBuf };
			const auto       firstUnderscore = nativeView.find('_');
			if (firstUnderscore == std::string_view::npos) {
				return { FormatSlotLabel(a_slot), {} };
			}

			std::string_view suffix = nativeView.substr(firstUnderscore);  // "_<CharID>_<HexName>_..."
			std::string      charID{};
			const auto       secondUnderscore = suffix.find('_', 1);
			if (secondUnderscore != std::string_view::npos && secondUnderscore > 1) {
				charID = std::string(suffix.substr(1, secondUnderscore - 1));
			}

			return { std::format("Autosave{}{}", a_slot, suffix), std::move(charID) };
		}

		static void PrunePreviousSlotSaves(
			std::int64_t     a_slot,
			std::string_view a_charID,
			std::string_view a_keepStem) noexcept
		{
			if (a_charID.empty()) {
				return;
			}
			PWSTR docsPath = nullptr;
			if (FAILED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docsPath)) || !docsPath) {
				return;
			}
			std::filesystem::path savesDir{ docsPath };
			CoTaskMemFree(docsPath);
			savesDir /= L"My Games\\Fallout4\\Saves";

			std::error_code ec;
			if (!std::filesystem::is_directory(savesDir, ec)) {
				return;
			}

			const std::string matchPrefix = std::format("Autosave{}_{}_", a_slot, a_charID);
			for (const auto& entry : std::filesystem::directory_iterator(savesDir, ec)) {
				if (ec || !entry.is_regular_file(ec)) {
					continue;
				}
				const auto ext = entry.path().extension().string();
				if (ext != ".fos" && ext != ".f4se") {
					continue;
				}
				const auto stem = entry.path().stem().string();
				if (stem.starts_with(matchPrefix) && stem != a_keepStem) {
					std::filesystem::remove(entry.path(), ec);
					if (!ec) {
						REX::INFO("EngineSaveManager: rotated out previous slot save '{}{}'"sv, stem, ext);
					}
				}
			}
		}

		[[nodiscard]] static bool IsAnySafetyBlockMenuOpen(const RE::UI* a_ui, bool a_allowPauseMenu)
		{
			if (!a_ui) {
				return true;
			}
			// Note: FaderMenu is intentionally NOT listed here — once Fallout 4 opens FaderMenu on a screen
			// transition, it stays permanently on UI::menuStack (alpha=0) for the rest of the session.
			static constexpr std::array<std::string_view, 5> kHardBlockMenus{
				"MainMenu"sv,
				"LoadingMenu"sv,
				"RaceSexMenu"sv,
				"SPECIALMenu"sv,
				"GameOverMenu"sv
			};
			for (const auto name : kHardBlockMenus) {
				if (a_ui->GetMenuOpen(RE::BSFixedString(name))) {
					return true;
				}
			}
			if (!a_allowPauseMenu &&
				(a_ui->GetMenuOpen(RE::BSFixedString("PauseMenu"sv)) ||
				 a_ui->GetMenuOpen(RE::BSFixedString("DearModdingUI_Menu"sv)))) {
				return true;
			}
			return false;
		}

		[[nodiscard]] static bool IsAnyBusyMenuOpen(const RE::UI* a_ui)
		{
			if (!a_ui) {
				return true;
			}
			static constexpr std::array<std::string_view, 12> kBusyMenus{
				"DialogueMenu"sv,
				"LockpickingMenu"sv,
				"SleepWaitMenu"sv,
				"CookingMenu"sv,
				"BarterMenu"sv,
				"ContainerMenu"sv,
				"TerminalMenu"sv,
				"PipboyMenu"sv,
				"ExamineMenu"sv,
				"LevelUpMenu"sv,
				"WorkshopMenu"sv,
				"Console"sv
			};
			for (const auto name : kBusyMenus) {
				if (a_ui->GetMenuOpen(RE::BSFixedString(name))) {
					return true;
				}
			}
			return false;
		}

		[[nodiscard]] static bool IsPlayerLoadedInWorld()
		{
			const auto* ui = RE::UI::GetSingleton();
			if (!ui || ui->GetMenuOpen(RE::BSFixedString("MainMenu"sv)) ||
				ui->GetMenuOpen(RE::BSFixedString("LoadingMenu"sv))) {
				return false;
			}
			const auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player || !player->Get3D() || !player->GetParentCell()) {
				return false;
			}
			return static_cast<RE::ACTOR_LIFE_STATE>(player->lifeState) == RE::ACTOR_LIFE_STATE::kAlive;
		}

		[[nodiscard]] static bool IsActivelyInWorld()
		{
			const auto* ui = RE::UI::GetSingleton();
			if (IsAnySafetyBlockMenuOpen(ui, false) || IsAnyBusyMenuOpen(ui)) {
				return false;
			}
			const auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player || !player->Get3D() || !player->GetParentCell()) {
				return false;
			}
			return static_cast<RE::ACTOR_LIFE_STATE>(player->lifeState) == RE::ACTOR_LIFE_STATE::kAlive;
		}

		void EnqueueSave(SaveRequest&& a_req, bool a_bypassMasterEnable = false)
		{
			const auto cfg = ConfigStore::GetSingleton().GetConfig();
			if (!a_bypassMasterEnable && !cfg.enabled) {
				return;
			}
			const bool isManual =
				a_req.kind == TriggerKind::kManualHotkey || a_req.kind == TriggerKind::kManualUIButton;
			{
				std::scoped_lock lock(_mutex);
				if (!_inGameplaySession && IsPlayerLoadedInWorld()) {
					_inGameplaySession = true;
				}
				if (!_inGameplaySession) {
					if (isManual) {
						REX::WARN("EngineSaveManager: manual save ignored (not in an active gameplay session)"sv);
					}
					return;
				}
				const auto now = std::chrono::steady_clock::now();
				if (!isManual) {
					const double sinceLoad = std::chrono::duration<double>(now - _lastLoadTimestamp).count();
					if (sinceLoad < 15.0) {
						return;
					}
				}
				if (_hasSavedYet) {
					const double sinceLastSave = std::chrono::duration<double>(now - _lastSaveTimestamp).count();
					const double minDebounce = a_bypassMasterEnable ? 0.5 : 3.0;
					if (sinceLastSave < minDebounce) {
						return;
					}
					if (!a_req.ignoreCooldown && cfg.cooldownMinutes > 0.0 &&
						sinceLastSave < cfg.cooldownMinutes * 60.0) {
						return;
					}
				}
				if (isManual) {
					REX::INFO("EngineSaveManager: manual save queued (will write on next unobstructed frame) [trigger={}{}]"sv,
						TriggerDisplayName(a_req.kind),
						a_req.detail.empty() ? "" : std::format(" ({})", a_req.detail));
				}
				// Prefer newer request, preserving ignoreCooldown if either requested it
				if (_pendingSave) {
					a_req.ignoreCooldown = a_req.ignoreCooldown || _pendingSave->ignoreCooldown;
					a_req.noResetCooldown = a_req.noResetCooldown && _pendingSave->noResetCooldown;
					a_req.allowPauseMenu = a_req.allowPauseMenu || _pendingSave->allowPauseMenu;
				}
				_pendingSave = std::move(a_req);
			}
			// Do not ScheduleMainThreadProcess() immediately here on the event thread/frame; OnRenderFrameTick()
			// flushes pending saves after the post-menu settle & smooth-frame gate passes.
		}

		void ScheduleMainThreadProcess()
		{
			if (_taskQueued.exchange(true, std::memory_order_acq_rel)) {
				return;
			}
			if (_mainThreadHookInstalled.load(std::memory_order_acquire)) {
				// Drained on the real Main Thread right after BGSSaveLoadManager::UpdateQueuedTasks().
				return;
			}
			// Fallback only if main-thread hook did not install (e.g., unrecognized exe version).
			if (const auto* tasks = F4SE::GetTaskInterface(); tasks) {
				if (!_warnedTaskFallback.exchange(true)) {
					REX::WARN("EngineSaveManager: main-thread hook inactive; falling back to F4SE::TaskInterface::AddTask"sv);
				}
				tasks->AddTask([]() {
					SaveManager::GetSingleton().ProcessQueuedSavesOnMainThread(nullptr);
				});
			} else {
				REX::WARN("EngineSaveManager: F4SE::GetTaskInterface() returned null"sv);
				_taskQueued.store(false, std::memory_order_release);
			}
		}

		static void Hook_UpdateQueuedTasks(void* a_saveLoadMgr)
		{
			if (_origUpdateQueuedTasks.address() != 0) {
				_origUpdateQueuedTasks(a_saveLoadMgr);
			}
			auto& self = SaveManager::GetSingleton();
			if (self._taskQueued.load(std::memory_order_acquire)) {
				self.ProcessQueuedSavesOnMainThread(a_saveLoadMgr);
			}
		}

		void ProcessQueuedSavesOnMainThread(void* a_saveLoadMgr = nullptr)
		{
			_taskQueued.store(false, std::memory_order_release);

			if (_savingNow.exchange(true)) {
				return;
			}
			struct Guard
			{
				std::atomic<bool>& flag;
				~Guard() { flag.store(false); }
			} guard{ _savingNow };

			std::optional<SaveRequest> req;
			{
				std::scoped_lock lock(_mutex);
				if (!_inGameplaySession || !_pendingSave) {
					return;
				}
				req = _pendingSave;
			}

			const auto cfg = ConfigStore::GetSingleton().GetConfig();
			const bool isManual =
				req->kind == TriggerKind::kManualHotkey || req->kind == TriggerKind::kManualUIButton;
			if (!isManual && !cfg.enabled) {
				std::scoped_lock lock(_mutex);
				_pendingSave.reset();
				return;
			}

			const auto* ui = RE::UI::GetSingleton();
			if (IsAnySafetyBlockMenuOpen(ui, req->allowPauseMenu)) {
				if (isManual) {
					REX::INFO("EngineSaveManager: manual save deferred until blocking menu closes"sv);
				}
				return;  // Keep pending until blocking menu exits
			}

			const auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player || !player->Get3D() || !player->GetParentCell()) {
				if (isManual) {
					REX::WARN("EngineSaveManager: manual save deferred (player 3D or parent cell not ready)"sv);
				}
				return;
			}
			if (static_cast<RE::ACTOR_LIFE_STATE>(player->lifeState) != RE::ACTOR_LIFE_STATE::kAlive ||
				player->boolFlags.all(RE::Actor::BOOL_FLAGS::kIsInKillMove)) {
				if (isManual) {
					REX::WARN("EngineSaveManager: manual save cancelled (player dead or in killmove)"sv);
				}
				std::scoped_lock lock(_mutex);
				_pendingSave.reset();
				return;
			}

			if ((isManual || cfg.blockInBusyMenus) && IsAnyBusyMenuOpen(ui)) {
				if (isManual) {
					REX::INFO("EngineSaveManager: manual save deferred until busy menu closes"sv);
				}
				return;  // Keep pending until busy menu exits
			}

			if (!isManual && cfg.blockInCombat && player->IsInCombat()) {
				return;  // Stay queued cleanly until combat ends
			}

			const auto now = std::chrono::steady_clock::now();
			{
				std::scoped_lock lock(_mutex);
				if (_hasSavedYet) {
					const double sinceLast = std::chrono::duration<double>(now - _lastSaveTimestamp).count();
					const double minDebounce = isManual ? 0.5 : 3.0;
					if (sinceLast < minDebounce) {
						_pendingSave.reset();
						return;
					}
					if (!req->ignoreCooldown && cfg.cooldownMinutes > 0.0 &&
						sinceLast < cfg.cooldownMinutes * 60.0) {
						_pendingSave.reset();
						return;
					}
				}
				_pendingSave.reset();
			}

			// Execute native engine save (Fallout4.exe 1.11.240.0) on the Main Thread
			void* mgr = a_saveLoadMgr;
			if (!mgr) {
				REL::Relocation<void**> mgrPtr{ REL::Offset(0x032A8618) };
				mgr = mgrPtr.get() ? *mgrPtr.get() : nullptr;
			}
			if (!mgr) {
				REX::WARN("EngineSaveManager: BGSSaveLoadManager singleton is null"sv);
				return;
			}

			const auto slotNum = ConfigStore::GetSingleton().PeekSlotNumber();
			const auto slotLabel = FormatSlotLabel(slotNum);
			const auto [fullSaveName, charID] = BuildCharacterLinkedSaveName(mgr, slotNum);

			REX::INFO("EngineSaveManager: executing save '{}' ({}) [trigger={}{}] [tid={}]"sv,
				slotLabel,
				fullSaveName,
				TriggerDisplayName(req->kind),
				req->detail.empty() ? "" : std::format(" ({})", req->detail),
				GetCurrentThreadId());

			// Note: Do NOT call CaptureSaveScreenshot (0x00BFE8E0) directly here — BGSSaveLoadManager::SaveGame
			// (0x00BF9330 -> 0x00C013A0) synchronizes and drains BSRenderThread before capturing the thumbnail.
			using SaveGame_t = bool (*)(
				void*         a_saveLoadMgr,
				const char*   a_fileName,
				std::int32_t  a_deviceID,
				std::uint32_t a_outputStats,
				bool          a_clearChangeFlags);
			REL::Relocation<SaveGame_t> saveFn{ REL::Offset(0x00BF9330) };

			const auto saveT0 = std::chrono::steady_clock::now();
			const bool ok = saveFn(mgr, fullSaveName.c_str(), -1, 0, true);
			const double saveMs = std::chrono::duration<double, std::milli>(
				std::chrono::steady_clock::now() - saveT0).count();

			if (ok) {
				PrunePreviousSlotSaves(slotNum, charID, fullSaveName);
				{
					std::scoped_lock lock(_mutex);
					if (!req->noResetCooldown) {
						_lastSaveTimestamp = std::chrono::steady_clock::now();
						_hasSavedYet = true;
					}
					_periodicElapsedSec = 0.0;
					_lastSaveDurationMs = saveMs;
				}
				ConfigStore::GetSingleton().RecordSaveSuccess(slotLabel, TriggerDisplayName(req->kind));
				REX::INFO("EngineSaveManager: saved '{}' ({}) in {:.1f} ms [trigger={}{}]"sv,
					slotLabel,
					fullSaveName,
					saveMs,
					TriggerDisplayName(req->kind),
					req->detail.empty() ? "" : std::format(" ({})", req->detail));

				if (cfg.showNotifications) {
					const auto msg = std::format("Saved: {} ({}, {:.0f}ms)", slotLabel, TriggerDisplayName(req->kind), saveMs);
					RE::SendHUDMessage::ShowHUDMessage(msg.c_str(), nullptr, false, false);
				}
			} else {
				REX::WARN("EngineSaveManager: BGSSaveLoadManager::SaveGame failed for '{}' ({}) after {:.1f} ms [trigger={}]"sv,
					slotLabel, fullSaveName, saveMs, TriggerDisplayName(req->kind));
				CleanOrphanedTempSaves(cfg.savePrefix);
			}
		}

		static void CleanOrphanedTempSaves(std::string_view a_prefix) noexcept
		{
			PWSTR docsPath = nullptr;
			if (FAILED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docsPath)) || !docsPath) {
				return;
			}
			std::filesystem::path savesDir{ docsPath };
			CoTaskMemFree(docsPath);
			savesDir /= L"My Games\\Fallout4\\Saves";

			std::error_code ec;
			if (!std::filesystem::is_directory(savesDir, ec)) {
				return;
			}

			const std::string cleanPrefix = SanitizeSavePrefix(a_prefix) + "_";
			for (const auto& entry : std::filesystem::directory_iterator(savesDir, ec)) {
				if (ec || !entry.is_regular_file(ec)) {
					continue;
				}
				const auto name = entry.path().filename().string();
				if ((name.starts_with(cleanPrefix) || name.starts_with("Autosave")) && name.ends_with(".fos.tmp")) {
					const auto sz = entry.file_size(ec);
					if (!ec && sz == 0) {
						std::filesystem::remove(entry.path(), ec);
						if (!ec) {
							REX::INFO("EngineSaveManager: removed 0-byte orphaned temp save '{}'"sv, name);
						}
					}
				}
			}
		}

		using UpdateQueuedTasks_t = void (*)(void* a_saveLoadMgr);
		static inline REL::Relocation<UpdateQueuedTasks_t> _origUpdateQueuedTasks{};

		std::atomic<bool> _mainThreadHookAttempted{ false };
		std::atomic<bool> _mainThreadHookInstalled{ false };
		std::atomic<bool> _warnedTaskFallback{ false };
		std::atomic<bool> _sinksInstalled{ false };
		std::atomic<bool> _taskQueued{ false };
		std::atomic<bool> _savingNow{ false };

		mutable std::mutex                             _mutex;
		bool                                           _inGameplaySession{ false };
		bool                                           _suppressNextLoadScreen{ false };
		bool                                           _loadingStartedInGame{ false };
		bool                                           _hasSavedYet{ false };
		std::chrono::steady_clock::time_point          _lastSaveTimestamp{};
		std::chrono::steady_clock::time_point          _lastLoadTimestamp{};
		std::optional<std::chrono::steady_clock::time_point> _lastTickTimestamp{};
		double                                         _periodicElapsedSec{ 0.0 };
		double                                         _activeUnpausedSec{ 0.0 };
		double                                         _lastSaveDurationMs{ 0.0 };
		std::optional<SaveRequest>                     _pendingSave{};
		std::unordered_set<std::uint32_t>              _completedQuestIDs{};
		std::unordered_map<std::uint32_t, std::uint16_t> _lastQuestStages{};
		std::unordered_set<std::uint32_t>              _clearedLocationIDs{};

		mutable std::mutex                                              _iniMutex;
		std::unordered_map<std::string, std::variant<bool, float>>      _origIniValues{};
		std::unordered_set<std::string>                                 _suppressedKeys{};
	};
}
