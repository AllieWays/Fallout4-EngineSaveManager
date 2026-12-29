#pragma once

#include <atomic>
#include <cstdint>
#include <string_view>
#include <vector>

#include <RE/VTABLE_IDs.h>

#ifndef WIN32_LEAN_AND_MEAN
#	define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include <Windows.h>

namespace ESM
{
	// Forward-compatible runtime vtable coordinator for FastSavingFallout.dll ("Faster Saves" v1.1.0+) +
	// OpenPapyrusF4.dll ("Faster Papyrus" v1.0.3+).
	//
	// Root cause of the upstream collision:
	//   F4SE loads plugins alphabetically:
	//     1. [E] EngineSaveManager.dll
	//     2. [F] FastSavingFallout.dll  -> validates vt2[1] points into Fallout4.exe .text, then hooks
	//                                      IVMSaveLoadInterface::SaveGame (vt2[1]), saving vanilla ptr
	//     3. [O] OpenPapyrusF4.dll      -> hooks IVMSaveLoadInterface::SaveGame (vt2[1]), saving FastSave ptr
	//
	//   On save #2+, FastSavingFallout::AsyncVMSerializer::OnPreSave (kPreSaveGame) freezes GameVM and spawns a
	//   background OS thread calling its saved g_origSaveGame (raw vanilla VirtualMachine::SaveGame), completely
	//   bypassing OpenPapyrusF4::Hook_SaveGame (CloseUpdateWindow + TaskletManager::StopExecution + PrepareForSave).
	//   Moments later, the main thread enters vt2[1] -> OpenPapyrusF4::Hook_SaveGame and runs PrepareForSave()
	//   (mutating vm_->stacksToSuspend under SuspendQueueLock) CONCURRENTLY with FastSave's bg-thread walking
	//   vm_->stacksToSuspend, corrupting/dropping suspended Papyrus timers & polls and deadlocking on save.
	//
	// Forward-compatible zero-offset fix (compatible with FastSavingFallout v1.1.0's .text check):
	//   1. At F4SEPlugin_Load ([E], before [F] or [O] loads), read and record pVanillaSaveGame from vt2[1]
	//      WITHOUT modifying vt2[1]. FastSavingFallout ([F]) sees untouched Fallout4.exe .text, passes its
	//      validation check, installs DetourSaveGame at vt2[1], and stores pVanillaSaveGame in its .data.
	//      OpenPapyrusF4 ([O]) then installs Hook_SaveGame at vt2[1] and stores pFastSaveDetour in its .data.
	//   2. At kPostLoad (after all F4SE plugins load), if both FastSavingFallout.dll and OpenPapyrusF4.dll are
	//      present and vt2[1] resides in OpenPapyrusF4's .text (pOpenPapyrusHook), locate:
	//        - the unique pointer in OpenPapyrusF4's writable .data targeting FastSavingFallout .text (pFastSaveDetour)
	//        - the unique pointer in FastSavingFallout's writable .data holding exact value pVanillaSaveGame
	//      and re-wire:
	//        OpenPapyrus::origSaveGame  = pVanillaSaveGame
	//        FastSave::g_origSaveGame   = pOpenPapyrusHook
	//        vt2[1]                     = pFastSaveDetour
	//   Now both synchronous pass-through saves (Save #1) and background-thread async VM saves (Save #2+) invoke
	//   OpenPapyrusF4::Hook_SaveGame exactly once around vanilla VirtualMachine::SaveGame, with zero hardcoded RVAs.
	class SaveCoordinator final
	{
	public:
		using SaveGameFn = bool (*)(void* a_iface, void* a_storage, const void* a_handleRW, bool a_flag);

		enum class BridgeState
		{
			kUninitialized,
			kStandbySingleOrVanilla,
			kActiveRechained,
			kFallbackSafety
		};

		static SaveCoordinator& GetSingleton() noexcept
		{
			static SaveCoordinator instance;
			return instance;
		}

