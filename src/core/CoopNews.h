// What a player's game tells the others of the room (CoopTrade::Session::news): a Pokemon
// caught, one evolved, an egg hatched, a badge won.  Read from the Pokedex's "caught" flags and
// the party, a few times a second, by the emulators whose game has no news of its own (DS).
// Shared by the emulators (dev/mods/sync.sh); the 3DS has its own copy of these rules
// (UsumNews, usum_coop.cpp), with the Pokedex found there.
#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "CoopNames.h"
#include "CoopTrade.h"

namespace CoopNews {

constexpr uint16_t kShedinja = 292;   // appears beside a Nincada that became Ninjask: never news of its own

// Evolutions to a smaller national number: the babies of generations 2 to 4, grown up.
inline bool evolvesDown(uint16_t from, uint16_t to) {
	static const uint16_t kPairs[][2] = {
		{ 172, 25 }, { 173, 35 }, { 174, 39 }, { 236, 106 }, { 236, 107 }, { 238, 124 }, { 239, 125 }, { 240, 126 }, { 298, 183 },
		{ 360, 202 }, { 406, 315 }, { 433, 358 }, { 438, 185 }, { 439, 122 }, { 440, 113 }, { 446, 143 }, { 458, 226 },
	};
	for (const auto& p : kPairs) {
		if (p[0] == from && p[1] == to) {
			return true;
		}
	}
	return false;
}

struct Mon {
	uint64_t id = 0;          // the same Pokemon keeps it (PID and trainer)
	uint16_t species = 0;     // national number
	bool egg = false;
	bool shiny = false;
};

// What the game shows now.  `owned`: one bit a species, national number n at bit n-1.
struct Sight {
	std::vector<uint8_t> owned;
	std::vector<Mon> party;
	int badges = -1;          // -1: not known
	bool field = false;       // walking on the map (not a menu, a battle, a nickname screen)
};

class Tracker {
public:
	// Out of a room, a save being loaded: what changes meanwhile is not told after.
	void pause() {
		m_ready = false;
		m_caught.clear();
		m_quiet.clear();
	}
	// Put in the Pokedex by the mod itself (a trade): not a capture.
	void quietly(uint16_t species) {
		m_quiet.push_back(species);
	}
	int waiting() const {
		return int(m_caught.size());
	}

	// A few times a second, with what the game shows.
	void update(CoopTrade::Session& session, CoopTrade::Game& game, const Sight& now, CoopTrade::Session::NewsKind badgeKind) {
		std::map<uint64_t, std::pair<uint16_t, bool>> party;   // id: species, egg
		for (const Mon& m : now.party) {
			party[m.id] = { m.species, m.egg };
		}
		if (m_ready && now.owned.size() == m_owned.size()) {
			std::vector<uint16_t> fresh;   // national numbers newly caught
			bool lost = false;             // a flag gone: a save state put back, not something that happened
			for (size_t n = 1; n <= now.owned.size() * 8; n++) {
				const uint8_t bit = uint8_t(1u << ((n - 1) % 8));
				const bool is = now.owned[(n - 1) / 8] & bit, was = m_owned[(n - 1) / 8] & bit;
				if (is && !was) {
					fresh.push_back(uint16_t(n));
				}
				lost = lost || (was && !is);
			}
			// More than three at once, fewer badges: another save, not news.
			if (!lost && fresh.size() <= 3 && now.badges >= m_badges) {
				announce(session, game, now, fresh);
				if (m_badges >= 0 && now.badges > m_badges) {
					session.news(game, badgeKind, uint8_t(now.badges), std::string());
				}
			} else {
				m_caught.clear();
			}
		}
		m_quiet.clear();
		m_owned = now.owned;
		m_party.swap(party);
		m_badges = now.badges;
		m_ready = true;
	}

private:
	bool m_ready = false;
	std::vector<uint8_t> m_owned;
	std::map<uint64_t, std::pair<uint16_t, bool>> m_party;
	int m_badges = -1;
	// A species just caught, told once its Pokemon is seen in the party (the game marks the
	// Pokedex first, the nickname screen comes in between), or after a while on the map (it went
	// to the PC).
	std::vector<std::pair<uint16_t, int>> m_caught;   // national number, checks waited
	std::vector<uint16_t> m_quiet;

	void announce(CoopTrade::Session& session, CoopTrade::Game& game, const Sight& now, std::vector<uint16_t>& fresh) {
		for (const Mon& m : now.party) {
			const auto was = m_party.find(m.id);
			if (was == m_party.end() || m.egg) {
				continue;
			}
			const uint16_t before = was->second.first;
			if (was->second.second) {
				session.news(game, CoopTrade::Session::Hatched, 0, CoopNames::Species(m.species));
			} else if (before != m.species && ((m.species > before && !evolvesDown(m.species, before)) || evolvesDown(before, m.species))) {
				// (one that went back to an earlier form, Pikachu to Pichu too, is a save state
				// put back, not news)
				if (m.species != kShedinja) {
					session.news(game, CoopTrade::Session::Evolved, 0, CoopNames::Species(before), CoopNames::Species(m.species));
				}
			} else {
				continue;
			}
			// Told: its species is not a capture, whether the Pokedex marked it this time or
			// before (it may come a check earlier than the party, the screen between).
			const uint16_t s = m.species;
			fresh.erase(std::remove(fresh.begin(), fresh.end(), s), fresh.end());
			m_caught.erase(std::remove_if(m_caught.begin(), m_caught.end(), [s](const std::pair<uint16_t, int>& c) { return c.first == s; }),
						   m_caught.end());
		}
		for (uint16_t n : fresh) {
			// Not a capture: put there by the mod (a trade), a Pokemon already in the party (an
			// evolution or a hatching told a check ago), Shedinja (it comes with Ninjask).
			bool had = std::find(m_quiet.begin(), m_quiet.end(), n) != m_quiet.end() || n == kShedinja;
			for (const Mon& m : now.party) {
				had = had || (m.species == n && m_party.count(m.id));
			}
			if (!had) {
				m_caught.push_back({ n, 0 });
			}
		}
		for (auto c = m_caught.begin(); c != m_caught.end();) {
			bool seen = false, shiny = false, egg = false;
			for (const Mon& m : now.party) {
				if (m.species != c->first) {
					continue;
				}
				egg = egg || m.egg;
				if (!m.egg && !m_party.count(m.id)) {
					seen = true;
					shiny = m.shiny;
				}
			}
			// Waited for on the map only, and not while an egg of it is there (a hatching about
			// to be told).
			if (!seen && (egg || !now.field || ++c->second < 20)) {
				++c;
				continue;
			}
			session.news(game, CoopTrade::Session::Caught, shiny ? 1 : 0, CoopNames::Species(c->first));
			c = m_caught.erase(c);
		}
	}
};

} // namespace CoopNews
