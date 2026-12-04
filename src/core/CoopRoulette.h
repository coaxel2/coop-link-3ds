/* Pokemon Coop: the roulette mod, shared by the three emulators (melonDS, mGBA, Azahar).
 *
 * A European roulette (0 to 36) where the player bets the game's own money.  Hold Select
 * for half a second to open it (a short press still reaches the game); while it is open, the
 * game receives no key.  The emulator gives the keys, reads and writes the money, and gives a
 * function that puts a pixel: everything else is here, so the three behave the same.
 *
 * Header only, standard C++17, no dependency.  The copies in each emulator's mod are made by
 * dev/mods/sync.sh: edit this one.
 *
 * This program is free software: you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation, either version 2
 * of the License, or (at your option) any later version.
 */
#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <random>
#include <string>
#include <vector>

namespace CoopRoulette {

// The keys, the same for every console.
enum Key : uint32_t {
	KeyA = 1u << 0,
	KeyB = 1u << 1,
	KeySelect = 1u << 2,
	KeyStart = 1u << 3,
	KeyRight = 1u << 4,
	KeyLeft = 1u << 5,
	KeyUp = 1u << 6,
	KeyDown = 1u << 7,
	KeyR = 1u << 8,
	KeyL = 1u << 9,
};

// Files by UTF-8 path (the party's directory may hold accents): wide calls on Windows.
namespace file {
#ifdef _WIN32
inline std::wstring wide(const std::string& s) {
	std::wstring out;
	for (size_t i = 0; i < s.size();) {
		const unsigned char c = static_cast<unsigned char>(s[i]);
		uint32_t cp = c;
		int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
		if (extra) {
			cp = c & (0x3F >> extra);
		}
		i++;
		for (; extra > 0 && i < s.size(); extra--, i++) {
			cp = (cp << 6) | (static_cast<unsigned char>(s[i]) & 0x3F);
		}
		if (cp >= 0x10000) {
			cp -= 0x10000;
			out += wchar_t(0xD800 + (cp >> 10));
			out += wchar_t(0xDC00 + (cp & 0x3FF));
		} else {
			out += wchar_t(cp);
		}
	}
	return out;
}
inline FILE* open(const std::string& path, const char* mode) {
	return _wfopen(wide(path).c_str(), wide(mode).c_str());
}
inline void remove(const std::string& path) {
	_wremove(wide(path).c_str());
}
inline bool rename(const std::string& from, const std::string& to) {
	return _wrename(wide(from).c_str(), wide(to).c_str()) == 0;
}
#else
inline FILE* open(const std::string& path, const char* mode) {
	return std::fopen(path.c_str(), mode);
}
inline void remove(const std::string& path) {
	std::remove(path.c_str());
}
inline bool rename(const std::string& from, const std::string& to) {
	return std::rename(from.c_str(), to.c_str()) == 0;
}
#endif
} // namespace file

// Where the game keeps its money.  read() fails when the money cannot be found (not on the
// map yet, a game never saved...): the roulette then says so instead of guessing.
struct Money {
	virtual ~Money() = default;
	virtual bool read(uint32_t& value) = 0;
	virtual bool write(uint32_t value) = 0;
	virtual uint32_t maximum() const { return 999999; }
	// Shown when read() fails.
	virtual const char* missing() const { return "ARGENT INTROUVABLE ICI"; }
	// A clock that only runs once a game is loaded and played (the play time, or seconds while
	// the party is loaded), for timed() money: the title screen may show money that loading the
	// game then replaces.  False while it does not run.
	virtual bool timed() const { return false; }
	virtual bool clock(uint32_t& seconds) {
		(void)seconds;
		return false;
	}
};

namespace detail {

// European wheel, in the order of the pockets.
constexpr int kWheel[37] = { 0, 32, 15, 19, 4, 21, 2, 25, 17, 34, 6, 27, 13, 36, 11, 30, 8, 23, 10,
                             5, 24, 16, 33, 1, 20, 14, 31, 9, 22, 18, 29, 7, 28, 12, 35, 3, 26 };

inline bool isRed(int n) {
	static const int red[] = { 1, 3, 5, 7, 9, 12, 14, 16, 18, 19, 21, 23, 25, 27, 30, 32, 34, 36 };
	return std::find(std::begin(red), std::end(red), n) != std::end(red);
}

inline int wheelIndex(int n) {
	for (int i = 0; i < 37; i++) {
		if (kWheel[i] == n) {
			return i;
		}
	}
	return 0;
}

// The bets, in the order Left and Right go through them.
enum Bet { Red, Black, Even, Odd, Low, High, Dozen1, Dozen2, Dozen3, Straight, BetCount };

inline const char* betName(int b) {
	static const char* names[] = { "ROUGE", "NOIR", "PAIR", "IMPAIR", "MANQUE 1-18", "PASSE 19-36",
	                               "1RE DOUZAINE 1-12", "2E DOUZAINE 13-24", "3E DOUZAINE 25-36", "NUMERO" };
	return names[b];
}

// What one point bet brings back when it wins, the stake included.
inline int multiplier(int b) {
	return b == Straight ? 36 : b >= Dozen1 ? 3 : 2;
}

inline bool wins(int b, int number, int n) {
	if (n == 0) {
		return b == Straight && number == 0;
	}
	switch (b) {
	case Red: return isRed(n);
	case Black: return !isRed(n);
	case Even: return n % 2 == 0;
	case Odd: return n % 2 == 1;
	case Low: return n <= 18;
	case High: return n >= 19;
	case Dozen1: return n <= 12;
	case Dozen2: return n >= 13 && n <= 24;
	case Dozen3: return n >= 25;
	default: return n == number;
	}
}

constexpr uint32_t kStakes[] = { 100, 200, 500, 1000, 2000, 5000, 10000, 20000, 50000, 100000, 0 };  // 0: all in
constexpr int kStakeCount = int(sizeof(kStakes) / sizeof(kStakes[0]));

// 5 x 7 glyphs, one row of 5 bits per byte (bit 4 is the left column).
struct Glyph {
	char c;
	uint8_t rows[7];
};
constexpr Glyph kFont[] = {
	{ 'A', { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } }, { 'B', { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E } },
	{ 'C', { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E } }, { 'D', { 0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E } },
	{ 'E', { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F } }, { 'F', { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 } },
	{ 'G', { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F } }, { 'H', { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
	{ 'I', { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E } }, { 'J', { 0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C } },
	{ 'K', { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 } }, { 'L', { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F } },
	{ 'M', { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 } }, { 'N', { 0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11 } },
	{ 'O', { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E } }, { 'P', { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 } },
	{ 'Q', { 0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D } }, { 'R', { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 } },
	{ 'S', { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E } }, { 'T', { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 } },
	{ 'U', { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E } }, { 'V', { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 } },
	{ 'W', { 0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A } }, { 'X', { 0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11 } },
	{ 'Y', { 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04 } }, { 'Z', { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F } },
	{ '0', { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E } }, { '1', { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E } },
	{ '2', { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F } }, { '3', { 0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E } },
	{ '4', { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 } }, { '5', { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E } },
	{ '6', { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E } }, { '7', { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 } },
	{ '8', { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E } }, { '9', { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C } },
	{ ':', { 0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00 } }, { '-', { 0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00 } },
	{ '+', { 0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00 } }, { '/', { 0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10 } },
	{ '.', { 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C } }, { ',', { 0x00, 0x00, 0x00, 0x00, 0x0C, 0x04, 0x08 } },
	{ '\'', { 0x0C, 0x04, 0x08, 0x00, 0x00, 0x00, 0x00 } }, { '!', { 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04 } },
	{ '?', { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04 } }, { '<', { 0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02 } },
	{ '>', { 0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08 } }, { '(', { 0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02 } },
	{ ')', { 0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08 } }, { 'x', { 0x00, 0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11 } },
	{ '^', { 0x04, 0x0E, 0x15, 0x04, 0x04, 0x04, 0x04 } },                                                 // up arrow
	{ 'v', { 0x04, 0x04, 0x04, 0x04, 0x15, 0x0E, 0x04 } },                                                 // down arrow
	{ '\x01', { 0x1C, 0x12, 0x12, 0x1C, 0x10, 0x1E, 0x10 } },                                              // the Pokédollar
	{ '\x02', { 0x02, 0x1F, 0x10, 0x1E, 0x10, 0x10, 0x1F } },                                              // É
	{ '\x03', { 0x0E, 0x11, 0x10, 0x11, 0x0E, 0x04, 0x0C } },                                              // Ç
};

inline const uint8_t* glyph(char c) {
	for (const Glyph& g : kFont) {
		if (g.c == c) {
			return g.rows;
		}
	}
	return nullptr;
}

// 12 345 678
inline std::string grouped(uint32_t v) {
	std::string digits = std::to_string(v), out;
	for (size_t i = 0; i < digits.size(); i++) {
		if (i && (digits.size() - i) % 3 == 0) {
			out += ' ';
		}
		out += digits[i];
	}
	return out;
}

inline std::string money(uint32_t v) {
	return grouped(v) + " \x01";
}

} // namespace detail

class Roulette {
public:
	// The frames needed: opening (Select held), and the length of a spin.
	static constexpr int kHoldFrames = 30;
	static constexpr int kSpinFrames = 170;
	static constexpr int kResultFrames = 60;

	Roulette() : m_rng(std::random_device{}() ^ uint32_t(std::chrono::steady_clock::now().time_since_epoch().count())) {}

	bool isOpen() const { return m_open; }

	// The keys the game may see between two frames, when an emulator sets them outside the
	// frame (mGBA): the same as the last filter() would give, without moving anything on.
	uint32_t between(uint32_t keys) const {
		if (m_open || m_waitRelease) {
			return 0;
		}
		return (keys & ~KeySelect) | (m_passSelect > 0 ? uint32_t(KeySelect) : 0u);
	}

	// Once per frame, with the keys the player holds.  Gives back the keys the game must see.
	uint32_t filter(uint32_t keys, Money& money) {
		m_frame++;
		const uint32_t pressed = keys & ~m_held;
		m_held = keys;
		if (!m_open) {
			return filterClosed(keys, money);
		}
		update(pressed, money);
		return 0;
	}

	// Draws the roulette in a w x h area (240 x 160 at least; a Game Boy's 160 x 144 gets a compact
	// layout).  put(x, y, r, g, b).
	template <typename Put>
	void draw(int w, int h, Put put) const {
		if (!m_open) {
			return;
		}
		Painter<Put> p{ w, h, put };
		const bool small = w < 240;
		const int W = small ? 160 : 240, H = small ? 144 : 160;
		const int left = std::max(0, (w - W) / 2), top = std::max(0, (h - H) / 2);
		p.fill(left, top, W, H, 18, 22, 34);
		p.frame(left, top, W, H, 214, 172, 74);
		p.text(left + W / 2 - 4 * 12, top + (small ? 4 : 5), "ROULETTE", 255, 214, 102, 2);

		// The wheel, as a strip of pockets going by under a marker.
		const double pos = m_position;
		const int cell = small ? 20 : 26, stripY = top + (small ? 21 : 26), stripH = small ? 18 : 24, centre = left + W / 2;
		const int edge = small ? 4 : 6;
		const int base = int(pos), offset = int((pos - base) * cell);
		p.fill(left + edge, stripY - 2, W - 2 * edge, stripH + 4, 14, 70, 44);   // the felt
		for (int k = -5; k <= 5; k++) {
			const int idx = ((base + k) % 37 + 37) % 37;
			const int n = detail::kWheel[idx];
			const int x = centre - cell / 2 + k * cell - offset;
			if (x + cell <= left + edge || x >= left + W - edge) {
				continue;
			}
			uint8_t r = 10, g = 10, b = 12;
			if (n == 0) {
				r = 20, g = 140, b = 70;
			} else if (detail::isRed(n)) {
				r = 196, g = 36, b = 48;
			}
			p.fillClipped(x + 1, stripY, cell - 2, stripH, r, g, b, left + edge, left + W - edge);
			const std::string s = std::to_string(n);
			const int tx = x + cell / 2 - int(s.size()) * 3;
			if (tx >= left + edge && tx + int(s.size()) * 6 <= left + W - edge) {
				p.text(tx, stripY + (small ? 5 : 8), s, 255, 255, 255, 1);
			}
		}
		p.fill(centre - 1, stripY - 4, 3, 4, 255, 214, 102);
		p.fill(centre - 1, stripY + stripH, 3, 4, 255, 214, 102);

		const int lx = left + (small ? 6 : 8), vx = left + (small ? 48 : 70), hx = left + (small ? 126 : 196);
		int y = top + (small ? 47 : 60);
		const bool known = m_moneyKnown;
		const uint32_t shown = m_lastMoney;
		p.text(lx, y, "ARGENT", 150, 160, 190, 1);
		p.text(vx, y, known ? detail::money(shown) : std::string("?"), 255, 255, 255, 1);
		y += small ? 12 : 13;
		const uint32_t stake = stakeValue(shown);
		const bool tooMuch = known && stake > shown;
		p.text(lx, y, "MISE", 150, 160, 190, 1);
		p.text(vx, y, detail::money(stake), 255, tooMuch ? 110 : 255, tooMuch ? 110 : 255, 1);
		p.text(hx, y, "L R", 120, 130, 160, 1);
		y += small ? 12 : 13;
		p.text(lx, y, "PARI", 150, 160, 190, 1);
		std::string bet = m_bet == detail::Straight ? "NUM\x02RO " + std::to_string(m_number) : detail::betName(m_bet);
		p.text(vx, y, bet, 255, 214, 102, 1);
		p.text(hx - (small ? 6 : 0), y, m_bet == detail::Straight ? "< > ^v" : "< >", 120, 130, 160, 1);
		y += small ? 12 : 13;
		p.text(lx, y, "GAIN", 150, 160, 190, 1);
		p.text(vx, y, "x" + std::to_string(detail::multiplier(m_bet)) + " : " + detail::money(stake * uint32_t(detail::multiplier(m_bet))),
		       200, 210, 230, 1);
		y += small ? 15 : 17;

		if (!m_message.empty()) {
			// On a narrow screen, "RESULT : GAIN" goes over two lines.
			std::vector<std::string> lines{ m_message };
			const size_t cut = m_message.find(" : ");
			if (small && int(m_message.size()) * 6 > W - 8 && cut != std::string::npos) {
				lines = { m_message.substr(0, cut), m_message.substr(cut + 3) };
			}
			const int boxH = int(lines.size()) * 10 + 4;
			p.fill(left + edge, y - 3, W - 2 * edge, boxH, m_messageColor[0] / 5, m_messageColor[1] / 5, m_messageColor[2] / 5);
			for (const std::string& line : lines) {
				p.text(left + W / 2 - int(line.size()) * 3, y, line, m_messageColor[0], m_messageColor[1], m_messageColor[2], 1);
				y += 10;
			}
		}
		const char* help = m_state == State::Spinning ? "LA BILLE TOURNE..." : "A : LANCER    B : QUITTER";
		p.text(left + W / 2 - int(strlen(help)) * 3, top + H - (small ? 11 : 14), help, 150, 160, 190, 1);
	}

	// For the test labs: one line of state.
	std::string debug() const {
		char out[200];
		snprintf(out, sizeof(out), "roulette open=%d state=%d bet=%d number=%d stake=%u money=%u known=%d last=%d msg=%s", m_open,
		         int(m_state), m_bet, m_number, stakeValue(m_lastMoney), m_lastMoney, m_moneyKnown, m_lastResult, m_message.c_str());
		return out;
	}

	// For the test labs: the next spin lands on this number (-1: random again).
	void forceNext(int n) { m_forced = n; }

private:
	enum class State { Betting, Spinning, Result };

	template <typename Put>
	struct Painter {
		int w, h;
		Put put;
		void dot(int x, int y, uint8_t r, uint8_t g, uint8_t b) const {
			if (x >= 0 && y >= 0 && x < w && y < h) {
				put(x, y, r, g, b);
			}
		}
		void fill(int x, int y, int fw, int fh, uint8_t r, uint8_t g, uint8_t b) const {
			for (int j = 0; j < fh; j++) {
				for (int i = 0; i < fw; i++) {
					dot(x + i, y + j, r, g, b);
				}
			}
		}
		void fillClipped(int x, int y, int fw, int fh, uint8_t r, uint8_t g, uint8_t b, int x0, int x1) const {
			for (int j = 0; j < fh; j++) {
				for (int i = 0; i < fw; i++) {
					if (x + i >= x0 && x + i < x1) {
						dot(x + i, y + j, r, g, b);
					}
				}
			}
		}
		void frame(int x, int y, int fw, int fh, uint8_t r, uint8_t g, uint8_t b) const {
			fill(x, y, fw, 1, r, g, b);
			fill(x, y + fh - 1, fw, 1, r, g, b);
			fill(x, y, 1, fh, r, g, b);
			fill(x + fw - 1, y, 1, fh, r, g, b);
		}
		void text(int x, int y, const std::string& s, uint8_t r, uint8_t g, uint8_t b, int scale) const {
			for (size_t i = 0; i < s.size(); i++) {
				const uint8_t* rows = detail::glyph(s[i]);
				if (!rows) {
					continue;
				}
				for (int row = 0; row < 7; row++) {
					for (int col = 0; col < 5; col++) {
						if (rows[row] & (0x10 >> col)) {
							fill(x + int(i) * 6 * scale + col * scale, y + row * scale, scale, scale, r, g, b);
						}
					}
				}
			}
		}
	};

	uint32_t filterClosed(uint32_t keys, Money& money) {
		// After closing, nothing reaches the game until every key is released.
		if (m_waitRelease) {
			if (keys) {
				return 0;
			}
			m_waitRelease = false;
		}
		// Select is kept back while it may be the start of a long press.
		if (keys & KeySelect) {
			m_selectFrames++;
			if (m_selectFrames >= kHoldFrames) {
				openNow(money);
				return 0;
			}
			return keys & ~KeySelect;
		}
		uint32_t out = keys;
		if (m_selectFrames > 0 && m_selectFrames < kHoldFrames) {
			m_passSelect = 6;           // a short press: the game gets its Select after all
		}
		m_selectFrames = 0;
		if (m_passSelect > 0) {
			m_passSelect--;
			out |= KeySelect;
		}
		return out;
	}

	void openNow(Money& money) {
		m_open = true;
		m_state = State::Betting;
		m_selectFrames = 0;
		m_held = ~0u;               // keys already down do not count as presses
		m_message.clear();
		refresh(money);
		if (!m_moneyKnown) {
			say(money.missing(), 255, 150, 110);
		}
	}

	void close() {
		m_open = false;
		m_waitRelease = true;
		m_message.clear();
	}

	void refresh(Money& money) {
		uint32_t v = 0;
		m_moneyKnown = money.read(v) && v <= money.maximum();
		if (m_moneyKnown) {
			m_lastMoney = v;
		}
	}

	uint32_t stakeValue(uint32_t money) const {
		const uint32_t s = detail::kStakes[m_stake];
		return s ? s : money;
	}

	void say(const std::string& text, uint8_t r, uint8_t g, uint8_t b) {
		m_message = text;
		m_messageColor[0] = r;
		m_messageColor[1] = g;
		m_messageColor[2] = b;
	}

	void update(uint32_t pressed, Money& money) {
		if (m_state == State::Spinning) {
			m_spinFrame++;
			const double t = std::min(1.0, double(m_spinFrame) / kSpinFrames);
			const double ease = 1.0 - (1.0 - t) * (1.0 - t) * (1.0 - t);
			m_position = m_spinFrom + (m_spinTo - m_spinFrom) * ease;
			if (m_spinFrame >= kSpinFrames) {
				finishSpin(money);
			}
			return;
		}
		if (m_state == State::Result && ++m_resultFrame >= kResultFrames) {
			m_state = State::Betting;
		}
		if (m_frame % 30 == 0) {
			refresh(money);         // the money shown follows the game
		}
		if (pressed & (KeyB | KeySelect)) {
			close();
			return;
		}
		if (pressed & KeyRight) {
			m_bet = (m_bet + 1) % detail::BetCount;
		}
		if (pressed & KeyLeft) {
			m_bet = (m_bet + detail::BetCount - 1) % detail::BetCount;
		}
		if (m_bet == detail::Straight) {
			if (pressed & KeyUp) {
				m_number = (m_number + 1) % 37;
			}
			if (pressed & KeyDown) {
				m_number = (m_number + 36) % 37;
			}
		}
		if (pressed & KeyR) {
			m_stake = std::min(m_stake + 1, detail::kStakeCount - 1);
		}
		if (pressed & KeyL) {
			m_stake = std::max(m_stake - 1, 0);
		}
		if (pressed & (KeyA | KeyStart)) {
			startSpin(money);
		}
	}

	void startSpin(Money& money) {
		refresh(money);
		if (!m_moneyKnown) {
			say(money.missing(), 255, 150, 110);
			return;
		}
		const uint32_t stake = stakeValue(m_lastMoney);
		if (stake == 0 || stake > m_lastMoney) {
			say("PAS ASSEZ D'ARGENT", 255, 110, 110);
			return;
		}
		m_spinStake = stake;
		m_spinBet = m_bet;
		m_spinNumber = m_number;
		m_result = m_forced >= 0 ? m_forced : int(std::uniform_int_distribution<int>(0, 36)(m_rng));
		m_forced = -1;
		// A few turns of the wheel, ending on the pocket drawn.
		m_spinFrom = m_position;
		const double base = std::floor(m_position);
		const int turns = 3 + int(std::uniform_int_distribution<int>(0, 2)(m_rng));
		m_spinTo = base + turns * 37 + ((detail::wheelIndex(m_result) - int(std::fmod(base, 37.0))) % 37 + 37) % 37;
		m_spinFrame = 0;
		m_state = State::Spinning;
		m_message.clear();
	}

	void finishSpin(Money& money) {
		m_position = std::fmod(m_spinTo, 37.0);
		m_state = State::Result;
		m_resultFrame = 0;
		m_lastResult = m_result;
		refresh(money);
		const std::string pocket = std::to_string(m_result) + (m_result == 0 ? " VERT" : detail::isRed(m_result) ? " ROUGE" : " NOIR");
		if (!m_moneyKnown) {
			say(money.missing(), 255, 150, 110);
			return;
		}
		uint32_t now = m_lastMoney;
		const bool won = detail::wins(m_spinBet, m_spinNumber, m_result);
		if (won) {
			const uint64_t gain = uint64_t(m_spinStake) * uint64_t(detail::multiplier(m_spinBet) - 1);
			const uint32_t after = uint32_t(std::min<uint64_t>(uint64_t(now) + gain, money.maximum()));
			if (money.write(after)) {
				m_lastMoney = after;
				say(pocket + " : GAGN\x02 +" + detail::money(after - now), 120, 230, 140);
			} else {
				say("ERREUR : ARGENT NON MODIFI\x02", 255, 110, 110);
			}
		} else {
			const uint32_t after = now > m_spinStake ? now - m_spinStake : 0;
			if (money.write(after)) {
				m_lastMoney = after;
				say(pocket + " : PERDU -" + detail::money(now - after), 255, 120, 120);
			} else {
				say("ERREUR : ARGENT NON MODIFI\x02", 255, 110, 110);
			}
		}
	}

	std::mt19937 m_rng;
	bool m_open = false;
	State m_state = State::Betting;
	uint32_t m_frame = 0;
	uint32_t m_held = 0;
	int m_selectFrames = 0;
	int m_passSelect = 0;
	bool m_waitRelease = false;

	int m_bet = detail::Red;
	int m_number = 17;
	int m_stake = 3;                // 1 000
	bool m_moneyKnown = false;
	uint32_t m_lastMoney = 0;

	double m_position = 0;
	double m_spinFrom = 0, m_spinTo = 0;
	int m_spinFrame = 0, m_resultFrame = 0;
	uint32_t m_spinStake = 0;
	int m_spinBet = 0, m_spinNumber = 0;
	int m_result = 0, m_lastResult = -1;
	int m_forced = -1;

	std::string m_message;
	uint8_t m_messageColor[3] = { 255, 255, 255 };
};

} // namespace CoopRoulette
