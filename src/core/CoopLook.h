/* Pokemon Coop: the player's look, shared by the emulators (melonDS, mGBA, Azahar).
 *
 * L and R held together for half a second on the map open a panel:
 *   SEXE     < GARÇON | FILLE >        the game's own hero of the other sex, at once
 *   TENUE    < ORIGINE | ROUGE | ... > the outfit's colours, its shading kept
 *   REJOINDRE < NAME >                 where the game allows it: A goes to that player, far away
 *   SALUER   < ! | ? | COEUR | ... >   in a room: A shows that bubble over the player's head, to all
 * Up and down choose a line, left and right change it, A or B close the panel.  While it is open
 * the game gets no key.  The other players see the change: each emulator sends its player's
 * picture as the game draws it (or the sex and colour, where the others draw it themselves).
 *
 * The sex is the game's (kept in its save) where changing it is harmless.  On the DS it would make
 * the player's own Pokemon count as traded ones (the game compares their trainer's sex), so there
 * the sex is only a look, kept here.  The look is kept per party in
 * <POKECOOP_MOD_STATE>/apparence.txt.  Each emulator gives a Game (what can change now, how) and
 * recolours its hero with recolor().
 *
 * Header only, standard C++14.  The copies in each emulator's mod are made by dev/mods/sync.sh:
 * edit this one.
 *
 * This program is free software: you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation, either version 2
 * of the License, or (at your option) any later version.
 */
#pragma once

#include "CoopBlackjack.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace CoopLook {

// The outfit's colours.  hue: degrees (-1: the game's own colours); sat: percent; light: -1 dark
// (black), +1 light (white), 0 the outfit's own lightness.
struct Preset {
	const char* name;
	int hue;
	int sat;
	int light;
};
constexpr Preset kPresets[] = {
	{ "ORIGINE", -1, 0, 0 },  { "ROUGE", 0, 72, 0 },    { "ORANGE", 26, 82, 0 }, { "JAUNE", 50, 80, 0 },
	{ "VERT", 118, 55, 0 },   { "TURQUOISE", 174, 60, 0 }, { "BLEU", 214, 68, 0 }, { "VIOLET", 272, 52, 0 },
	{ "ROSE", 322, 66, 0 },   { "NOIR", 0, 0, -1 },     { "BLANC", 0, 0, 1 },
};
constexpr int kPresetCount = int(sizeof(kPresets) / sizeof(kPresets[0]));

// A colour of the outfit (15 bits, red in the low bits as on the GBA and the DS), recoloured:
// its lightness kept, so the shading stays, with the preset's hue and saturation.
inline uint16_t recolor(uint16_t c, int preset) {
	if (preset <= 0 || preset >= kPresetCount) {
		return c;
	}
	const Preset& p = kPresets[preset];
	const float r = float(c & 31) / 31.0f, g = float((c >> 5) & 31) / 31.0f, b = float((c >> 10) & 31) / 31.0f;
	const float hi = std::max(r, std::max(g, b)), lo = std::min(r, std::min(g, b));
	float l = (hi + lo) / 2;
	float s = float(p.sat) / 100.0f;
	if (p.light < 0) {
		l = 0.06f + l * 0.42f;      // black: the shading kept, much darker
		s = 0;
	} else if (p.light > 0) {
		l = 0.58f + l * 0.42f;      // white
		s = 0;
	} else {
		// Very dark and very light shades keep less colour, as cloth does.
		s *= 1.0f - std::fabs(2 * l - 1) * 0.35f;
	}
	const float q = l < 0.5f ? l * (1 + s) : l + s - l * s;
	const float m = 2 * l - q;
	const auto channel = [m, q](float t) {
		t -= std::floor(t);
		if (t < 1.0f / 6) {
			return m + (q - m) * 6 * t;
		}
		if (t < 0.5f) {
			return q;
		}
		if (t < 2.0f / 3) {
			return m + (q - m) * (2.0f / 3 - t) * 6;
		}
		return m;
	};
	const float h = float(std::max(0, p.hue)) / 360.0f;
	const auto five = [](float v) { return uint16_t(std::lround(std::min(1.0f, std::max(0.0f, v)) * 31)); };
	return uint16_t(five(channel(h + 1.0f / 3)) | (five(channel(h)) << 5) | (five(channel(h - 1.0f / 3)) << 10) | (c & 0x8000));
}

