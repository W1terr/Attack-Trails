#pragma once

// Elden Combat (EldenCombat.dll: "Elden Combat Definitive" and its fork "Skyrim - AIO Elden Combat") plays its attacks
// itself: it poses the skeleton from its own clips, sends no animation events and leaves the game's attack state alone.
// What it does at the start of every hit window of its clips, for the player and the enemies it animates, is play the
// weapon's swing sound (the weapon's "attack fail" sound, the unarmed one for fists) on the attacker. That sound is
// watched here and reported to Attacks as the hit window opening.
namespace EldenCombat
{
	// hooks the sound calls when Elden Combat is loaded (at kPostLoad: every plugin's DLL is loaded by then)
	void Install();

	// the weapons' swing sounds become known (at kDataLoaded)
	void OnDataLoaded();
}
