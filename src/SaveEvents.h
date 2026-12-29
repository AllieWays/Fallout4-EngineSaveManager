#pragma once

#include <cstddef>
#include <cstdint>

namespace ESM::Events
{
	// All RVAs verified directly against Fallout4.exe 1.11.240.0 (AE).

	// 0x14052BF90 notify / 0x140530EE0 GetEventSource
	struct TESCombatEvent
	{
		RE::NiPointer<RE::TESObjectREFR> actor;        // 00
		RE::NiPointer<RE::TESObjectREFR> targetActor;  // 08
		std::uint32_t                    newState;     // 10 (0=NotInCombat, 1=InCombat, 2=Searching)
		std::uint32_t                    pad14;        // 14
	};
	static_assert(sizeof(TESCombatEvent) == 0x18);

	// 0x14052D5C0 notify / 0x140532190 GetEventSource
	struct TESLocationClearedEvent
	{
		const RE::BGSLocation* location;  // 00
	};
	static_assert(sizeof(TESLocationClearedEvent) == 0x08);

	// 0x14052E5E0 notify / 0x140533440 GetEventSource
	struct TESSleepStopEvent
	{
		bool                             interrupted;     // 00
		std::byte                        pad01[7];        // 01
		RE::NiPointer<RE::TESObjectREFR> sleepFurniture;  // 08
	};
	static_assert(sizeof(TESSleepStopEvent) == 0x10);

	// 0x14052EF70 notify / 0x140533D30 GetEventSource
	struct TESWaitStopEvent
	{
		bool interrupted;  // 00
	};
	static_assert(sizeof(TESWaitStopEvent) == 0x01);

	// 0x14052E790 notify / 0x1405336B0 GetEventSource
	struct TESQuestStageEvent
	{
		void*         unk00;   // 00
		void*         unk08;   // 08
		RE::TESFormID formID;  // 10
		std::uint32_t unk14;   // 14
		std::uint16_t stage;   // 18
		std::uint16_t pad1A;   // 1A
		std::uint32_t pad1C;   // 1C
	};
	static_assert(offsetof(TESQuestStageEvent, formID) == 0x10);
	static_assert(offsetof(TESQuestStageEvent, stage) == 0x18);

	// 0x140C52600 (__LocationDiscoveryMiscStatHandler::HandleEvent) / 0x140D926A0 GetEventSource
	struct BGSLocationDiscoveryEvent
	{
		std::byte unk00[0x14];  // 00
		bool      discovered;   // 14
	};
	static_assert(offsetof(BGSLocationDiscoveryEvent, discovered) == 0x14);

	template <class EventT, std::uintptr_t kOffset>
	[[nodiscard]] inline RE::BSTEventSource<EventT>* GetEventSourceAE()
	{
		using func_t = RE::BSTEventSource<EventT>* (*)();
		REL::Relocation<func_t> func{ REL::Offset(kOffset) };
		return func();
	}

	[[nodiscard]] inline auto* GetCombatEventSource()
	{
		return GetEventSourceAE<TESCombatEvent, 0x00530EE0>();
	}

	[[nodiscard]] inline auto* GetLocationClearedEventSource()
	{
		return GetEventSourceAE<TESLocationClearedEvent, 0x00532190>();
	}

	[[nodiscard]] inline auto* GetSleepStopEventSource()
	{
		return GetEventSourceAE<TESSleepStopEvent, 0x00533440>();
	}

	[[nodiscard]] inline auto* GetWaitStopEventSource()
	{
		return GetEventSourceAE<TESWaitStopEvent, 0x00533D30>();
	}

	[[nodiscard]] inline auto* GetQuestStageEventSource()
	{
		return GetEventSourceAE<TESQuestStageEvent, 0x005336B0>();
	}

	[[nodiscard]] inline auto* GetLocationDiscoveryEventSource()
	{
		return GetEventSourceAE<BGSLocationDiscoveryEvent, 0x00D926A0>();
	}

	// 0x140383BF0 RegisterSink / 0x1403A9CF0 GetEventSource
	[[nodiscard]] inline auto* GetWorkshopModeEventSource()
	{
		return GetEventSourceAE<RE::Workshop::WorkshopModeEvent, 0x003A9CF0>();
	}
}