// What each emulator gives: its player's game.
struct Game {
	virtual ~Game() = default;
	// 0 boy, 1 girl; -1 when it cannot be read now (the title screen, a battle).
	virtual int sex() = 0;
	// The other hero, now: false with what keeps it from happening (shown in the panel).
	virtual bool setSex(int sex, std::string& why) = 0;
	// The outfit colours apply in this game.
	virtual bool hasColours() const { return true; }
	// The look (the sex, the outfit) can be changed here at all: without it, the panel only has
	// its other lines (joining, waving), and does not open when it has none.
	virtual bool hasLook() const { return true; }
	// Joining another player far away, where this game can: how many players there are to join,
	// the name of one, and the trip itself (false, with the reason, when it cannot be now).
	virtual int travelers() { return 0; }
	virtual std::string travelerName(int i) { (void)i; return std::string(); }
	virtual bool travel(int i, std::string& why) { (void)i; why = "PAS DANS CE JEU"; return false; }
	// A bubble over the player's head, seen by the others (CoopTrade::Session::emote): whether it
	// can be sent now (in a room), then sending it.
	virtual bool canEmote() { return false; }
	virtual void emote(int id) { (void)id; }
	// The names of the bubbles, 1 to emoteCount(), for the panel.
	virtual int emoteCount() const { return 0; }
	virtual std::string emoteName(int id) const { (void)id; return std::string(); }
};

class Panel {
public:
	enum : int { kHoldFrames = 30, kMessageFrames = 150 };

	// From the environment, once at start.
	void configure() {
		m_colour = 0;
		m_sex = -1;
		const char* dir = std::getenv("POKECOOP_MOD_STATE");
		m_path = dir && *dir ? std::string(dir) + "/apparence.txt" : std::string();
		if (m_path.empty()) {
			return;
		}
		if (FILE* f = CoopRoulette::file::open(m_path, "rb")) {
			char line[64];
			while (std::fgets(line, sizeof(line), f)) {
				int v = 0;
				if (std::sscanf(line, "couleur %d", &v) == 1 && v >= 0 && v < kPresetCount) {
					m_colour = v;
				} else if (std::sscanf(line, "sexe %d", &v) == 1 && (v == 0 || v == 1)) {
					m_sex = v;
				}
			}
			std::fclose(f);
		}
	}

	int colour() const { return m_colour; }
	// The sex shown, where it is only a look (-1: the game's own).
	int lookSex() const { return m_sex; }
	void setLookSex(int sex) {
		m_sex = sex == 0 || sex == 1 ? sex : -1;
		save();
	}
	bool isOpen() const { return m_open; }
	// Closed from outside (another game loaded in the same window, where there is no look).
	void close() {
		m_open = false;
		m_held = 0;
	}

	// The interface thread, before the game reads its keys: L and R are kept from it while both are
	// down (the start of a long press), and everything while the panel is open.
	uint32_t between(uint32_t keys) const {
		if (m_open) {
			return 0;
		}
		keys &= ~m_swallow;
		const uint32_t both = CoopRoulette::KeyL | CoopRoulette::KeyR;
		return (keys & both) == both ? keys & ~both : keys;
	}

