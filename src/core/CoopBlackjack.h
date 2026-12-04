/* Pokemon Coop: the blackjack mod, shared by the three emulators (melonDS, mGBA, Azahar).
 *
 * A blackjack table where the player bets the game's own money.  Hold Start for half a second
 * to sit down (a short press still reaches the game); while it is open, the game receives no
 * key.  Six decks, the dealer stands on every 17, a blackjack pays 3 to 2, doubling on the first
 * two cards; no split, no insurance.  The money is read before the deal and written once, when
 * the hand is over.
 *
 * Casino puts it together with the roulette (CoopRoulette.h, Select): the emulators keep the
 * roulette's calls (filter, between, isOpen, draw, debug) and get both, each one when its mod
 * is on (POKECOOP_MODS: roulette, blackjack).
 *
 * Header only, standard C++14, no dependency.  The copies in each emulator's mod are made by
 * dev/mods/sync.sh: edit this one.
 *
 * This program is free software: you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation, either version 2
 * of the License, or (at your option) any later version.
 */
#pragma once

#include "CoopRoulette.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace CoopBlackjack {

using CoopRoulette::Money;
using namespace CoopRoulette;  // the keys

namespace detail {

// Suits, 5 x 7 like the roulette's font: spades, hearts, diamonds, clubs.
constexpr uint8_t kSuits[4][7] = {
	{ 0x04, 0x0E, 0x1F, 0x1F, 0x15, 0x04, 0x0E },
	{ 0x00, 0x0A, 0x1F, 0x1F, 0x0E, 0x04, 0x00 },
	{ 0x04, 0x0E, 0x1F, 0x1F, 0x0E, 0x04, 0x00 },
	{ 0x0E, 0x0E, 0x15, 0x1F, 0x15, 0x04, 0x0E },
};

// A card is 0 to 51: rank (0 = ace ... 9 = ten, 10 to 12 = jack, queen, king) and suit.
inline int rank(int card) {
	return card % 13;
}
inline int suit(int card) {
	return card / 13;
}
inline const char* rankName(int card) {
	static const char* const names[] = { "A", "2", "3", "4", "5", "6", "7", "8", "9", "10", "V", "D", "R" };
	return names[rank(card)];
}

// Total of a hand, an ace counting 11 when it does not bust.  soft: an ace counts 11.
inline int total(const std::vector<int>& hand, bool* soft = nullptr) {
	int sum = 0, aces = 0;
	for (int c : hand) {
		const int r = rank(c);
		sum += r == 0 ? 1 : std::min(r + 1, 10);
		aces += r == 0;
	}
	const bool high = aces > 0 && sum + 10 <= 21;
	if (soft) {
		*soft = high;
	}
	return high ? sum + 10 : sum;
}

inline bool isBlackjack(const std::vector<int>& hand) {
	return hand.size() == 2 && total(hand) == 21;
}

} // namespace detail

class Blackjack {
public:
	static constexpr int kHoldFrames = 30;
	static constexpr int kDealerStep = 26;      // frames between two dealer cards
	static constexpr int kDecks = 6;

	Blackjack() : m_rng(std::random_device{}() ^ uint32_t(std::chrono::steady_clock::now().time_since_epoch().count())) {}

	bool isOpen() const { return m_open; }

