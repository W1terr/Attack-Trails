#include "Attacks.h"

namespace Attacks
{
	namespace
	{
		enum class Class : std::uint8_t
		{
			kNone,
			kPowerStart,   // a power attack starts
			kAttackStart,  // an attack starts (power or not)
			kSwing,        // weaponSwing / weaponLeftSwing: the blade starts its swing
			kPreHit,       // preHitFrame: shortly before the hit
			kHit,          // HitFrame: the hit
			kStop,         // the attack ends or is interrupted
			kPrecision,    // Collision_AttackStart / Collision_Start: the animation times its own hits (Precision annotations)
			kCollisionAdd,     // Collision_Add: a hit window opens
			kCollisionRemove,  // Collision_Remove / Collision_AttackEnd / Collision_Cancel: it closes
			kClipEdge,         // a framework's attack clip begins or ends (MCO / BFCO: its attack speed set at the start, recovery)
			kSoftStart,        // a framework's input or effect event: an attack is coming, but it says nothing about which
		};

		std::mutex                              lock;  // the queue
		std::unordered_map<RE::FormID, Signals> queued;

		// per actor: the hands whose swing events came since the last hit, and the hands of that hit (a hit with no
		// swing event of its own before it is the same weapons striking again)
		struct Swings
		{
			std::uint8_t pending{ 0 };
			std::uint8_t last{ 0 };
		};
		std::unordered_map<RE::FormID, Swings> swings;

