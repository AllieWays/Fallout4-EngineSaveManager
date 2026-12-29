#pragma once

#include <cmath>
#include <format>
#include <memory>
#include <string>
#include <string_view>

#include <DearModdingUI/Client.h>

#include "Config.h"
#include "SaveManager.h"

namespace ESM::UI
{
	class Controller
	{
	public:
		static Controller& GetSingleton()
		{
			static Controller instance;
			return instance;
		}

		void Register()
		{
			if (_registered) {
				return;
			}

			if (!_client) {
				_client = std::make_unique<dmui::Client>(
					"native.EngineSaveManager",
					"Engine Save Manager",
					dmui::Version{ 1, 0 },
					"floppy-disk");
			}

			if (!_client->IsConnected() && !_client->Connect()) {
				return;
			}

			if (!_hotkey) {
				_hotkey = _client->AddHotkeyAction(
					"engine_save_manager.rotating_save",
					"Manual Rotating Save",
					"none",
					[](bool a_pressed) {
						if (a_pressed) {
							SaveManager::GetSingleton().RequestManualSave(false, "Hotkey");
						}
					},
					DMUI_HOTKEY_CONTEXT_GAMEPLAY_UNOBSTRUCTED);
				if (!_hotkey) {
					REX::WARN("EngineSaveManager: AddHotkeyAction failed ({})"sv,
						static_cast<std::uint32_t>(_client->LastResult()));
				}
			}

			if (!_frameObserver) {
				_frameObserver = _client->AddFrameObserver([]() {
					SaveManager::GetSingleton().OnRenderFrameTick();
				});
				if (!_frameObserver) {
					REX::WARN("EngineSaveManager: AddFrameObserver failed ({})"sv,
						static_cast<std::uint32_t>(_client->LastResult()));
				}
			}

			BuildAndRegisterSettingsPages();
			_registered = true;
			REX::INFO("EngineSaveManager: DMUI integration registered"sv);
		}

	private:
		Controller() = default;

		template <class Accessor>
		static void AddBoolSetting(
			dmui::SettingGroup& a_grp,
			std::string         a_id,
			std::string         a_label,
			std::string         a_desc,
			bool                a_default,
			Accessor&&          a_accessor,
			bool                a_refreshIni = false,
			std::function<bool()> a_isEnabled = {})
		{
			dmui::SettingDescriptor s{};
			s.id = std::move(a_id);
			s.label = std::move(a_label);
			s.description = std::move(a_desc);
			s.applyTiming = dmui::SettingApplyTiming::kImmediate;
			s.control = dmui::CheckboxSettingControl{};
			s.defaultValue = a_default;
			s.isEnabled = std::move(a_isEnabled);
			s.binding = dmui::BindSetting(
				[a_accessor]() {
					const auto cfg = ConfigStore::GetSingleton().GetConfig();
					return *a_accessor(const_cast<Config&>(cfg));
				},
				[a_accessor](bool a_v) {
					bool result = a_v;
					ConfigStore::GetSingleton().UpdateConfig([&](Config& a_cfg) {
						*a_accessor(a_cfg) = a_v;
						result = *a_accessor(a_cfg);
					});
					return result;
				});
			s.isModified = [a_accessor, a_default]() {
				const auto cfg = ConfigStore::GetSingleton().GetConfig();
				return *a_accessor(const_cast<Config&>(cfg)) != a_default;
			};
			s.onEdit = [a_refreshIni](const dmui::SettingEditEvent& a_ev) {
				if (a_ev.completed) {
					ConfigStore::GetSingleton().SaveConfig();
					if (a_refreshIni) {
						SaveManager::GetSingleton().ApplyVanillaAutosaveSettings();
					}
				}
			};
			const auto idx = a_grp.settings.size();
			a_grp.settings.push_back(std::move(s));
			a_grp.rows.push_back(dmui::SettingGroup::SettingIndex{ idx });
		}