		void RecordVanillaSaveGame() noexcept
		{
			if (_earlyRecorded.exchange(true)) {
				return;
			}

			REL::Relocation<std::uintptr_t> vt2{ RE::VTABLE::BSScript__Internal__VirtualMachine[2] };
			auto* const                     slotAddr = reinterpret_cast<std::uintptr_t*>(vt2.address() + sizeof(std::uintptr_t));
			const std::uintptr_t            currentTarget = *slotAddr;

			const HMODULE exeMod = GetModuleHandleW(nullptr);
			if (!exeMod || !IsAddressInExecutableSection(exeMod, currentTarget)) {
				REX::WARN("EngineSaveManager: IVMSaveLoadInterface::SaveGame slot (0x{:X} -> 0x{:X}) not in Fallout4.exe .text; skipping SaveCoordinator"sv,
					reinterpret_cast<std::uintptr_t>(slotAddr), currentTarget);
				_state.store(BridgeState::kFallbackSafety, std::memory_order_release);
				return;
			}

			_vtableSlotAddr = slotAddr;
			_vanillaSaveGame = currentTarget;
			_state.store(BridgeState::kStandbySingleOrVanilla, std::memory_order_release);
			REX::INFO("EngineSaveManager: recorded vanilla IVMSaveLoadInterface::SaveGame (slot=0x{:X}, vanilla=0x{:X})"sv,
				reinterpret_cast<std::uintptr_t>(slotAddr), currentTarget);
		}

		void FinalizeChainPostLoad() noexcept
		{
			if (_postLoadFinalized.exchange(true)) {
				return;
			}
			if (!_vtableSlotAddr || !_vanillaSaveGame) {
				return;
			}

			const HMODULE fastSaveMod = GetModuleHandleW(L"FastSavingFallout.dll");
			const HMODULE openPapyrusMod = GetModuleHandleW(L"OpenPapyrusF4.dll");
			if (!fastSaveMod || !openPapyrusMod) {
				REX::INFO("EngineSaveManager: SaveCoordinator standby (FastSavingFallout={}, OpenPapyrusF4={})"sv,
					fastSaveMod != nullptr, openPapyrusMod != nullptr);
				return;
			}

			const std::uintptr_t currentSlotTarget = *_vtableSlotAddr;
			if (!IsAddressInExecutableSection(openPapyrusMod, currentSlotTarget)) {
				REX::INFO("EngineSaveManager: vt2[1] (0x{:X}) is not in OpenPapyrusF4.dll; leaving chain untouched"sv,
					currentSlotTarget);
				return;
			}

			const auto openPapyrusMatches = FindWritablePointersToModuleCode(openPapyrusMod, fastSaveMod);
			if (openPapyrusMatches.size() != 1) {
				REX::WARN("EngineSaveManager: expected 1 FastSavingFallout code pointer in OpenPapyrusF4 .data, found {} (AsyncVMSerializer may be disabled); leaving chain untouched"sv,
					openPapyrusMatches.size());
				_state.store(BridgeState::kFallbackSafety, std::memory_order_release);
				return;
			}

			const auto fastSaveMatches = FindWritableExactPointer(fastSaveMod, _vanillaSaveGame);
			if (fastSaveMatches.size() != 1) {
				REX::WARN("EngineSaveManager: expected 1 vanilla SaveGame pointer (0x{:X}) in FastSavingFallout .data, found {}; leaving chain untouched"sv,
					_vanillaSaveGame, fastSaveMatches.size());
				_state.store(BridgeState::kFallbackSafety, std::memory_order_release);
				return;
			}

			auto* const          openPapyrusOrigSlot = openPapyrusMatches[0];
			auto* const          fastSaveOrigSlot = fastSaveMatches[0];
			const std::uintptr_t fastSaveDetourAddr = *openPapyrusOrigSlot;
			const std::uintptr_t openPapyrusHookAddr = currentSlotTarget;

			// Re-wire chain:
			//   1. OpenPapyrus::origSaveGame = pVanillaSaveGame
			//   2. FastSave::g_origSaveGame  = OpenPapyrus::Hook_SaveGame
			//   3. vt2[1]                    = FastSave::DetourSaveGame
			REL::safe_write(reinterpret_cast<std::uintptr_t>(openPapyrusOrigSlot), _vanillaSaveGame);
			REL::safe_write(reinterpret_cast<std::uintptr_t>(fastSaveOrigSlot), openPapyrusHookAddr);
			REL::safe_write(reinterpret_cast<std::uintptr_t>(_vtableSlotAddr), fastSaveDetourAddr);

			_state.store(BridgeState::kActiveRechained, std::memory_order_release);
			REX::INFO(
				"EngineSaveManager: SaveCoordinator active — re-chained vt2[1] -> FastSavingFallout (0x{:X}) -> OpenPapyrusF4 (0x{:X}) -> Vanilla (0x{:X})"sv,
				fastSaveDetourAddr,
				openPapyrusHookAddr,
				_vanillaSaveGame);
		}

		[[nodiscard]] BridgeState GetState() const noexcept
		{
			return _state.load(std::memory_order_acquire);
		}