	// The keys the game may see between two frames (mGBA): as the last filter() gave.
	uint32_t between(uint32_t keys) const {
		if (m_open || m_waitRelease) {
			return 0;
		}
		return (keys & ~KeyStart) | (m_passStart > 0 ? uint32_t(KeyStart) : 0u);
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

	// Draws the table in a w x h area (240 x 160 at least; a Game Boy's 160 x 144 gets a compact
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
		p.fill(left, top, W, H, 14, 70, 44);                      // the felt
		p.frame(left, top, W, H, 214, 172, 74);
		p.text(left + W / 2 - 54, top + (small ? 4 : 5), "BLACKJACK", 255, 214, 102, 2);

		const bool hidden = m_state == State::Player;
		int y = top + (small ? 19 : 23);
		std::string dealer = "CROUPIER";
		if (!m_dealer.empty()) {
			dealer += " " + (hidden ? std::string("?") : std::to_string(detail::total(m_dealer)));
		}
		p.text(left + 8, y, dealer, 200, 230, 210, 1);
		hand(p, left + 8, y + 9, m_dealer, hidden, small);
		y += small ? 43 : 52;
		std::string player = "TOI";
		if (!m_player.empty()) {
			player += " " + std::to_string(detail::total(m_player));
		}
		if (m_doubled) {
			player += "  DOUBL\x02";
		}
		p.text(left + 8, y, player, 200, 230, 210, 1);
		hand(p, left + 8, y + 9, m_player, false, small);

		const uint32_t stake = m_state == State::Betting ? stakeValue(m_lastMoney) : m_handStake;
		const bool tooMuch = m_moneyKnown && m_state == State::Betting && stake > m_lastMoney;
		y = top + (small ? 105 : 127);
		p.text(left + 8, y, "ARGENT", 150, 200, 170, 1);
		p.text(left + (small ? 50 : 50), y, m_moneyKnown ? CoopRoulette::detail::money(m_lastMoney) : std::string("?"), 255, 255, 255, 1);
		if (small) {
			y += 10;
			p.text(left + 8, y, "MISE", 150, 200, 170, 1);
			p.text(left + 50, y, CoopRoulette::detail::money(stake), 255, tooMuch ? 110 : 255, tooMuch ? 110 : 255, 1);
		} else {
			p.text(left + 128, y, "MISE", 150, 200, 170, 1);
			p.text(left + 158, y, CoopRoulette::detail::money(stake), 255, tooMuch ? 110 : 255, tooMuch ? 110 : 255, 1);
		}
		y += small ? 11 : 11;
		if (!m_message.empty()) {
			std::vector<std::string> lines{ m_message };
			const size_t cut = m_message.find(" : ");
			if (small && int(m_message.size()) * 6 > W - 12 && cut != std::string::npos) {
				lines = { m_message.substr(0, cut), m_message.substr(cut + 3) };
			}
			for (const std::string& line : lines) {
				p.text(left + 8, y, line, m_messageColor[0], m_messageColor[1], m_messageColor[2], 1);
				y += 9;
			}
		} else if (m_state == State::Player) {
			p.text(left + (small ? 4 : 8), y, canDouble() ? (small ? "A CARTE B RESTER R DOUBLE" : "A CARTE  B RESTER  R DOUBLER") : "A CARTE  B RESTER", 255, 214, 102, 1);
		} else if (m_state == State::Betting) {
			if (small) {
				p.text(left + 8, y, "L R MISE  A DONNER", 255, 214, 102, 1);
				p.text(left + 8, y + 9, "B QUITTER", 255, 214, 102, 1);
			} else {
				p.text(left + 8, y, "L R MISE  A DONNER  B QUITTER", 255, 214, 102, 1);
			}
		}
	}

	std::string debug() const {
		const char* states[] = { "mise", "joueur", "croupier", "resultat" };
		std::string s = std::string("blackjack open=") + (m_open ? "1" : "0") + " etat=" + states[int(m_state)] +
		                " mise=" + std::to_string(m_handStake) + " joueur=" + cards(m_player) + " croupier=" + cards(m_dealer) +
		                " argent=" + (m_moneyKnown ? std::to_string(m_lastMoney) : std::string("?"));
		if (!m_message.empty()) {
			s += " message=\"" + m_message + "\"";
		}
		return s;
	}

	// For the test labs: the next cards dealt, in order (then the shoe again).
	void stackNext(const std::vector<int>& cards) { m_stacked.assign(cards.begin(), cards.end()); }