		template <class TriggerAccessor>
		static void AddTriggerGroup(
			dmui::SettingsPage& a_page,
			std::string         a_groupId,
			std::string         a_groupLabel,
			std::string         a_desc,
			TriggerConfig       a_defaults,
			TriggerAccessor&&   a_trigAccessor)
		{
			dmui::SettingGroup grp{};
			grp.id = a_groupId;
			grp.label = std::move(a_groupLabel);

			auto enabledCheck = [a_trigAccessor]() {
				auto cfg = ConfigStore::GetSingleton().GetConfig();
				return a_trigAccessor(cfg)->enabled;
			};

			AddBoolSetting(
				grp,
				a_groupId + ".enabled",
				"Enable Trigger",
				std::move(a_desc),
				a_defaults.enabled,
				[a_trigAccessor](Config& a_c) { return &a_trigAccessor(a_c)->enabled; });

			AddBoolSetting(
				grp,
				a_groupId + ".ignoreCooldown",
				"Ignore Cooldown",
				"Bypass the global save cooldown timer when this event fires (3s anti-burst debounce still applies).",
				a_defaults.ignoreCooldown,
				[a_trigAccessor](Config& a_c) { return &a_trigAccessor(a_c)->ignoreCooldown; },
				false,
				enabledCheck);

			AddBoolSetting(
				grp,
				a_groupId + ".noResetCooldown",
				"Don't Reset Cooldown",
				"Allow this save without restarting the global cooldown countdown for subsequent triggers.",
				a_defaults.noResetCooldown,
				[a_trigAccessor](Config& a_c) { return &a_trigAccessor(a_c)->noResetCooldown; },
				false,
				enabledCheck);

			a_page.groups.push_back(std::move(grp));
		}

		static void AddActionRow(
			dmui::SettingGroup& a_grp,
			std::string         a_id,
			std::string         a_label,
			std::string         a_buttonLabel,
			std::string         a_desc,
			std::function<void()> a_fn)
		{
			dmui::SettingsActionRow act{};
			act.id = std::move(a_id);
			act.label = std::move(a_label);
			act.buttonLabel = std::move(a_buttonLabel);
			act.description = std::move(a_desc);
			act.activate = std::move(a_fn);
			const auto idx = a_grp.actionRows.size();
			a_grp.actionRows.push_back(std::move(act));
			a_grp.rows.push_back(dmui::SettingGroup::ActionIndex{ idx });
		}

		static void AddReadOnlyStatusRow(
			dmui::SettingGroup& a_grp,
			std::string         a_id,
			std::string         a_label,
			std::string         a_desc,
			std::function<std::string()> a_textFn)
		{
			dmui::SettingDescriptor s{};
			s.id = std::move(a_id);
			s.label = std::move(a_label);
			s.description = std::move(a_desc);
			s.applyTiming = dmui::SettingApplyTiming::kImmediate;
			s.showReset = false;
			s.control = dmui::ReadOnlySettingControl{
				.draw = [a_textFn = std::move(a_textFn)]() {
					const auto txt = a_textFn();
					dmui::ui::TextUnformatted(txt.c_str());
				}
			};
			const auto idx = a_grp.settings.size();
			a_grp.settings.push_back(std::move(s));
			a_grp.rows.push_back(dmui::SettingGroup::SettingIndex{ idx });
		}