		[[nodiscard]] std::string_view GetStateSummary() const noexcept
		{
			switch (GetState()) {
			case BridgeState::kActiveRechained:
				return "Faster Saves + Faster Papyrus (Synced)"sv;
			case BridgeState::kStandbySingleOrVanilla:
				return "Direct / Single Hook"sv;
			case BridgeState::kFallbackSafety:
				return "Fallback Pass-Through"sv;
			case BridgeState::kUninitialized:
			default:
				return "Uninitialized"sv;
			}
		}

	private:
		SaveCoordinator() = default;

		[[nodiscard]] static const IMAGE_NT_HEADERS* GetNtHeaders(HMODULE a_mod) noexcept
		{
			if (!a_mod) {
				return nullptr;
			}
			const auto* base = reinterpret_cast<const std::uint8_t*>(a_mod);
			const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
			if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
				return nullptr;
			}
			const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
			if (nt->Signature != IMAGE_NT_SIGNATURE) {
				return nullptr;
			}
			return nt;
		}

		[[nodiscard]] static bool IsAddressInExecutableSection(HMODULE a_mod, std::uintptr_t a_addr) noexcept
		{
			const auto* nt = GetNtHeaders(a_mod);
			if (!nt) {
				return false;
			}
			const auto  base = reinterpret_cast<std::uintptr_t>(a_mod);
			const auto* sec = IMAGE_FIRST_SECTION(nt);
			for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
				if ((sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) {
					continue;
				}
				const std::uintptr_t start = base + sec->VirtualAddress;
				const std::uintptr_t size = sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData;
				if (a_addr >= start && a_addr < start + size) {
					return true;
				}
			}
			return false;
		}

		[[nodiscard]] static std::vector<std::uintptr_t*> FindWritablePointersToModuleCode(
			HMODULE a_scannerMod,
			HMODULE a_targetCodeMod)
		{
			std::vector<std::uintptr_t*> results;
			const auto*                  nt = GetNtHeaders(a_scannerMod);
			if (!nt) {
				return results;
			}
			const auto  base = reinterpret_cast<std::uintptr_t>(a_scannerMod);
			const auto* sec = IMAGE_FIRST_SECTION(nt);
			for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
				const bool isWritable = (sec->Characteristics & IMAGE_SCN_MEM_WRITE) != 0;
				const bool isExec = (sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
				if (!isWritable || isExec) {
					continue;
				}
				const std::uintptr_t start = base + sec->VirtualAddress;
				const std::uintptr_t size = sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData;
				if (size < sizeof(std::uintptr_t)) {
					continue;
				}
				const std::uintptr_t end = start + size - sizeof(std::uintptr_t);
				for (std::uintptr_t p = (start + 7ULL) & ~7ULL; p <= end; p += sizeof(std::uintptr_t)) {
					auto* const          slot = reinterpret_cast<std::uintptr_t*>(p);
					const std::uintptr_t val = *slot;
					if (IsAddressInExecutableSection(a_targetCodeMod, val)) {
						results.push_back(slot);
					}
				}
			}
			return results;
		}

		[[nodiscard]] static std::vector<std::uintptr_t*> FindWritableExactPointer(
			HMODULE        a_scannerMod,
			std::uintptr_t a_targetAddr)
		{
			std::vector<std::uintptr_t*> results;
			const auto*                  nt = GetNtHeaders(a_scannerMod);
			if (!nt) {
				return results;
			}
			const auto  base = reinterpret_cast<std::uintptr_t>(a_scannerMod);
			const auto* sec = IMAGE_FIRST_SECTION(nt);
			for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
				const bool isWritable = (sec->Characteristics & IMAGE_SCN_MEM_WRITE) != 0;
				const bool isExec = (sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
				if (!isWritable || isExec) {
					continue;
				}
				const std::uintptr_t start = base + sec->VirtualAddress;
				const std::uintptr_t size = sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData;
				if (size < sizeof(std::uintptr_t)) {
					continue;
				}
				const std::uintptr_t end = start + size - sizeof(std::uintptr_t);
				for (std::uintptr_t p = (start + 7ULL) & ~7ULL; p <= end; p += sizeof(std::uintptr_t)) {
					auto* const slot = reinterpret_cast<std::uintptr_t*>(p);
					if (*slot == a_targetAddr) {
						results.push_back(slot);
					}
				}
			}
			return results;
		}

		std::atomic<bool>        _earlyRecorded{ false };
		std::atomic<bool>        _postLoadFinalized{ false };
		std::atomic<BridgeState> _state{ BridgeState::kUninitialized };
		std::uintptr_t*          _vtableSlotAddr{ nullptr };
		std::uintptr_t           _vanillaSaveGame{ 0 };
	};
}