	// Emulation thread, once a frame: the real keys in, the keys the game gets out.  A key still
	// down when the panel closes (the A that closes it) stays the panel's until it is let go.
	uint32_t filter(uint32_t keys, Game& game) {
		m_swallow &= keys;
		const bool wasOpen = m_open;
		const uint32_t out = step(keys, game);
		if (wasOpen && !m_open) {
			m_swallow |= keys;
		}
		return out & ~m_swallow;
	}

private:
	uint32_t step(uint32_t keys, Game& game) {
		if (m_messageFrames > 0) {
			m_messageFrames--;
		}
		const uint32_t both = CoopRoulette::KeyL | CoopRoulette::KeyR;
		if (!m_open) {
			if ((keys & both) != both) {
				m_held = 0;
				return keys;
			}
			if (++m_held == kHoldFrames) {
				m_hasLook = game.hasLook();
				if (!m_hasLook && game.travelers() == 0 && !game.canEmote()) {
					m_held = 0;         // nothing to show: L and R stay the game's
					return keys;
				}
				m_open = true;
				m_row = game.sex() >= 0 ? 0 : 1;
				m_last = keys;          // the keys already down do nothing in the panel
			}
			return keys & ~both;
		}
		const uint32_t pressed = keys & ~m_last;
		m_last = keys;
		m_travelers = game.travelers();
		m_emotes = game.canEmote() ? game.emoteCount() : 0;
		const int was = m_row < m_rowCount ? m_rows[m_row] : int(kSex);
		layout();
		if (m_rowCount == 0) {
			m_open = false;           // the last line went (no one left to join)
			return keys & ~both;
		}
		const int rows = m_rowCount;
		m_row = 0;                    // the same line as before if it is still there (one may go)
		for (int r = 0; r < rows; r++) {
			if (m_rows[r] == was) {
				m_row = r;
			}
		}
		if (m_emotes > 0) {
			m_emote = (m_emote - 1 + m_emotes) % m_emotes + 1;
			m_emoteName = game.emoteName(m_emote);
		}
		const int kind = m_rows[m_row];
		if (m_travelers > 0) {
			m_traveler = (m_traveler % m_travelers + m_travelers) % m_travelers;
			m_travelerName = game.travelerName(m_traveler);
		}
		if (pressed & CoopRoulette::KeyUp) {
			m_row = (m_row + rows - 1) % rows;
		}
		if (pressed & CoopRoulette::KeyDown) {
			m_row = (m_row + 1) % rows;
		}
		const int step = (pressed & CoopRoulette::KeyRight) ? 1 : (pressed & CoopRoulette::KeyLeft) ? -1 : 0;
		if (step && kind == kSex) {
			const int now = game.sex();
			std::string why;
			if (now < 0) {
				say("PAS ICI : RETOURNE SUR LA CARTE");
			} else if (!game.setSex(1 - now, why)) {
				say(why.empty() ? std::string("PAS MAINTENANT") : why);
			}
		} else if (step && kind == kOutfit) {
			if (!game.hasColours()) {
				say("PAS DANS CE JEU");
			} else {
				m_colour = (m_colour + step + kPresetCount) % kPresetCount;
				save();
			}
		} else if (step && kind == kJoin) {
			m_traveler = (m_traveler + step + m_travelers) % m_travelers;
			m_travelerName = game.travelerName(m_traveler);
		} else if (step && kind == kWave) {
			m_emote = (m_emote - 1 + step + m_emotes) % m_emotes + 1;
			m_emoteName = game.emoteName(m_emote);
		}
		if ((pressed & CoopRoulette::KeyA) && kind == kWave) {
			game.emote(m_emote);
			m_open = false;
			m_held = 0;
			return 0;
		}
		if ((pressed & CoopRoulette::KeyA) && kind == kJoin) {
			std::string why;
			if (game.travel(m_traveler, why)) {
				m_open = false;
				m_held = 0;
			} else {
				say(why.empty() ? std::string("PAS MAINTENANT") : why);
			}
			return 0;
		}
		if (pressed & (CoopRoulette::KeyA | CoopRoulette::KeyB)) {
			m_open = false;
			m_held = 0;
		}
		return 0;
	}

public:
	// The panel, on a w x h screen (put(x, y, r, g, b)); sex is what the game says now (-1 unknown).
	template <typename Put>
	void draw(int w, int h, Put put, int sex) const {
		if (!m_open) {
			return;
		}
		CoopBlackjack::Blackjack::Painter<Put> p{ w, h, put };
		const int rows = m_rowCount;
		const int bw = std::min(w - 8, 216), bh = 86 + (rows - 2) * 16;
		const int left = (w - bw) / 2, top = std::max(4, (h - bh) / 2 - 12);
		p.fill(left, top, bw, bh, 18, 22, 34);
		p.frame(left, top, bw, bh, 214, 172, 74);
		const std::string title = m_hasLook && rows <= 2 ? "APPARENCE" : "CO-OP";
		const int kind = m_rows[m_row];
		p.text(left + (bw - int(title.size()) * 6) / 2, top + 6, title, 255, 214, 102, 1);
		const std::string sexName = sex == 0 ? "GAR\x03ON" : sex == 1 ? "FILLE" : "?";
		const std::string colourName = kPresets[m_colour].name;
		const std::string labels[4] = { "SEXE", "TENUE", "REJOINDRE", "SALUER" };
		const std::string values[4] = { sexName, colourName, m_travelerName, m_emoteName };
		for (int row = 0; row < rows; row++) {
			const int y = top + 22 + row * 16;
			const bool on = row == m_row;
			if (on) {
				p.fill(left + 4, y - 3, bw - 8, 13, 46, 54, 82);
			}
			p.text(left + 10, y, labels[m_rows[row]], 200, 210, 230, 1);
			const std::string value = "< " + values[m_rows[row]] + " >";
			const int vx = left + (rows > 2 || !m_hasLook ? 70 : 64);
			p.text(vx, y, value, on ? 255 : 220, on ? 236 : 220, on ? 180 : 220, 1);
			if (m_rows[row] == kOutfit && m_colour > 0) {
				// The colour itself, next to its name.
				const uint16_t sample = recolor(0x4E73, m_colour);   // a light grey, recoloured
				const auto eight = [](int v) { return uint8_t((v << 3) | (v >> 2)); };
				const int sx = vx + int(value.size()) * 6 + 6;
				p.fill(sx, y - 1, 9, 9, eight(sample & 31), eight((sample >> 5) & 31), eight((sample >> 10) & 31));
				p.frame(sx, y - 1, 9, 9, 230, 230, 230);
			}
		}
		const std::string help = m_messageFrames > 0 ? m_message
		                         : kind == kJoin ? std::string("GAUCHE DROITE : QUI, A : Y ALLER")
		                         : kind == kWave ? std::string("GAUCHE DROITE, A : MONTRER")
		                                         : std::string("HAUT BAS, GAUCHE DROITE, A : FINI");
		const bool warn = m_messageFrames > 0;
		// A narrow screen (the Game Boy's 160 pixels): the help on two lines, cut between words.
		const size_t most = size_t(std::max(8, (bw - 8) / 6));
		std::string first = help, second;
		if (help.size() > most) {
			size_t cut = help.rfind(' ', most);
			if (cut == std::string::npos || cut == 0) {
				cut = most;
			}
			first = help.substr(0, cut);
			second = help.substr(cut + (help[cut] == ' ' ? 1 : 0));
			if (second.size() > most) {
				second.resize(most);
			}
		}
		const int helpY = second.empty() ? top + bh - 16 : top + bh - 24;
		p.text(left + std::max(4, (bw - int(first.size()) * 6) / 2), helpY, first, warn ? 255 : 150, warn ? 140 : 160, warn ? 110 : 190, 1);
		if (!second.empty()) {
			p.text(left + std::max(4, (bw - int(second.size()) * 6) / 2), helpY + 10, second, warn ? 255 : 150, warn ? 140 : 160, warn ? 110 : 190, 1);
		}
	}