		void BuildAndRegisterSettingsPages()
		{
			dmui::SettingsPage generalPage{};
			generalPage.filterOptions.showSearch = true;
			generalPage.filterOptions.showModifiedOnly = true;
			generalPage.actions.reset = []() {
				ConfigStore::GetSingleton().ResetDefaults();
				SaveManager::GetSingleton().ApplyVanillaAutosaveSettings();
			};

			dmui::SettingsPageNote topNote{};
			topNote.text = "Native F4SE rotating custom save manager (no ESP, no Papyrus, works in Survival Mode). Leaves vanilla autosaves untouched.";
			topNote.muted = true;
			generalPage.notes.push_back(std::move(topNote));

			// Group 1: Status & Manual Actions
			{
				dmui::SettingGroup grp{};
				grp.id = "status";
				grp.label = "Status & Actions";

				AddActionRow(
					grp,
					"status.saveNow",
					"Manual Rotating Save",
					"Queue Save Now",
					"Queues a save in the next rotating slot (writes cleanly 0.35s after you close DMUI/PauseMenu so the engine allows saving and captures a live world thumbnail; also bindable via DMUI Hotkeys).",
					[]() { SaveManager::GetSingleton().RequestManualSave(true, "UI Button"); });

				AddReadOnlyStatusRow(
					grp,
					"status.nextSlot",
					"Next Rotating Slot",
					"Next custom save filename, last save time, and cumulative save count.",
					[]() {
						const auto st = SaveManager::GetSingleton().GetStatus();
						if (st.lastSavedSlot.empty()) {
							return std::format("{} (0 saves this profile)", st.nextSlotName);
						}
						if (st.lastSaveDurationMs > 0.0) {
							return std::format("{} (last: {} via {} in {:.0f}ms, total: {})",
								st.nextSlotName, st.lastSavedSlot, st.lastTrigger, st.lastSaveDurationMs, st.totalSaves);
						}
						return std::format("{} (last: {} via {}, total: {})",
							st.nextSlotName, st.lastSavedSlot, st.lastTrigger, st.totalSaves);
					});

				AddReadOnlyStatusRow(
					grp,
					"status.runtime",
					"Live State & Pipeline",
					"Active combat / deferred queue / cooldown / vtable bridge state for Faster Saves + Faster Papyrus.",
					[]() {
						const auto st = SaveManager::GetSingleton().GetStatus();
						return std::format("{} | Cooldown: {:.0f}s | Periodic: {:.0f}s | Pending: {} | Bridge: {}",
							st.inGameplay ? (st.inCombat ? "In Combat" : "In Game") : "Main Menu",
							st.cooldownRemainingSec,
							st.periodicRemainingSec,
							st.hasPendingSave ? (st.pendingReason + " (on menu exit)") : "None",
							st.bridgeSummary);
					});

				generalPage.groups.push_back(std::move(grp));
			}

			// Group 2: General & Rotation
			{
				dmui::SettingGroup grp{};
				grp.id = "general";
				grp.label = "General & Slot Rotation";

				const Config defaults{};

				AddBoolSetting(
					grp,
					"general.enabled",
					"Enable Engine Save Manager",
					"Master toggle for automatic event and timer saves.",
					defaults.enabled,
					[](Config& c) { return &c.enabled; },
					true);

				// Save slot naming is intentionally locked to Autosave<slot> for native Load -> Select Character parsing.
				AddReadOnlyStatusRow(
					grp,
					"general.savePrefixInfo",
					"Save Slot Naming",
					"Locked to Autosave1..AutosaveN so Fallout 4's Load -> Select Character menu groups and prunes rotating saves cleanly.",
					[]() {
						const auto maxSlots = ConfigStore::GetSingleton().GetConfig().maxSlots;
						return std::format("Autosave1 .. Autosave{} (character-linked)", maxSlots);
					});

				// Max Slots
				{
					dmui::SettingDescriptor s{};
					s.id = "general.maxSlots";
					s.label = "Max Rotating Slots";
					s.description = "Number of distinct custom save files to cycle before overwriting the oldest slot (1-50).";
					s.applyTiming = dmui::SettingApplyTiming::kImmediate;
					dmui::SignedSettingControl ctrl{};
					ctrl.range = dmui::NumericSettingRange<std::int64_t>{ 1, 50 };
					ctrl.quantization = dmui::NumericQuantization<std::int64_t>{ 1, 1 };
					ctrl.format = "%lld";
					s.control = std::move(ctrl);
					s.defaultValue = defaults.maxSlots;
					s.binding = dmui::BindSetting(
						[]() { return ConfigStore::GetSingleton().GetConfig().maxSlots; },
						[](std::int64_t a_v) {
							std::int64_t res = 1;
							ConfigStore::GetSingleton().UpdateConfig([&](Config& c) {
								c.maxSlots = a_v;
								res = c.maxSlots;
							});
							return res;
						});
					s.isModified = [defaults]() {
						return ConfigStore::GetSingleton().GetConfig().maxSlots != defaults.maxSlots;
					};
					s.onEdit = [](const dmui::SettingEditEvent& a_ev) {
						if (a_ev.completed) {
							ConfigStore::GetSingleton().SaveConfig();
						}
					};
					const auto idx = grp.settings.size();
					grp.settings.push_back(std::move(s));
					grp.rows.push_back(dmui::SettingGroup::SettingIndex{ idx });
				}

				// Global Cooldown Minutes
				{
					dmui::SettingDescriptor s{};
					s.id = "general.cooldownMinutes";
					s.label = "Global Save Cooldown (Minutes)";
					s.description = "Minimum minutes between automatic saves unless a trigger enables Ignore Cooldown.";
					s.applyTiming = dmui::SettingApplyTiming::kImmediate;
					dmui::DoubleSettingControl ctrl{};
					ctrl.range = dmui::NumericSettingRange<double>{ 0.0, 60.0 };
					ctrl.quantization = dmui::NumericQuantization<double>{ 0.5, 0.0 };
					ctrl.format = "%.1f";
					s.control = std::move(ctrl);
					s.defaultValue = defaults.cooldownMinutes;
					s.binding = dmui::BindSetting(
						[]() { return ConfigStore::GetSingleton().GetConfig().cooldownMinutes; },
						[](double a_v) {
							double res = 0.0;
							ConfigStore::GetSingleton().UpdateConfig([&](Config& c) {
								c.cooldownMinutes = a_v;
								res = c.cooldownMinutes;
							});
							return res;
						});
					s.isModified = [defaults]() {
						return std::abs(ConfigStore::GetSingleton().GetConfig().cooldownMinutes - defaults.cooldownMinutes) > 1e-4;
					};
					s.onEdit = [](const dmui::SettingEditEvent& a_ev) {
						if (a_ev.completed) {
							ConfigStore::GetSingleton().SaveConfig();
						}
					};
					const auto idx = grp.settings.size();
					grp.settings.push_back(std::move(s));
					grp.rows.push_back(dmui::SettingGroup::SettingIndex{ idx });
				}

				AddBoolSetting(
					grp,
					"general.disableVanillaAutosaves",
					"Suppress Vanilla Autosaves (Runtime)",
					"Disables engine sleep/wait/travel/workshop/periodic autosaves in RAM without editing your disk INI files.",
					defaults.disableVanillaAutosaves,
					[](Config& c) { return &c.disableVanillaAutosaves; },
					true);

				AddBoolSetting(
					grp,
					"general.disableExitSaves",
					"Suppress Exit Saves (Runtime)",
					"Sets bSaveGameOnQuitToMainMenu=0 in RAM without editing your disk INI files. Pair with bSaveGameOnQuitToMainMenu=0 in Fallout4Custom.ini for belt-and-suspenders coverage.",
					defaults.disableExitSaves,
					[](Config& c) { return &c.disableExitSaves; },
					true);

				AddBoolSetting(
					grp,
					"general.blockInCombat",
					"Defer Saves During Combat",
					"Blocks automatic saves while the player is in combat and automatically saves once combat ends.",
					defaults.blockInCombat,
					[](Config& c) { return &c.blockInCombat; });

				AddBoolSetting(
					grp,
					"general.blockInBusyMenus",
					"Defer Saves in Busy Menus",
					"Defers saves while Dialogue, Lockpicking, Crafting, Containers, Terminal, or Pip-Boy menus are open.",
					defaults.blockInBusyMenus,
					[](Config& c) { return &c.blockInBusyMenus; });

				AddBoolSetting(
					grp,
					"general.showNotifications",
					"HUD Save Notifications",
					"Show a corner HUD message with slot name and trigger reason after saving.",
					defaults.showNotifications,
					[](Config& c) { return &c.showNotifications; });

				AddBoolSetting(
					grp,
					"general.manualResetsCooldown",
					"Manual Save Resets Cooldown",
					"Whether pressing the Manual Rotating Save hotkey/button restarts the global cooldown timer.",
					defaults.manualResetsCooldown,
					[](Config& c) { return &c.manualResetsCooldown; });

				generalPage.groups.push_back(std::move(grp));
			}

			// Group 3: Periodic Timer Fallback
			{
				dmui::SettingGroup grp{};
				grp.id = "periodic";
				grp.label = "Trigger: Periodic Timer Fallback";
				const Config defaults{};

				AddBoolSetting(
					grp,
					"periodic.enabled",
					"Enable Periodic Timer",
					"Real-time active-gameplay fallback save timer (pauses in Main Menu, Loading, and Pause menus).",
					defaults.periodic.enabled,
					[](Config& c) { return &c.periodic.enabled; });

				{
					dmui::SettingDescriptor s{};
					s.id = "periodic.intervalMinutes";
					s.label = "Periodic Interval (Minutes)";
					s.description = "Minutes of active gameplay before triggering a periodic rotating save (resets on any save).";
					s.applyTiming = dmui::SettingApplyTiming::kImmediate;
					dmui::DoubleSettingControl ctrl{};
					ctrl.range = dmui::NumericSettingRange<double>{ 1.0, 120.0 };
					ctrl.quantization = dmui::NumericQuantization<double>{ 1.0, 1.0 };
					ctrl.format = "%.0f";
					s.control = std::move(ctrl);
					s.defaultValue = defaults.periodicIntervalMinutes;
					s.isEnabled = []() { return ConfigStore::GetSingleton().GetConfig().periodic.enabled; };
					s.binding = dmui::BindSetting(
						[]() { return ConfigStore::GetSingleton().GetConfig().periodicIntervalMinutes; },
						[](double a_v) {
							double res = 10.0;
							ConfigStore::GetSingleton().UpdateConfig([&](Config& c) {
								c.periodicIntervalMinutes = a_v;
								res = c.periodicIntervalMinutes;
							});
							return res;
						});
					s.isModified = [defaults]() {
						return std::abs(ConfigStore::GetSingleton().GetConfig().periodicIntervalMinutes - defaults.periodicIntervalMinutes) > 1e-4;
					};
					s.onEdit = [](const dmui::SettingEditEvent& a_ev) {
						if (a_ev.completed) {
							ConfigStore::GetSingleton().SaveConfig();
						}
					};
					const auto idx = grp.settings.size();
					grp.settings.push_back(std::move(s));
					grp.rows.push_back(dmui::SettingGroup::SettingIndex{ idx });
				}

				AddBoolSetting(
					grp,
					"periodic.ignoreCooldown",
					"Ignore Cooldown",
					"Allow periodic fallback saves regardless of global cooldown.",
					defaults.periodic.ignoreCooldown,
					[](Config& c) { return &c.periodic.ignoreCooldown; },
					false,
					[]() { return ConfigStore::GetSingleton().GetConfig().periodic.enabled; });

				AddBoolSetting(
					grp,
					"periodic.noResetCooldown",
					"Don't Reset Cooldown",
					"Do not reset global cooldown after a periodic save.",
					defaults.periodic.noResetCooldown,
					[](Config& c) { return &c.periodic.noResetCooldown; },
					false,
					[]() { return ConfigStore::GetSingleton().GetConfig().periodic.enabled; });

				generalPage.groups.push_back(std::move(grp));
			}

			// Event Triggers
			const Config defaults{};
			AddTriggerGroup(generalPage, "combatEnd", "Trigger: Combat End",
				"Save when combat involving the player finishes and player is safely out of combat.",
				defaults.combatEnd, [](Config& c) { return &c.combatEnd; });

			AddTriggerGroup(generalPage, "workshopExit", "Trigger: Workshop Exit",
				"Save when exiting Settlement Workshop build mode.",
				defaults.workshopExit, [](Config& c) { return &c.workshopExit; });

			AddTriggerGroup(generalPage, "questComplete", "Trigger: Quest Completed",
				"Save once when any quest reaches Completed state.",
				defaults.questComplete, [](Config& c) { return &c.questComplete; });

			AddTriggerGroup(generalPage, "questStage", "Trigger: Quest Stage Change",
				"Save on intermediate quest stage progressions (higher save frequency).",
				defaults.questStage, [](Config& c) { return &c.questStage; });

			AddTriggerGroup(generalPage, "locationDiscovered", "Trigger: Location Discovered",
				"Save when discovering a new map marker location.",
				defaults.locationDiscovered, [](Config& c) { return &c.locationDiscovered; });

			AddTriggerGroup(generalPage, "locationCleared", "Trigger: Location Cleared",
				"Save when clearing a dungeon or location.",
				defaults.locationCleared, [](Config& c) { return &c.locationCleared; });

			AddTriggerGroup(generalPage, "sleepStop", "Trigger: Sleep Finished",
				"Save when finishing uninterrupted sleep (works in Survival Mode).",
				defaults.sleepStop, [](Config& c) { return &c.sleepStop; });

			AddTriggerGroup(generalPage, "waitStop", "Trigger: Wait Finished",
				"Save when finishing uninterrupted waiting.",
				defaults.waitStop, [](Config& c) { return &c.waitStop; });

			AddTriggerGroup(generalPage, "loadScreen", "Trigger: Load Screen Exit",
				"Save after cell transitions or fast travel load screens (ignores initial game load).",
				defaults.loadScreen, [](Config& c) { return &c.loadScreen; });

			(void)_client->AddSettingsPage(
				dmui::PageDescriptor{
					.id = "general",
					.displayName = "General & Triggers",
					.categoryId = nullptr,
					.summary = "Native rotating custom save manager & triggers",
					.sortKey = 0,
					.kind = DMUI_PAGE_KIND_SETTINGS,
					.iconName = "floppy-disk"
				},
				std::move(generalPage));
		}

		std::unique_ptr<dmui::Client>                _client;
		bool                                         _registered{ false };
		std::optional<DMUI_HotkeyActionHandle>       _hotkey;
		std::optional<DMUI_FrameObserverHandle>      _frameObserver;
	};
}