		char Lower(char a_c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(a_c))); }

		std::string Lowered(std::string_view a_text)
		{
			std::string out(a_text);
			std::ranges::transform(out, out.begin(), Lower);
			return out;
		}

		bool Same(std::string_view a_a, std::string_view a_b)
		{
			return a_a.size() == a_b.size() && std::ranges::equal(a_a, a_b, [](char a, char b) { return Lower(a) == Lower(b); });
		}

		bool StartsWith(std::string_view a_text, std::string_view a_prefix)
		{
			return a_text.size() >= a_prefix.size() && Same(a_text.substr(0, a_prefix.size()), a_prefix);
		}

		bool Has(const std::string& a_lower, std::initializer_list<const char*> a_words)
		{
			return std::ranges::any_of(a_words, [&](const char* a_word) { return a_lower.find(a_word) != std::string::npos; });
		}

		// words that make an event an end, an exit or a recovery rather than a start
		bool IsEnding(const std::string& a_lower)
		{
			return Has(a_lower, { "stop", "end", "exit", "cancel", "out", "recover", "finish", "interrupt" });
		}

		// the text in "Name(...)" of a Precision payload ("Node(WEAPON)|Duration(0.3)|..."), lower case
		std::string Parameter(const std::string& a_lowerPayload, std::string_view a_name)
		{
			const auto at = a_lowerPayload.find(std::string(a_name) + "(");
			if (at == std::string::npos) {
				return {};
			}
			const auto from = at + a_name.size() + 1;
			const auto to = a_lowerPayload.find(')', from);
			return a_lowerPayload.substr(from, to == std::string::npos ? std::string::npos : to - from);
		}

		// the body part a Precision payload's Node() is: 1 the right hand or its weapon, 2 the left, 4 another (a kick, a
		// head butt); no node is the right weapon (Precision's default)
		std::uint8_t PartOf(const std::string& a_lowerPayload)
		{
			const auto node = Parameter(a_lowerPayload, "node");
			if (node.empty() || node == "weapon") {
				return 1;
			}
			if (node == "shield") {
				return 2;
			}
			const auto has = [&](const char* a_part) { return node.find(a_part) != std::string::npos; };
			if (has("[rhnd]") || has("r hand") || has("r finger") || has("[rlar]") || has("r forearm")) {
				return 1;
			}
			if (has("[lhnd]") || has("l hand") || has("l finger") || has("[llar]") || has("l forearm")) {
				return 2;
			}
			return 4;
		}

		Class Classify(std::string_view a_tag, std::string_view a_payload)
		{
			// MCO / BFCO attack clips set their attack speed and next attacks when they begin, and end with a recovery: the
			// marks between one attack and the next (two strikes inside one clip are one attack)
			if (Same(a_tag, "PIE") && !a_payload.empty()) {
				const auto payload = Lowered(a_payload);
				if (Has(payload, { "attackspeed", "nextattack", "nextpowerattack" })) {
					return Class::kClipEdge;
				}
			}
			if (Same(a_tag, "weaponSwing") || Same(a_tag, "weaponLeftSwing")) {
				return Class::kSwing;
			}
			if (Same(a_tag, "preHitFrame")) {
				return Class::kPreHit;
			}
			if (Same(a_tag, "HitFrame")) {
				return Class::kHit;
			}
			// Precision's annotations (MCO and newer animation packs carry them): the exact hit windows
			if (Same(a_tag, "Collision_AttackStart") || Same(a_tag, "Collision_Start")) {
				return Class::kPrecision;
			}
			if (Same(a_tag, "Collision_Add")) {
				return Class::kCollisionAdd;
			}
			if (Same(a_tag, "Collision_Remove") || Same(a_tag, "Collision_AttackEnd") || Same(a_tag, "Collision_Cancel")) {
				return Class::kCollisionRemove;
			}
			if (Same(a_tag, "attackStop") || Same(a_tag, "staggerStart") || Same(a_tag, "recoilStart") || Same(a_tag, "recoilLargeStart") ||
				Same(a_tag, "blockStart") || Same(a_tag, "weaponSheathe") || Same(a_tag, "bleedOutStart") || Same(a_tag, "Ragdoll")) {
				return Class::kStop;
			}
			// vanilla power attacks: attackPowerStartForward, ...InPlace, ...Left, ...Right, ...Backward, _Sprint,
			// ...DualWield, ...LeftHand
			if (StartsWith(a_tag, "attackPowerStart")) {
				return Class::kPowerStart;
			}
			const auto lower = Lowered(a_tag);
			if (Has(lower, { "recovery", "rcovery" })) {
				return Class::kClipEdge;  // MCO_Recovery, BFCO_DIY_recovery (BFCO's own dual wield clips spell it "Rcovery")
			}
			// What the NEXT attack may be: BFCO puts "BFCO_NextIsAttackN" and "BFCO_NextIsPowerAttackN" at the very
			// start of every attack clip, normal ones too (the combo that may follow), so they mark a clip's start and
			// say nothing about the attack running.
			if (Has(lower, { "next" }) && Has(lower, { "attack" })) {
				return Class::kClipEdge;
			}
			// BFCO's state variables ("BFCO_IsPowerAttacking", "BFCO_bAttackStartReady") are no events
			if (StartsWith(lower, "bfco_is") || StartsWith(lower, "bfco_b")) {
				return Class::kNone;
			}
			// BFCO's input events (BFCOAttackstart_0 when the button goes down, _1 when it comes up, even in the middle of
			// a power attack), its player / NPC attack triggers and its effect event: an attack is coming. The attack
			// itself shows with the clip's own events (ADTF_Reapply_attackStart / ..._attackPowerStart... on entering
			// it), so these never restart one.
			if (StartsWith(lower, "bfco") && Has(lower, { "attackstart", "attacknorstart" })) {
				return Class::kSoftStart;
			}
			// frameworks name their own: "MCO_PowerAttack...", "BFCO_PowerAttack...", "PowerAttack_Start...",
			// "SCAR_AttackPower...", "ADTF_Reapply_attackPowerStart..." (BFCO's clips), heavy attacks of For Honor style
			// combat; ends and exits don't start one
			if (Has(lower, { "powerattack", "power_attack", "attackpower", "attack_power", "pwrattack", "powerstrike", "heavyattack", "heavy_attack" })) {
				return IsEnding(lower) ? Class::kNone : Class::kPowerStart;
			}
			if (StartsWith(a_tag, "attackStart") || (Has(lower, { "attackstart", "attack_start", "attackinitiate" }) && !IsEnding(lower))) {
				return Class::kAttackStart;
			}
			return Class::kNone;
		}

		class EventSink : public RE::BSTEventSink<RE::BSAnimationGraphEvent>
		{
		public:
			static EventSink* GetSingleton()
			{
				static EventSink sink;
				return &sink;
			}

			RE::BSEventNotifyControl ProcessEvent(const RE::BSAnimationGraphEvent* a_event, RE::BSTEventSource<RE::BSAnimationGraphEvent>*) override
			{
				if (!a_event || !a_event->holder || !a_event->tag.c_str()) {
					return RE::BSEventNotifyControl::kContinue;
				}
				const std::string_view tag(a_event->tag.c_str());
				const auto             kind = Classify(tag, a_event->payload.c_str() ? std::string_view(a_event->payload.c_str()) : std::string_view{});
				if (kind == Class::kNone) {
					return RE::BSEventNotifyControl::kContinue;
				}
				std::scoped_lock guard(lock);
				const auto       id = a_event->holder->GetFormID();
				auto&            s = queued[id];
				auto&            sw = swings[id];
				switch (kind) {
				case Class::kPowerStart:
					s.powerStart = true;
					s.attackStart = true;
					sw = {};
					break;
				case Class::kAttackStart:
					s.attackStart = true;
					sw = {};
					break;
				case Class::kSoftStart:
					s.softStart = true;
					break;
				case Class::kSwing:
					{
						const bool left = Same(tag, "weaponLeftSwing");
						s.swing = true;
						(left ? s.swingLeft : s.swingRight) = true;
						sw.pending |= left ? 2 : 1;
						break;
					}
				case Class::kPreHit:
					s.preHit = true;
					break;
				case Class::kHit:
					// the hit is the weapons' whose swings came before it (BFCO's dual wield clips: weaponSwing, HitFrame,
					// weaponLeftSwing, HitFrame = the right strikes, then the left)
					s.hit = true;
					sw.last = sw.pending ? sw.pending : sw.last;
					sw.pending = 0;
					s.hitHands |= sw.last;
					break;
				case Class::kStop:
					s.stop = true;
					sw = {};
					break;
				case Class::kPrecision:
					s.precision = true;
					break;
				case Class::kCollisionAdd:
					{
						// the part the hit window is on: the right weapon (or fist), the left one (SHIELD, left fist), else a kick
						const auto payload = Lowered(a_event->payload.c_str() ? a_event->payload.c_str() : "");
						s.precision = true;
						s.collisionAdd |= PartOf(payload);
						if (const auto duration = Parameter(payload, "duration"); !duration.empty()) {
							try {
								s.collisionDuration = std::max(s.collisionDuration, std::stof(duration));
							} catch (const std::exception&) {
							}
						}
						break;
					}
				case Class::kCollisionRemove:
					{
						// Collision_Remove closes its node's window; Collision_AttackEnd / Collision_Cancel all of them
						const auto payload = Lowered(a_event->payload.c_str() ? a_event->payload.c_str() : "");
						s.collisionRemove = true;
						s.collisionRemoved |= Same(tag, "Collision_Remove") && !Parameter(payload, "node").empty() ? PartOf(payload) : 0xFF;
						break;
					}
				case Class::kClipEdge:
					s.clipEdge = true;
					if (!sw.pending) {
						sw.last = 0;  // a new clip: its first hit isn't the last clip's weapons again
					}
					break;
				default:
					break;
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};
	}

	bool Watch(RE::Actor* a_actor)
	{
		if (!a_actor) {
			return false;
		}
		// removed first, so a graph never gets the sink twice
		a_actor->RemoveAnimationGraphEventSink(EventSink::GetSingleton());
		return a_actor->AddAnimationGraphEventSink(EventSink::GetSingleton());
	}

	void Unwatch(RE::Actor* a_actor)
	{
		if (!a_actor) {
			return;
		}
		a_actor->RemoveAnimationGraphEventSink(EventSink::GetSingleton());
		std::scoped_lock guard(lock);
		queued.erase(a_actor->GetFormID());
		swings.erase(a_actor->GetFormID());
	}

	void QueueEldenHit(RE::FormID a_actor, std::uint8_t a_hands)
	{
		std::scoped_lock guard(lock);
		auto&            s = queued[a_actor];
		s.eldenHit = true;
		s.eldenHands |= a_hands;
	}

	Signals Take(RE::FormID a_actor)
	{
		std::scoped_lock guard(lock);
		const auto       it = queued.find(a_actor);
		if (it == queued.end()) {
			return {};
		}
		const auto out = it->second;
		queued.erase(it);
		return out;
	}

	void Clear()
	{
		std::scoped_lock guard(lock);
		queued.clear();
		swings.clear();
	}
}