	std::string debug() const {
		return "apparence ouvert=" + std::to_string(m_open) + " ligne=" + std::to_string(m_row) + " couleur=" + std::to_string(m_colour) +
		       (m_messageFrames > 0 ? " message=\"" + m_message + "\"" : std::string());
	}

	// For the test labs.
	void forceColour(int preset) {
		if (preset >= 0 && preset < kPresetCount) {
			m_colour = preset;
			save();
		}
	}

private:
	enum RowKind { kSex, kOutfit, kJoin, kWave };
	// The rows this game has now: the look always, then joining and waving where they can be.
	void layout() {
		m_rowCount = 0;
		if (m_hasLook) {
			m_rows[m_rowCount++] = kSex;
			m_rows[m_rowCount++] = kOutfit;
		}
		if (m_travelers > 0) {
			m_rows[m_rowCount++] = kJoin;
		}
		if (m_emotes > 0) {
			m_rows[m_rowCount++] = kWave;
		}
	}

	void say(const std::string& text) {
		m_message = text;
		m_messageFrames = kMessageFrames;
	}

	void save() const {
		if (m_path.empty()) {
			return;
		}
		const std::string temp = m_path + ".tmp", data = "couleur " + std::to_string(m_colour) + "\n" + (m_sex >= 0 ? "sexe " + std::to_string(m_sex) + "\n" : std::string());
		FILE* f = CoopRoulette::file::open(temp, "wb");
		if (!f) {
			return;
		}
		const bool written = std::fwrite(data.data(), 1, data.size(), f) == data.size();
		if (std::fclose(f) != 0 || !written) {
			CoopRoulette::file::remove(temp);
			return;
		}
		if (!CoopRoulette::file::rename(temp, m_path)) {
			CoopRoulette::file::remove(m_path);
			CoopRoulette::file::rename(temp, m_path);
		}
	}

	bool m_open = false;
	uint32_t m_swallow = 0;
	int m_travelers = 0;
	int m_traveler = 0;
	int m_emotes = 0;
	int m_emote = 1;
	std::string m_emoteName;
	int m_rows[4] = { kSex, kOutfit, kJoin, kWave };
	bool m_hasLook = true;
	int m_rowCount = 2;
	std::string m_travelerName;
	int m_held = 0;
	int m_row = 0;
	int m_colour = 0;
	int m_sex = -1;
	uint32_t m_last = 0;
	std::string m_message;
	int m_messageFrames = 0;
	std::string m_path;
};

} // namespace CoopLook