	// Drawing helpers, also used by the casino's banner.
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
		void frame(int x, int y, int fw, int fh, uint8_t r, uint8_t g, uint8_t b) const {
			fill(x, y, fw, 1, r, g, b);
			fill(x, y + fh - 1, fw, 1, r, g, b);
			fill(x, y, 1, fh, r, g, b);
			fill(x + fw - 1, y, 1, fh, r, g, b);
		}
		void bits(int x, int y, const uint8_t* rows, uint8_t r, uint8_t g, uint8_t b) const {
			for (int row = 0; row < 7; row++) {
				for (int col = 0; col < 5; col++) {
					if (rows[row] & (0x10 >> col)) {
						dot(x + col, y + row, r, g, b);
					}
				}
			}
		}
		void text(int x, int y, const std::string& s, uint8_t r, uint8_t g, uint8_t b, int scale) const {
			for (size_t i = 0; i < s.size(); i++) {
				const uint8_t* rows = CoopRoulette::detail::glyph(s[i]);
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

private:
	enum class State { Betting, Player, Dealer, Result };

	// A row of cards, closer together when there are many.
	template <typename Put>
	void hand(const Painter<Put>& p, int x, int y, const std::vector<int>& cards, bool hideSecond, bool small = false) const {
		const int n = int(cards.size());
		const int cw = small ? 22 : 24, ch = small ? 30 : 32;
		const int step = small ? (n <= 6 ? 25 : std::max(4, (160 - 16 - cw) / std::max(1, n - 1))) : (n <= 8 ? 27 : 216 / n);
		for (int i = 0; i < n; i++) {
			const int cx = x + i * step;
			if (hideSecond && i == 1) {
				p.fill(cx, y, cw, ch, 40, 60, 140);
				p.frame(cx, y, cw, ch, 230, 230, 240);
				p.frame(cx + 3, y + 3, cw - 6, ch - 6, 120, 150, 220);
				continue;
			}
			const int c = cards[i];
			const bool red = detail::suit(c) == 1 || detail::suit(c) == 2;
			const uint8_t r = red ? 200 : 20, g = red ? 30 : 20, b = red ? 40 : 30;
			p.fill(cx, y, cw, ch, 250, 250, 245);
			p.frame(cx, y, cw, ch, 90, 90, 90);
			p.text(cx + 3, y + 3, detail::rankName(c), r, g, b, 1);
			p.bits(cx + (small ? 8 : 10), y + (small ? 17 : 16), detail::kSuits[detail::suit(c)], r, g, b);
		}
	}

	static std::string cards(const std::vector<int>& hand) {
		std::string s;
		for (int c : hand) {
			s += std::string(s.empty() ? "" : ",") + detail::rankName(c) + "SHDC"[detail::suit(c)];
		}
		return s.empty() ? "-" : s;
	}

	uint32_t filterClosed(uint32_t keys, Money& money) {
		if (m_waitRelease) {
			if (keys) {
				return 0;
			}
			m_waitRelease = false;
		}
		// Start is kept back while it may be the start of a long press.
		if (keys & KeyStart) {
			m_startFrames++;
			if (m_startFrames >= kHoldFrames) {
				openNow(money);
				return 0;
			}
			return keys & ~KeyStart;
		}
		uint32_t out = keys;
		if (m_startFrames > 0 && m_startFrames < kHoldFrames) {
			m_passStart = 6;            // a short press: the game gets its Start after all
		}
		m_startFrames = 0;
		if (m_passStart > 0) {
			m_passStart--;
			out |= KeyStart;
		}
		return out;
	}

	void openNow(Money& money) {
		m_open = true;
		m_state = State::Betting;
		m_startFrames = 0;
		m_held = ~0u;                   // keys already down do not count as presses
		m_player.clear();
		m_dealer.clear();
		m_doubled = false;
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
		const uint32_t s = CoopRoulette::detail::kStakes[m_stake];
		return s ? s : money;
	}

	bool canDouble() const {
		return m_state == State::Player && m_player.size() == 2 && !m_doubled && m_moneyKnown && uint64_t(m_handStake) * 2 <= m_lastMoney;
	}

	void say(const std::string& text, uint8_t r, uint8_t g, uint8_t b) {
		m_message = text;
		m_messageColor[0] = r;
		m_messageColor[1] = g;
		m_messageColor[2] = b;
	}

	int nextCard() {
		if (!m_stacked.empty()) {
			const int c = m_stacked.front();
			m_stacked.erase(m_stacked.begin());
			return ((c % 52) + 52) % 52;
		}
		if (m_shoe.size() < 52) {       // a fresh shoe when a quarter is left
			m_shoe.clear();
			for (int d = 0; d < kDecks; d++) {
				for (int c = 0; c < 52; c++) {
					m_shoe.push_back(c);
				}
			}
			std::shuffle(m_shoe.begin(), m_shoe.end(), m_rng);
		}
		const int c = m_shoe.back();
		m_shoe.pop_back();
		return c;
	}

	void update(uint32_t pressed, Money& money) {
		switch (m_state) {
		case State::Betting:
		case State::Result:
			if (m_frame % 30 == 0) {
				refresh(money);
			}
			if (pressed & (KeyB | KeySelect)) {
				close();
				return;
			}
			if (pressed & KeyR) {
				m_stake = std::min(m_stake + 1, CoopRoulette::detail::kStakeCount - 1);
				backToBetting();
			}
			if (pressed & KeyL) {
				m_stake = std::max(m_stake - 1, 0);
				backToBetting();
			}
			if (pressed & (KeyA | KeyStart)) {
				deal(money);
			}
			return;
		case State::Player:
			if (pressed & KeyA) {
				m_player.push_back(nextCard());
				if (detail::total(m_player) > 21) {
					settle(money);
				} else if (detail::total(m_player) == 21) {
					toDealer();
				}
			} else if (pressed & KeyB) {
				toDealer();
			} else if ((pressed & KeyR) && canDouble()) {
				m_doubled = true;
				m_handStake *= 2;
				m_player.push_back(nextCard());
				if (detail::total(m_player) > 21) {
					settle(money);
				} else {
					toDealer();
				}
			}
			return;
		case State::Dealer:
			if (++m_dealerFrame < kDealerStep) {
				return;
			}
			m_dealerFrame = 0;
			if (detail::total(m_dealer) < 17) {
				m_dealer.push_back(nextCard());
			} else {
				settle(money);
			}
			return;
		}
	}

	void backToBetting() {
		if (m_state == State::Result) {
			m_state = State::Betting;
			m_player.clear();
			m_dealer.clear();
			m_doubled = false;
			m_message.clear();
		}
	}

	void deal(Money& money) {
		backToBetting();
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
		m_handStake = stake;
		m_doubled = false;
		m_message.clear();
		m_player = { nextCard() };
		m_dealer = { nextCard() };
		m_player.push_back(nextCard());
		m_dealer.push_back(nextCard());
		if (detail::isBlackjack(m_player) || detail::isBlackjack(m_dealer)) {
			settle(money);              // the dealer looks at once: nothing to play
			return;
		}
		m_state = State::Player;
	}

	void toDealer() {
		m_state = State::Dealer;
		m_dealerFrame = 0;
	}

	// The hand is over: what the player wins or loses, written once.
	void settle(Money& money) {
		m_state = State::Result;
		const int me = detail::total(m_player), dealer = detail::total(m_dealer);
		const bool myBj = detail::isBlackjack(m_player), dealerBj = detail::isBlackjack(m_dealer);
		int64_t net = 0;
		std::string what;
		if (me > 21) {
			net = -int64_t(m_handStake);
			what = "TU D\x02PASSES 21";
		} else if (myBj && dealerBj) {
			what = "DEUX BLACKJACKS : \x02GALIT\x02";
		} else if (myBj) {
			net = int64_t(m_handStake) * 3 / 2;
			what = "BLACKJACK !";
		} else if (dealerBj) {
			net = -int64_t(m_handStake);
			what = "BLACKJACK DU CROUPIER";
		} else if (dealer > 21) {
			net = m_handStake;
			what = "LE CROUPIER SAUTE";
		} else if (me > dealer) {
			net = m_handStake;
			what = std::to_string(me) + " CONTRE " + std::to_string(dealer);
		} else if (me < dealer) {
			net = -int64_t(m_handStake);
			what = std::to_string(me) + " CONTRE " + std::to_string(dealer);
		} else {
			what = "\x02GALIT\x02 " + std::to_string(me);
		}
		refresh(money);
		if (!m_moneyKnown) {
			say(money.missing(), 255, 150, 110);
			return;
		}
		const uint32_t now = m_lastMoney;
		const int64_t wanted = int64_t(now) + net;
		const uint32_t after = uint32_t(std::max<int64_t>(0, std::min<int64_t>(wanted, money.maximum())));
		if (after != now && !money.write(after)) {
			say("ERREUR : ARGENT NON MODIFI\x02", 255, 110, 110);
			return;
		}
		m_lastMoney = after;
		if (after > now) {
			say(what + " : +" + CoopRoulette::detail::money(after - now), 120, 230, 140);
		} else if (after < now) {
			say(what + " : -" + CoopRoulette::detail::money(now - after), 255, 120, 120);
		} else {
			say(what, 230, 230, 230);
		}
	}

	std::mt19937 m_rng;
	bool m_open = false;
	State m_state = State::Betting;
	uint32_t m_frame = 0;
	uint32_t m_held = 0;
	int m_startFrames = 0;
	int m_passStart = 0;
	bool m_waitRelease = false;

	int m_stake = 3;                    // 1 000
	bool m_moneyKnown = false;
	uint32_t m_lastMoney = 0;
	uint32_t m_handStake = 0;
	bool m_doubled = false;
	int m_dealerFrame = 0;
	std::vector<int> m_shoe, m_stacked;
	std::vector<int> m_player, m_dealer;

	std::string m_message;
	uint8_t m_messageColor[3] = { 255, 255, 255 };
};

// The roulette (Select) and the blackjack (Start) behind the roulette's calls, each one only
// when its mod is on.  One open at a time.
// The casino also gives the money the player asked for in the launcher (Mods of the party):
// POKECOOP_MONEY_ADD is "<token> <amount>".  It is added once the game is being played (timed
// money: its clock runs), and counts when the game then reads the new amount.  The DS games
// have no such clock: their title screen already holds the save's money, and "Continue" loads
// it again.  So the money given is watched: back to exactly the amount before, it is given
// again; any other change (the player plays, a table of the casino opens) ends the watch.  argent.txt, in the
// party's directory (POKECOOP_MOD_STATE), keeps the tokens already given ("<token> <amount>
// <before> <after>"): the launcher reads it to know the gift is done, and a gift never comes
// twice, even when the game is started again without the launcher.
class Casino {
public:
	// From POKECOOP_MODS, POKECOOP_MONEY_ADD and POKECOOP_MOD_STATE.
	void configure() {
		const char* mods = std::getenv("POKECOOP_MODS");
		m_rouletteOn = mods && std::strstr(mods, "roulette");
		m_blackjackOn = mods && std::strstr(mods, "blackjack");
		m_gift = 0;
		const char* gift = std::getenv("POKECOOP_MONEY_ADD");
		const char* dir = std::getenv("POKECOOP_MOD_STATE");
		char token[64] = {};
		unsigned long amount = 0;
		// Without the party's directory there is no record: nothing is given.
		if (gift && dir && *dir && std::sscanf(gift, "%63s %lu", token, &amount) == 2 && amount > 0) {
			m_giftToken = token;
			m_giftFile = std::string(dir) + "/argent.txt";
			m_gift = uint32_t(std::min<unsigned long>(amount, 9999999));
			if (given(m_giftFile, m_giftToken)) {
				m_gift = 0;
			}
		}
	}
	bool any() const { return m_rouletteOn || m_blackjackOn || m_gift; }
	bool rouletteOn() const { return m_rouletteOn; }
	bool blackjackOn() const { return m_blackjackOn; }
	uint32_t giftPending() const { return m_gift; }

	bool isOpen() const { return m_roulette.isOpen() || m_blackjack.isOpen(); }
	// Something to draw: a table, or the banner of the money given.
	bool showing() const { return isOpen() || m_bannerFrames > 0; }

	// The token is in argent.txt.
	static bool given(const std::string& path, const std::string& token) {
		FILE* f = file::open(path, "r");
		if (!f) {
			return false;
		}
		char line[160];
		bool found = false;
		while (!found && std::fgets(line, sizeof(line), f)) {
			char t[64] = {};
			found = std::sscanf(line, "%63s", t) == 1 && token == t;
		}
		std::fclose(f);
		return found;
	}

	uint32_t between(uint32_t keys) const {
		if (isOpen()) {
			return 0;
		}
		if (m_blackjackOn) {
			keys = m_blackjack.between(keys);
		}
		if (m_rouletteOn) {
			keys = m_roulette.between(keys);
		}
		return keys;
	}

	uint32_t filter(uint32_t keys, Money& money) {
		if (m_bannerFrames > 0) {
			m_bannerFrames--;
		}
		if (isOpen()) {
			m_watching = false;     // the tables change the money
		} else if (m_gift) {
			give(money);
		} else if (m_watching) {
			watch(money);
		}
		if (m_blackjackOn && !m_roulette.isOpen()) {
			keys = m_blackjack.filter(keys, money);
		}
		if (m_rouletteOn && !m_blackjack.isOpen()) {
			keys = m_roulette.filter(keys, money);
		}
		return keys;
	}

	template <typename Put>
	void draw(int w, int h, Put put) const {
		m_roulette.draw(w, h, put);
		m_blackjack.draw(w, h, put);
		if (m_bannerFrames > 0 && !isOpen()) {
			Blackjack::Painter<Put> p{ w, h, put };
			// Below the Soul Link's banners (CoopNuzlocke.h, from the top edge).
			const int bw = std::min(200, w - 8), left = std::max(0, (w - bw) / 2), top = std::min(42, std::max(0, h - 30));
			p.fill(left, top, bw, 30, 14, 70, 44);
			p.frame(left, top, bw, 30, 214, 172, 74);
			p.text(left + (bw - int(m_banner.size()) * 6) / 2, top + 6, m_banner, 120, 230, 140, 1);
			const std::string save = "SAUVEGARDE POUR LE GARDER";
			p.text(left + (bw - int(save.size()) * 6) / 2, top + 18, save, 255, 214, 102, 1);
		}
	}

	std::string debug() const {
		std::string s;
		if (m_rouletteOn) {
			s += m_roulette.debug();
		}
		if (m_blackjackOn) {
			s += (s.empty() ? "" : " | ") + m_blackjack.debug();
		}
		if (m_gift || !m_giftFile.empty()) {
			s += (s.empty() ? "" : " | ") + std::string("gift=") + std::to_string(m_gift) + " banner=" + std::to_string(m_bannerFrames) +
			     " watch=" + std::to_string(m_watching);
		}
		return s;
	}

	void forceNext(int number) { m_roulette.forceNext(number); }
	void stackNext(const std::vector<int>& cards) { m_blackjack.stackNext(cards); }

	CoopRoulette::Roulette& roulette() { return m_roulette; }
	Blackjack& blackjack() { return m_blackjack; }

private:
	// Tried twice a second until the money can be read.
	void give(Money& money) {
		if (m_giftWait > 0) {
			m_giftWait--;
			return;
		}
		m_giftWait = 30;
		// Not before the clock runs: the game is then being played.
		uint32_t now = 0;
		if (money.timed()) {
			if (!money.clock(now)) {
				m_clockSeen = false;
				return;
			}
			if (!m_clockSeen || now <= m_clockStart) {
				m_clockSeen = true;
				m_clockStart = now;     // also when a game loaded later goes back in time
				return;
			}
		}
		uint32_t before = 0;
		if (!money.read(before)) {
			return;
		}
		const uint32_t after = uint32_t(std::min<uint64_t>(uint64_t(before) + m_gift, money.maximum()));
		// The record first: if it cannot be kept, the money is not given (it would come again).
		FILE* f = file::open(m_giftFile, "a");
		if (!f) {
			return;
		}
		uint32_t check = 0;
		const bool ok = after == before || (money.write(after) && money.read(check) && check == after);
		if (ok) {
			std::fprintf(f, "%s %u %u %u\n", m_giftToken.c_str(), unsigned(m_gift), unsigned(before), unsigned(after));
		}
		std::fclose(f);
		if (!ok) {
			return;
		}
		m_gift = 0;
		m_banner = after > before ? "ARGENT AJOUTE : +" + CoopRoulette::detail::money(after - before)
		                          : std::string("ARGENT DEJA AU MAXIMUM");
		m_bannerFrames = 300;
		m_watching = after != before;
		m_before = before;
		m_after = after;
	}

	// After the gift: the game loading its save again brings back the money before.
	void watch(Money& money) {
		if (m_giftWait > 0) {
			m_giftWait--;
			return;
		}
		m_giftWait = 30;
		uint32_t now = 0;
		if (!money.read(now) || now == m_after) {
			return;
		}
		if (now != m_before) {
			m_watching = false;     // the player is playing: the money is theirs
			return;
		}
		uint32_t check = 0;
		if (money.write(m_after) && money.read(check) && check == m_after) {
			m_bannerFrames = 300;
		}
	}

	bool m_rouletteOn = false;
	bool m_blackjackOn = false;
	CoopRoulette::Roulette m_roulette;
	Blackjack m_blackjack;
	uint32_t m_gift = 0;            // still to give
	std::string m_giftToken, m_giftFile;
	int m_giftWait = 0;
	bool m_clockSeen = false;       // the play time, when first read
	uint32_t m_clockStart = 0;
	bool m_watching = false;        // the money given, while the game may load its save again
	uint32_t m_before = 0, m_after = 0;
	std::string m_banner;
	int m_bannerFrames = 0;
};

} // namespace CoopBlackjack
