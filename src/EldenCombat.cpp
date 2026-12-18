#include "EldenCombat.h"

#include "Attacks.h"

#include <Windows.h>
#include <detours.h>

namespace EldenCombat
{
	namespace
	{
		bool hooked{ false };

		// the swing sounds of all weapons (filled once at kDataLoaded, read only after "ready")
		std::unordered_set<const RE::BSISoundDescriptor*> swingSounds;
		std::atomic<bool>                                 ready{ false };
		const RE::BSISoundDescriptor*                     unarmedSound{ nullptr };

		// Elden Combat gets the sound's handle, then makes it follow the attacker, then plays it, on one thread: the
		// handle of the latest swing sound made on this thread
		thread_local std::uint32_t                 lastHandle{ RE::BSSoundHandle::kInvalidID };
		thread_local const RE::BSISoundDescriptor* lastSound{ nullptr };

		const RE::BSISoundDescriptor* SwingSoundOf(const RE::TESForm* a_held)
		{
			const auto weapon = a_held ? a_held->As<RE::TESObjectWEAP>() : nullptr;
			if (!weapon) {
				return unarmedSound;  // Elden Combat plays the unarmed swing for fists
			}
			return weapon->attackFailSound;
		}

		// the hands whose weapon swings with this sound: 1 right, 2 left, 0 both or neither (can't tell)
		std::uint8_t HandsOf(RE::Actor* a_actor, const RE::BSISoundDescriptor* a_sound)
		{
			const auto right = a_actor->GetEquippedObject(false);
			const auto weapon = right ? right->As<RE::TESObjectWEAP>() : nullptr;
			const bool twoHanded = weapon && (weapon->IsTwoHandedSword() || weapon->IsTwoHandedAxe());
			if (twoHanded) {
				return SwingSoundOf(right) == a_sound ? 1 : 0;
			}
			std::uint8_t hands = 0;
			if (SwingSoundOf(right) == a_sound) {
				hands |= 1;
			}
			if (SwingSoundOf(a_actor->GetEquippedObject(true)) == a_sound) {
				hands |= 2;
			}
			return hands == 3 ? 0 : hands;
		}

		// BSAudioManager::GetSoundHandle(handle, descriptor, flags)
		using GetSoundHandle_t = bool(RE::BSAudioManager*, RE::BSSoundHandle&, RE::BSISoundDescriptor*, std::uint32_t);
		GetSoundHandle_t* getSoundHandle{ nullptr };

		bool GetSoundHandle(RE::BSAudioManager* a_this, RE::BSSoundHandle& a_handle, RE::BSISoundDescriptor* a_sound, std::uint32_t a_flags)
		{
			const bool made = getSoundHandle(a_this, a_handle, a_sound, a_flags);
			if (made && a_sound && ready.load(std::memory_order_acquire) && swingSounds.contains(a_sound)) {
				lastHandle = a_handle.soundID;
				lastSound = a_sound;
			} else {
				lastHandle = RE::BSSoundHandle::kInvalidID;
			}
			return made;
		}

		// BSSoundHandle::SetObjectToFollow(node)
		using SetObjectToFollow_t = void(RE::BSSoundHandle*, RE::NiAVObject*);
		SetObjectToFollow_t* setObjectToFollow{ nullptr };

		void SetObjectToFollow(RE::BSSoundHandle* a_this, RE::NiAVObject* a_node)
		{
			setObjectToFollow(a_this, a_node);
			if (lastHandle == RE::BSSoundHandle::kInvalidID || !a_this || a_this->soundID != lastHandle || !a_node) {
				return;
			}
			const auto sound = lastSound;
			lastHandle = RE::BSSoundHandle::kInvalidID;
			// Elden Combat makes the swing follow the attacker's 3D, whose user data is the attacker
			const auto ref = a_node->GetUserData();
			const auto actor = ref ? ref->As<RE::Actor>() : nullptr;
			if (!actor || actor->Get3D() != a_node) {
				return;
			}
			Attacks::QueueEldenHit(actor->GetFormID(), HandsOf(actor, sound));
		}

		template <class T>
		bool Attach(T*& a_original, T* a_hook, REL::RelocationID a_id, const char* a_what)
		{
			a_original = reinterpret_cast<T*>(a_id.address());
			DetourTransactionBegin();
			DetourUpdateThread(GetCurrentThread());
			auto error = DetourAttach(reinterpret_cast<PVOID*>(&a_original), reinterpret_cast<PVOID>(a_hook));
			if (error == NO_ERROR) {
				error = DetourTransactionCommit();
			} else {
				DetourTransactionAbort();
			}
			if (error != NO_ERROR) {
				logs::error("Elden Combat found, but {} can't be hooked (Detours error {}): its attacks get no trails", a_what, error);
				return false;
			}
			return true;
		}
	}

	void Install()
	{
		if (!GetModuleHandleW(L"EldenCombat.dll")) {
			logs::info("Elden Combat is not loaded");
			return;
		}
		if (!Attach(getSoundHandle, &GetSoundHandle, REL::RelocationID(66404, 67666), "the sound handle call") ||
			!Attach(setObjectToFollow, &SetObjectToFollow, REL::RelocationID(66375, 67636), "the sound follow call")) {
			return;
		}
		hooked = true;
		logs::info("Elden Combat found: its hit windows are watched (its swing sounds)");
	}

	void OnDataLoaded()
	{
		if (!hooked) {
			return;
		}
		const auto data = RE::TESDataHandler::GetSingleton();
		if (!data) {
			return;
		}
		for (const auto weapon : data->GetFormArray<RE::TESObjectWEAP>()) {
			if (weapon && weapon->attackFailSound) {
				swingSounds.insert(weapon->attackFailSound);
			}
		}
		if (const auto unarmed = RE::TESForm::LookupByID<RE::TESObjectWEAP>(0x1F4)) {
			unarmedSound = unarmed->attackFailSound;
		}
		ready.store(true, std::memory_order_release);
		logs::info("Elden Combat: {} weapon swing sounds known", swingSounds.size());
	}
}
