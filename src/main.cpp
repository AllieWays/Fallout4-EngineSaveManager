#include "Config.h"
#include "SaveCoordinator.h"
#include "SaveManager.h"
#include "DMUIIntegration.h"

namespace
{
	void MessageHandler(F4SE::MessagingInterface::Message* a_msg)
	{
		if (!a_msg) {
			return;
		}

		switch (a_msg->type) {
		case F4SE::MessagingInterface::kPostLoad:
			ESM::SaveCoordinator::GetSingleton().FinalizeChainPostLoad();
			break;

		case F4SE::MessagingInterface::kPostPostLoad:
			ESM::SaveCoordinator::GetSingleton().FinalizeChainPostLoad();
			ESM::ConfigStore::GetSingleton().Load();
			ESM::UI::Controller::GetSingleton().Register();
			break;

		case F4SE::MessagingInterface::kGameLoaded:
			ESM::ConfigStore::GetSingleton().Load();
			ESM::SaveManager::GetSingleton().OnGameLoaded();
			ESM::UI::Controller::GetSingleton().Register();
			break;

		case F4SE::MessagingInterface::kPreLoadGame:
			ESM::SaveManager::GetSingleton().OnPreLoadOrNewGame(false);
			break;

		case F4SE::MessagingInterface::kPostLoadGame:
			ESM::SaveManager::GetSingleton().OnPostLoadGame();
			break;

		case F4SE::MessagingInterface::kNewGame:
			ESM::SaveManager::GetSingleton().OnPreLoadOrNewGame(true);
			ESM::SaveManager::GetSingleton().ApplyVanillaAutosaveSettings();
			break;

		default:
			break;
		}
	}
}

WIO_PLUGIN_VERSION("AllieWays_EngineSaveManager", "AllieWays", 1, 2, 0);

F4SE_PLUGIN_LOAD(const F4SE::LoadInterface* a_f4se)
{
	if (!WIO::Init(a_f4se, "AllieWays_EngineSaveManager"sv)) {
		return false;
	}

	REX::INFO("AllieWays_EngineSaveManager v1.2.0 loaded [main_tid={}]"sv, GetCurrentThreadId());
	ESM::SaveCoordinator::GetSingleton().RecordVanillaSaveGame();
	ESM::SaveManager::GetSingleton().InstallMainThreadHook();

	if (const auto messaging = F4SE::GetMessagingInterface(); messaging) {
		messaging->RegisterListener(MessageHandler);
	}

	return true;
}
