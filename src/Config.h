#pragma once

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>

#include <glaze/glaze.hpp>

namespace ESM
{
	struct TriggerConfig
	{
		bool enabled{ false };
		bool ignoreCooldown{ false };
		bool noResetCooldown{ false };
	};

	struct Config
	{
		bool          enabled{ true };
		std::string   savePrefix{ "ESM_Auto" };
		std::int64_t  maxSlots{ 5 };
		double        cooldownMinutes{ 1.0 };
		bool          disableVanillaAutosaves{ true };
		bool          disableExitSaves{ true };
		bool          blockInCombat{ true };
		bool          blockInBusyMenus{ true };
		bool          showNotifications{ true };
		bool          manualResetsCooldown{ false };
		double        periodicIntervalMinutes{ 10.0 };

		TriggerConfig combatEnd{ true, false, false };
		TriggerConfig workshopExit{ true, true, false };
		TriggerConfig questComplete{ true, true, false };
		TriggerConfig questStage{ false, false, false };
		TriggerConfig locationDiscovered{ true, true, false };
		TriggerConfig locationCleared{ true, true, false };
		TriggerConfig sleepStop{ true, true, false };
		TriggerConfig waitStop{ false, false, false };
		TriggerConfig loadScreen{ true, false, false };
		TriggerConfig periodic{ true, false, false };
	};

	struct PersistState
	{
		std::int64_t nextSlot{ 1 };
		std::uint64_t totalSaves{ 0 };
		std::string lastSavedSlot{};
		std::string lastTrigger{};
	};

	[[nodiscard]] inline std::string SanitizeSavePrefix(std::string_view a_raw)
	{
		std::string out;
		out.reserve(a_raw.size());
		for (const unsigned char ch : a_raw) {
			if (std::isalnum(ch) || ch == '_' || ch == '-') {
				out.push_back(static_cast<char>(ch));
			} else if (ch == ' ') {
				out.push_back('_');
			}
			if (out.size() >= 32) {
				break;
			}
		}
		if (out.empty()) {
			return "ESM_Auto";
		}
		return out;
	}

	inline void SanitizeConfig(Config& a_cfg)
	{
		a_cfg.savePrefix = SanitizeSavePrefix(a_cfg.savePrefix);
		a_cfg.maxSlots = std::clamp<std::int64_t>(a_cfg.maxSlots, 1, 50);
		a_cfg.cooldownMinutes = std::clamp(a_cfg.cooldownMinutes, 0.0, 60.0);
		a_cfg.periodicIntervalMinutes = std::clamp(a_cfg.periodicIntervalMinutes, 1.0, 120.0);
	}

	class ConfigStore
	{
	public:
		static ConfigStore& GetSingleton()
		{
			static ConfigStore instance;
			return instance;
		}

		void SetPluginPaths()
		{
			std::scoped_lock lock(_mutex);
			_configPath = std::filesystem::path("Data/F4SE/Plugins/EngineSaveManager.json");
			_statePath = std::filesystem::path("Data/F4SE/Plugins/EngineSaveManager.state.json");
		}

		void Load()
		{
			SetPluginPaths();
			std::scoped_lock lock(_mutex);

			if (std::filesystem::exists(_configPath)) {
				std::ifstream in(_configPath, std::ios::binary);
				if (in) {
					std::ostringstream ss;
					ss << in.rdbuf();
					const auto text = ss.str();
					Config loaded{};
					if (!glz::read_json(loaded, text)) {
						SanitizeConfig(loaded);
						_config = std::move(loaded);
						REX::INFO("EngineSaveManager: loaded config from {}"sv, _configPath.string());
					} else {
						REX::WARN("EngineSaveManager: failed to parse {}, using defaults"sv, _configPath.string());
						SanitizeConfig(_config);
					}
				}
			} else {
				SanitizeConfig(_config);
				SaveConfigLocked();
			}

			if (std::filesystem::exists(_statePath)) {
				std::ifstream in(_statePath, std::ios::binary);
				if (in) {
					std::ostringstream ss;
					ss << in.rdbuf();
					PersistState loadedState{};
					if (!glz::read_json(loadedState, ss.str())) {
						_state = std::move(loadedState);
						_state.nextSlot = std::clamp<std::int64_t>(_state.nextSlot, 1, _config.maxSlots);
					}
				}
			}
		}

		void SaveConfig()
		{
			std::scoped_lock lock(_mutex);
			SanitizeConfig(_config);
			SaveConfigLocked();
		}

		void ResetDefaults()
		{
			std::scoped_lock lock(_mutex);
			_config = Config{};
			SanitizeConfig(_config);
			SaveConfigLocked();
		}

		void SaveState()
		{
			std::scoped_lock lock(_mutex);
			SaveStateLocked();
		}

		[[nodiscard]] Config GetConfig() const
		{
			std::scoped_lock lock(_mutex);
			return _config;
		}

		template <class Fn>
		void UpdateConfig(Fn&& a_fn, bool a_persist = false)
		{
			std::scoped_lock lock(_mutex);
			a_fn(_config);
			SanitizeConfig(_config);
			if (_state.nextSlot > _config.maxSlots || _state.nextSlot < 1) {
				_state.nextSlot = 1;
			}
			if (a_persist) {
				SaveConfigLocked();
			}
		}

		[[nodiscard]] PersistState GetState() const
		{
			std::scoped_lock lock(_mutex);
			return _state;
		}

		[[nodiscard]] std::int64_t PeekSlotNumber() const
		{
			std::scoped_lock lock(_mutex);
			return std::clamp<std::int64_t>(_state.nextSlot, 1, _config.maxSlots);
		}

		void RecordSaveSuccess(std::string_view a_slotName, std::string_view a_triggerName)
		{
			std::scoped_lock lock(_mutex);
			const auto cur = std::clamp<std::int64_t>(_state.nextSlot, 1, _config.maxSlots);
			_state.nextSlot = (cur % _config.maxSlots) + 1;
			++_state.totalSaves;
			_state.lastSavedSlot = std::string(a_slotName);
			_state.lastTrigger = std::string(a_triggerName);
			SaveStateLocked();
		}

	private:
		void SaveConfigLocked() const
		{
			std::error_code ec;
			std::filesystem::create_directories(_configPath.parent_path(), ec);
			std::string jsonOut;
			(void)glz::write_json(_config, jsonOut);
			const auto pretty = glz::prettify_json(jsonOut);
			std::ofstream out(_configPath, std::ios::binary | std::ios::trunc);
			if (out) {
				out.write(pretty.data(), static_cast<std::streamsize>(pretty.size()));
			}
		}

		void SaveStateLocked() const
		{
			std::error_code ec;
			std::filesystem::create_directories(_statePath.parent_path(), ec);
			std::string jsonOut;
			(void)glz::write_json(_state, jsonOut);
			const auto pretty = glz::prettify_json(jsonOut);
			std::ofstream out(_statePath, std::ios::binary | std::ios::trunc);
			if (out) {
				out.write(pretty.data(), static_cast<std::streamsize>(pretty.size()));
			}
		}

		mutable std::mutex    _mutex;
		Config                _config{};
		PersistState          _state{};
		std::filesystem::path _configPath{ "Data/F4SE/Plugins/EngineSaveManager.json" };
		std::filesystem::path _statePath{ "Data/F4SE/Plugins/EngineSaveManager.state.json" };
	};
}
