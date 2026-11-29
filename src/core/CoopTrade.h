/* Pokemon Coop: the menu between two players, shared by the emulators (melonDS, mGBA, Azahar).
 *
 * A pressed on the map in front of another player opens a menu on that player:
 *   ECHANGER    each player picks a Pokemon of the party, both see the two, both confirm: the two
 *               Pokemon change hands at once, without going to a Pokemon Center
 *   COMBATTRE   where the mod can (Emerald, Fire Red, Ruby...): both accept, each sends its party,
 *               and each player battles the other's party at once; nothing of it stays (party,
 *               money, no whiteout).  In Emerald it is the game's own link battle, the mod as the
 *               cable (Link messages): each player chooses its own moves.  Elsewhere the game
 *               leads the other's party.  Where the mod cannot: says how to battle in this game
 * While the menu or a trade is open the game gets no key.
 *
 * The trade is done here, not by the game's link: each emulator reads and writes the game's own
 * party record (CoopTrade::Game), which travels whole.  The one who asked decides: once both have
 * confirmed, it writes its own party, then tells the other to write its own ("commit").  A
 * confirmation can be taken back until then; the other player's stays binding until the one who
 * asked releases it, so both never disagree on whether the trade happened.
 *
 * Messages go to every player of the room; each carries the number of the player it is for.
 *   [version][op][to][arg][payload]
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
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace CoopTrade {

// A Pokemon of the party, as the menu shows it and as it travels.
struct Mon {
	std::string name;           // in the capitals the 5 x 7 font has (caps())
	int level = 0;
	bool egg = false;
	bool fit = false;           // can fight: not an egg, HP left
	std::vector<uint8_t> data;  // the game's own party record, whole
};

// What each emulator gives: its player's game.
struct Game {
	virtual ~Game() = default;
	// On the map with nothing open: A in front of a player opens the menu, and a party slot can
	// be written.
	virtual bool free() = 0;
	// The number of the player one step ahead, the way the hero looks (or on the hero's own
	// square); -1 when there is none.
	virtual int facing() = 0;
	// A player's name; empty once that player is gone.
	virtual std::string peerName(int peer) = 0;
	// The party now, with its records.  False when it cannot be read with confidence.
	virtual bool party(std::vector<Mon>& out) = 0;
	// A record received from another player is one this game can hold (size, checksum).
	virtual bool valid(const std::vector<uint8_t>& data) = 0;
	// Puts a received record in a party slot.  True when it is written and reads back.
	virtual bool give(int slot, const std::vector<uint8_t>& data) = 0;
	// After give: the species the received Pokemon became on arrival (a trade evolution, as the
	// game does after a trade), in capitals; empty when it did not.
	virtual std::string evolved() { return {}; }
	// The games that share their party records have the same number.
	virtual uint32_t family() const = 0;
	// How two players battle in this game, in capitals, lines cut with '\n'; null when the game
	// has no way yet.
	virtual const char* battleHint() const { return nullptr; }
	// A battle against another player's party, led by the game, the mod putting everything back
	// after: whether this game can, then start it (on the field, free), then how it went.
	virtual bool canBattle() { return false; }
	virtual bool startBattle(const std::vector<Mon>& theirs, const std::string& name) { (void)theirs; (void)name; return false; }
	// -1 not over yet; 0 it never took place; 1 won, 2 lost, 3 draw (or ran).
	virtual int battleOutcome() { return 0; }
	// A battle through the game's own link (Emerald): the mod carries the link's blocks between
	// the two games.  The role first (0: the one who asked, 1: the other), then each frame of the
	// battle the blocks to send, and the blocks the other game sent.
	virtual void battleLinkRole(int id) { (void)id; }
	virtual bool battleLinkOut(std::vector<uint8_t>& out) { (void)out; return false; }
	virtual void battleLinkIn(const std::vector<uint8_t>& data) { (void)data; }
	// The other player left a battle through the link (gone from the room, or silent for a minute):
	// the game ends it on its own, as if they had run.
	virtual void battlePeerGone() {}
	// A new session with someone: what the last one's link said is gone.
	virtual void battleLinkNew() {}
	// The bubbles over the players' heads (Session::emote) are drawn in this game: the menu then
	// offers SALUER.
	virtual bool canEmote() { return false; }
};

// A name in the letters the 5 x 7 font has, from UTF-8: capitals, accents dropped.
inline std::string caps(const std::string& utf8, size_t most = 12) {
	std::string out;
	for (size_t i = 0; i < utf8.size() && out.size() < most;) {
		const unsigned char c = static_cast<unsigned char>(utf8[i]);
		uint32_t cp = c;
		int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
		if (extra) {
			cp = c & (0x3F >> extra);
		}
		i++;
		for (; extra > 0 && i < utf8.size(); extra--, i++) {
			cp = (cp << 6) | (static_cast<unsigned char>(utf8[i]) & 0x3F);
		}
		if (cp >= 'a' && cp <= 'z') {
			out += char(cp - 32);
		} else if ((cp >= 'A' && cp <= 'Z') || (cp >= '0' && cp <= '9') || cp == ' ' || cp == '-' || cp == '.' || cp == '\'' || cp == '!' || cp == '?') {
			out += char(cp);
		} else if (cp == 0xC9 || cp == 0xE9) {
			out += '\x02';                                              // É
		} else if (cp == 0xC7 || cp == 0xE7) {
			out += '\x03';                                              // Ç
		} else if ((cp >= 0xC0 && cp <= 0xC5) || (cp >= 0xE0 && cp <= 0xE5)) {
			out += 'A';
		} else if ((cp >= 0xC8 && cp <= 0xCB) || (cp >= 0xE8 && cp <= 0xEB)) {
			out += 'E';
		} else if ((cp >= 0xCC && cp <= 0xCF) || (cp >= 0xEC && cp <= 0xEF)) {
			out += 'I';
		} else if (cp == 0xD1 || cp == 0xF1) {
			out += 'N';
		} else if ((cp >= 0xD2 && cp <= 0xD6) || (cp >= 0xF2 && cp <= 0xF6)) {
			out += 'O';
		} else if ((cp >= 0xD9 && cp <= 0xDC) || (cp >= 0xF9 && cp <= 0xFC)) {
			out += 'U';
		} else if (cp == 0x152 || cp == 0x153) {
			out += "OE";
		} else if (cp == 0x2642) {
			out += 'M';                                                 // the male sign of Nidoran
		} else if (cp == 0x2640) {
			out += 'F';
		}
	}
	while (!out.empty() && out.back() == ' ') {
		out.pop_back();
	}
	return out;
}

class Session {
public:
	enum : int {
		kVersion = 3,               // 2: Link messages numbered, acknowledged (LinkAck), sent again; 3: the DS link (real one against one)
		kAnswerFrames = 30 * 60,    // the other player has this long to answer
		kPromptFrames = 20 * 60,    // and sees the question this long
		kSilenceFrames = 8 * 60,    // no word from the other player for this long: the link is gone
		kPingFrames = 60,
		kBannerFrames = 300,
		kEmoteFrames = 150,         // a bubble over a player's head stays this long
		kHintFrames = 20,           // in front of another player this long: "A : MENU AVEC ...", for 5 seconds
		kGameFirstFrames = 20,      // A in front of a player goes to the game first: the menu only if it stays free this long
		kAfterBusyFrames = 30,      // and never this soon after a dialogue of the game (A pressed to close it)
		kMostData = 1024,
		kLinkResendFrames = 3 * 60, // a Link message not acknowledged this long goes again (a reconnection lost it)
		kLinkAckFrames = 10,        // acknowledgements at most this often
		kGoneFrames = 60 * 60,      // in a battle through the link, the other player away this long: they left it
	};
	enum Op : uint8_t { Ask = 1, Answer, Offer, Withdraw, Release, Confirm, Commit, Cancel, Ping, Team, Result, News, Emote, Link, LinkAck };
	// The bubbles above a player's head (Emote), as in the games: 1 "!", 2 "?", 3 a heart, 4 a
	// note, 5 "...".
	static constexpr int kEmotes = 5;
	static const char* emoteName(int id) {
		static const char* const names[kEmotes + 1] = { "", "!", "?", "COEUR", "NOTE", "..." };
		return id >= 1 && id <= kEmotes ? names[id] : "";
	}
	// What a player's game tells the others (News): a Pokemon caught, one evolved, an egg hatched,
	// a badge won, a grand trial passed (Alola).  The words are put together where it is shown;
	// a kind a version does not know shows nothing there.
	enum NewsKind : uint8_t { Caught = 1, Evolved, Hatched, Badge, Trial };
	static constexpr int kMaxSeats = 8;
	enum State { Idle, Menu, Asking, Prompt, Choose, Offered, Sealed, Info, Ready, Fighting };

	// The player's own number in the room (-1: not in a room), each frame before filter().
	void setMe(int me) {
		m_me = me;
	}
	// The menu has the keys (the game gets none); in a battle the game has them.
	bool isOpen() const {
		return m_state != Idle && m_state != Fighting;
	}
	bool fighting() const {
		return m_state == Fighting;
	}
	// Tells every other player of the room (shown to them in a banner, one after the other).
	// `number`: the badges' count, or 1 for a shiny; `a` and `b`: species names, UTF-8.
	void news(Game& game, NewsKind kind, uint8_t number, const std::string& a, const std::string& b = std::string()) {
		if (m_me < 0) {
			return;
		}
		std::vector<uint8_t> p{ uint8_t(kind), number };
		const std::string words = a + "\n" + b;
		p.insert(p.end(), words.begin(), words.end());
		for (int s = 0; s < kMaxSeats; s++) {
			if (s != m_me && !game.peerName(s).empty()) {
				send(News, 0, p, s);
			}
		}
	}
	// A bubble over this player's head, for everyone in the room (and here).
	void emote(Game& game, uint8_t id) {
		if (m_me < 0 || m_me >= kMaxSeats || id < 1 || id > kEmotes) {
			return;
		}
		m_emote[m_me] = id;
		m_emoteFrames[m_me] = kEmoteFrames;
		for (int s = 0; s < kMaxSeats; s++) {
			if (s != m_me && !game.peerName(s).empty()) {
				send(Emote, id, {}, s);
			}
		}
	}
	// Another panel has the keys this frame (filter() is not called): no hint under it, and the
	// bubbles over the players still go after their time.
	void elsewhere() {
		m_facingFrames = 0;
		m_facingSeat = -1;
		m_pendingFrames = 0;
		for (int s = 0; s < kMaxSeats; s++) {
			if (m_emoteFrames[s] > 0) {
				m_emoteFrames[s]--;
			}
		}
	}
	// The bubble over a seat's player now (0: none).
	int emoteOf(int seat) const {
		return seat >= 0 && seat < kMaxSeats && m_emoteFrames[seat] > 0 ? m_emote[seat] : 0;
	}
	// A bubble whose tail ends at (x, bottom): 15 x 13 and a tail of 3.
	template <typename Put>
	static void drawEmote(int w, int h, Put put, int x, int bottom, int id) {
		static const uint8_t icons[kEmotes + 1][7] = {
			{ 0 },
			{ 0x08, 0x08, 0x08, 0x08, 0x08, 0x00, 0x08 },   // !
			{ 0x1C, 0x22, 0x02, 0x0C, 0x08, 0x00, 0x08 },   // ?
			{ 0x36, 0x7F, 0x7F, 0x7F, 0x3E, 0x1C, 0x08 },   // heart
			{ 0x0F, 0x09, 0x09, 0x09, 0x3B, 0x7B, 0x30 },   // note
			{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x55 },   // ...
		};
		if (id < 1 || id > kEmotes) {
			return;
		}
		CoopBlackjack::Blackjack::Painter<Put> p{ w, h, put };
		const int left = x - 7, top = bottom - 16;
		p.fill(left + 1, top, 13, 13, 250, 250, 250);
		p.fill(left, top + 1, 15, 11, 250, 250, 250);
		p.fill(left + 1, top, 13, 1, 40, 40, 48);
		p.fill(left + 1, top + 12, 13, 1, 40, 40, 48);
		p.fill(left, top + 1, 1, 11, 40, 40, 48);
		p.fill(left + 14, top + 1, 1, 11, 40, 40, 48);
		for (int i = 0; i < 3; i++) {                        // the tail
			p.fill(x - 2 + i, top + 13 + i, 5 - 2 * i, 1, 250, 250, 250);
			p.dot(x - 3 + i, top + 13 + i, 40, 40, 48);
			p.dot(x + 3 - i, top + 13 + i, 40, 40, 48);
		}
		const bool red = id == 3;
		for (int row = 0; row < 7; row++) {
			for (int col = 0; col < 7; col++) {
				if (icons[id][row] & (0x40 >> col)) {
					p.dot(left + 4 + col, top + 3 + row, red ? 220 : 30, red ? 40 : 30, red ? 60 : 40);
				}
			}
		}
	}
	// The words of a piece of news, two lines.
	static std::string newsText(const std::string& who, uint8_t kind, uint8_t number, const std::string& a, const std::string& b) {
		switch (kind) {
		case Caught:
			return who + " A ATTRAP\x02\n" + a + (number == 1 ? " CHROMATIQUE !" : " !");
		case Evolved:
			return who + " : " + a + " \x02VOLUE\nEN " + b + " !";
		case Hatched:
			return who + " : SON OEUF A \x02" "CLOS\nC'EST UN " + a + " !";
		case Badge:
			return who + " A GAGN\x02\nSON " + std::to_string(number) + (number == 1 ? "ER" : "E") + " BADGE !";
		case Trial:
			return who + " A R\x02USSI SA " + std::to_string(number) + (number == 1 ? "RE" : "E") + "\nGRANDE \x02PREUVE !";
		default:
			return std::string();
		}
	}

	// Emulation thread, once a frame: the real keys in, the keys the game gets out.  A key still
	// down when the menu closes stays the menu's until it is let go: the A that confirms must not
	// reach the game, which would take it as a new press (and talk to whatever stands ahead).
	uint32_t filter(uint32_t keys, Game& game) {
		m_swallow &= keys;
		const bool wasOpen = isOpen();
		const uint32_t out = step(keys, game);
		if (wasOpen && !isOpen()) {
			m_swallow |= keys;
		}
		return out & ~m_swallow;
	}
	// The interface thread, before the game reads its keys.
	uint32_t between(uint32_t keys) const {
		return isOpen() ? 0 : keys & ~m_swallow;
	}

private:
	uint32_t step(uint32_t keys, Game& game) {
		const uint32_t pressed = keys & ~m_last;
		m_last = keys;
		if (m_bannerFrames > 0) {
			m_bannerFrames--;
		}
		for (int s = 0; s < kMaxSeats; s++) {
			if (m_emoteFrames[s] > 0) {
				m_emoteFrames[s]--;
			}
		}
		if ((m_state == Idle || m_state == Fighting) && m_bannerFrames == 0 && !m_newsWaiting.empty()) {
			banner(m_newsWaiting.front());
			m_bannerNews = true;
			m_newsWaiting.erase(m_newsWaiting.begin());
		}
		if (m_state == Idle) {
			// Standing in front of another player a moment: the way to the menu is shown.
			const int ahead = m_me >= 0 && game.free() ? game.facing() : -1;
			if (ahead >= 0 && ahead == m_facingSeat) {
				m_facingFrames = std::min(m_facingFrames + 1, kHintFrames + 1000);
			} else {
				m_facingSeat = ahead;
				m_facingFrames = 0;
				m_facingName = ahead >= 0 ? caps(game.peerName(ahead)) : std::string();
			}
		} else {
			m_facingFrames = 0;
			m_facingSeat = -1;
		}
		if (m_state == Idle) {
			// The game's own dialogues come first.  Players can stand on each other's square, so
			// several of them talking to one person of the game face each other too: A goes to the
			// game, and the menu opens only if the game stays free a moment (nobody answered).  A
			// pressed to close a dialogue, or pressed again right after, never opens it either.
			const bool free = game.free();
			if (!free) {
				m_sinceBusy = 0;
				m_pendingFrames = 0;
			} else if (m_sinceBusy < kAfterBusyFrames) {
				m_sinceBusy++;
			}
			if (m_pendingFrames > 0) {
				if (--m_pendingFrames == 0 && m_me >= 0) {
					const int peer = game.facing();
					if (peer == m_pendingSeat && peer >= 0 && peer != m_me && !game.peerName(peer).empty()) {
						m_peer = peer;
						m_peerName = caps(game.peerName(peer));
						m_state = Menu;
						m_cursor = 0;
						m_canWave = menuRows(game) == 4;
						m_timer = 0;
						dropBanner();
						return keys & ~uint32_t(CoopRoulette::KeyA);
					}
				}
				return keys;
			}
			if ((pressed & CoopRoulette::KeyA) && m_me >= 0 && free && m_sinceBusy >= kAfterBusyFrames) {
				const int peer = game.facing();
				if (peer >= 0 && peer != m_me && !game.peerName(peer).empty()) {
					m_pendingSeat = peer;
					m_pendingFrames = kGameFirstFrames;
				}
			}
			return keys;
		}
		if (m_state == Fighting) {
			// Still there for the other player, whose own battle may not have started yet (a
			// dialogue open): without it they would see the link lost.
			if (++m_pingTick >= kPingFrames) {
				m_pingTick = 0;
				send(Ping);
			}
			linkPump(game);
			// Once the other's battle is over (their result came), their silence is not a departure:
			// they are back on their map while this battle ends (one who gave up finishes first).
			if (!m_goneSent && m_peerResult.empty() && (game.peerName(m_peer).empty() ? ++m_goneFrames : ++m_fightSilence) > kGoneFrames) {
				m_goneSent = true;
				m_peerResult = m_peerName + " EST PARTI";
				game.battlePeerGone();
			}
			const int outcome = game.battleOutcome();
			if (outcome >= 0) {
				send(Result, uint8_t(outcome));
				reset();
				static const char* const words[] = { "COMBAT ANNULE", "TU AS GAGNE CONTRE ", "TU AS PERDU CONTRE ", "MATCH NUL CONTRE " };
				banner(outcome == 0 ? std::string(words[0]) : words[outcome & 3] + m_peerName);
				if (!m_peerResult.empty()) {
					m_banner += "\n" + m_peerResult;
					m_peerResult.clear();
				}
			}
			return keys;
		}
		m_timer++;
		if (inSession()) {
			if (++m_pingTick >= kPingFrames) {
				m_pingTick = 0;
				send(Ping);
			}
			if (++m_silence > kSilenceFrames) {
				abort("LIAISON PERDUE AVEC " + m_peerName);
				return 0;
			}
			if (game.peerName(m_peer).empty()) {
				abort(m_peerName + " EST PARTI");
				return 0;
			}
		}
		const bool a = pressed & CoopRoulette::KeyA, b = pressed & CoopRoulette::KeyB;
		const int step = (pressed & CoopRoulette::KeyDown) ? 1 : (pressed & CoopRoulette::KeyUp) ? -1 : 0;
		switch (m_state) {
		case Menu: {
			const int rows = menuRows(game);
			m_cursor = (m_cursor + step + rows) % rows;
			const bool wave = rows == 4 && m_cursor == 2;
			if (wave && (pressed & (CoopRoulette::KeyLeft | CoopRoulette::KeyRight))) {
				const int turn = (pressed & CoopRoulette::KeyRight) ? 1 : kEmotes - 1;
				m_wave = uint8_t((m_wave - 1 + turn) % kEmotes + 1);
			}
			m_canWave = rows == 4;
			if (b || (a && m_cursor == rows - 1)) {
				m_state = Idle;
			} else if (a && wave) {
				emote(game, m_wave);
				m_state = Idle;
			} else if (a && m_cursor == 0) {
				m_initiator = true;
				m_battle = false;
				beginSession(game);
				m_state = Asking;
				send(Ask, 0, family(game));
			} else if (a && game.canBattle()) {
				m_initiator = true;
				m_battle = true;
				beginSession(game);
				m_state = Asking;
				send(Ask, 1, family(game));
			} else if (a) {
				const char* hint = game.battleHint();
				if (hint) {
					send(Ask, 1);
				}
				m_info = hint ? hint : "PAS ENCORE DANS CE JEU";
				m_state = Info;
			}
			break;
		}
		case Info:
			if (a || b) {
				m_state = Idle;
			}
			break;
		case Ready:
			if (b) {
				send(Cancel);
				abort("COMBAT ANNULE");
			} else if (m_teamSent && m_hasTeam) {
				game.battleLinkRole(m_initiator ? 0 : 1);
				linkPump(game);
				if (game.free() && game.startBattle(m_team, m_peerName)) {
					m_state = Fighting;
				} else if (m_timer > kPromptFrames) {
					send(Cancel);
					abort("COMBAT IMPOSSIBLE ICI");
				}
			}
			break;
		case Asking:
			if (b) {
				send(Cancel);
				m_state = Idle;
			} else if (m_timer > kAnswerFrames) {
				send(Cancel);
				abort(m_peerName + " NE REPOND PAS");
			}
			break;
		case Prompt:
			if (a && m_battle) {
				send(Answer, 1);
				sendTeam(game);
			} else if (a) {
				send(Answer, 1);
				enterTable(game);
			} else if (b || m_timer > kPromptFrames) {
				send(Answer, 0);
				m_state = Idle;
			}
			break;
		case Choose:
			if (m_timer % 30 == 1) {
				refreshParty(game);
			}
			if (!m_party.empty()) {
				m_cursor = (m_cursor + step + int(m_party.size())) % int(m_party.size());
			}
			if (b) {
				send(Cancel);
				abort("ECHANGE ANNULE");
			} else if (a && m_cursor < int(m_party.size())) {
				refreshParty(game);
				if (m_cursor < int(m_party.size()) && canPart(m_cursor)) {
					m_mine = m_party[m_cursor];
					m_slot = m_cursor;
					m_mineId++;
					sendOffer();
					m_state = Offered;
					m_note.clear();
				}
			}
			break;
		case Offered:
			if (b) {
				send(Withdraw);
				m_remoteConfirmed = false;      // the other's word was for the Pokemon taken back
				m_state = Choose;
				m_note.clear();
			} else if (a && m_hasTheirs) {
				if (!canPart(m_slot)) {
					break;
				}
				if (m_initiator && m_remoteConfirmed) {
					finish(game);
				} else {
					send(Confirm, 0, std::vector<uint8_t>{ m_mineId, m_theirsId });
					m_state = Sealed;
					m_withdrawing = false;
				}
			}
			break;
		case Sealed:
			if (b && m_initiator) {
				// The one who asked decides: it can take its word back at once.
				send(Withdraw);
				m_remoteConfirmed = false;
				m_state = Choose;
			} else if (b && !m_withdrawing) {
				// The other waits to be released: the trade may already be on its way.
				send(Withdraw);
				m_withdrawing = true;
			}
			break;
		default:
			break;
		}
		return 0;
	}

public:
	// A message from player `from` (any thread that also calls filter()).
	void receive(int from, const uint8_t* data, size_t size, Game& game) {
		if (size < 4 || data[0] != kVersion || m_me < 0 || data[2] != m_me || from == m_me) {
			return;
		}
		const uint8_t op = data[1], arg = data[3];
		const uint8_t* p = data + 4;
		const size_t n = size - 4;
		if (op == Ask) {
			const std::string name = caps(game.peerName(from));
			if (arg == 1 && n >= 4 && game.canBattle()) {
				// A battle the mods lead, between two games that can.
				if (m_state != Idle || !game.free()) {
					send(Answer, 2, {}, from);
					return;
				}
				if ((uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24)) != game.family()) {
					send(Answer, 3, {}, from);
					return;
				}
				m_peer = from;
				m_peerName = name;
				m_initiator = false;
				m_battle = true;
				beginSession(game);
				m_state = Prompt;
				return;
			}
			if (arg == 1) {
				// A battle is asked for: the game's own link does it, the players are told how.  One
				// the mods would lead (it carries the game family) waits for an answer: it is told
				// this game cannot, rather than waiting for nothing.
				const char* hint = game.battleHint();
				if (n >= 4) {
					send(Answer, 4, {}, from);
				}
				banner(name + " TE PROPOSE UN COMBAT" + (hint ? std::string("\n") + hint : std::string("\nPAS ENCORE POSSIBLE DANS CE JEU")));
				return;
			}
			if (m_state != Idle || !game.free()) {
				send(Answer, 2, {}, from);
				return;
			}
			if (n < 4 || (uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24)) != game.family()) {
				send(Answer, 3, {}, from);
				return;
			}
			m_peer = from;
			m_peerName = name;
			m_initiator = false;
			m_battle = false;
			beginSession(game);
			m_state = Prompt;
			return;
		}
		if (op == Emote) {
			if (from >= 0 && from < kMaxSeats && arg >= 1 && arg <= kEmotes) {
				m_emote[from] = arg;
				m_emoteFrames[from] = kEmoteFrames;
			}
			return;
		}
		if (op == News && n >= 2) {
			// Waits for the banners before it, and for the menu to be closed.
			std::string a, b;
			size_t i = 2;
			for (; i < n && p[i] != '\n'; i++) {
				a += char(p[i]);
			}
			for (i++; i < n; i++) {
				b += char(p[i]);
			}
			const std::string text = newsText(caps(game.peerName(from)), p[0], p[1], caps(a), caps(b));
			if (!text.empty() && m_newsWaiting.size() < 8) {
				m_newsWaiting.push_back(text);
			}
			return;
		}
		if (op == Result && from == m_peer && arg >= 1 && arg <= 3) {
			// How the other player's battle against this party went.
			static const char* const words[] = { "", " A GAGNE CONTRE TOI", " A PERDU CONTRE TOI", " : MATCH NUL" };
			const std::string line = m_peerName + words[arg];
			if (m_state == Fighting) {
				m_peerResult = line;
			} else if (m_state == Idle) {
				banner(m_bannerFrames > 0 ? m_banner + "\n" + line : line);
			}
			return;
		}
		if (from == m_peer) {
			m_fightSilence = 0;
			m_goneFrames = 0;
		}
		if (op == Link) {
			// The link of a battle: from the other's answer to the end of the battle (its first
			// words may come before its answer reached here, or once this battle has begun).  Each
			// one numbered: one lost with a reconnection comes again, one already here is dropped.
			if (from == m_peer && n >= 2 && (m_state == Asking || m_state == Ready || m_state == Fighting)) {
				const uint16_t seq = uint16_t(p[0] | (p[1] << 8));
				if (seq == uint16_t(m_linkGot + 1)) {
					m_linkGot = seq;
					game.battleLinkIn(std::vector<uint8_t>(p + 2, p + n));
				}
				m_linkAckDue = true;
			}
			return;
		}
		if (op == LinkAck) {
			if (from == m_peer && n >= 2) {
				const uint16_t ack = uint16_t(p[0] | (p[1] << 8));
				while (!m_linkUnacked.empty() && int16_t(ack - m_linkUnacked.front().first) >= 0) {
					m_linkUnacked.pop_front();
					m_linkResend = 0;
				}
			}
			return;
		}
		if (from != m_peer || !inSession()) {
			return;
		}
		m_silence = 0;
		switch (op) {
		case Answer:
			if (m_state != Asking) {
				break;
			}
			if (arg == 1 && m_battle) {
				sendTeam(game);
			} else if (arg == 1) {
				enterTable(game);
			} else {
				abort(arg == 2   ? m_peerName + " EST OCCUPE"
				      : arg == 3 ? "VOS JEUX NE SONT PAS LES MEMES"
				      : arg == 4 ? "PAS DE COMBAT POSSIBLE DANS LE JEU DE " + m_peerName
				                 : m_peerName + " A REFUSE");
			}
			break;
		case Offer: {
			if (!atTable() || n < 4 || size_t(4) + p[3] > n) {
				break;
			}
			Mon mon;
			mon.level = p[1];
			mon.egg = p[2] & 1;
			mon.fit = p[2] & 2;
			mon.name = caps(std::string(reinterpret_cast<const char*>(p + 4), p[3]));
			mon.data.assign(p + 4 + p[3], p + n);
			if (mon.data.size() > kMostData || !game.valid(mon.data)) {
				send(Cancel);
				abort("POKEMON ILLISIBLE");
				break;
			}
			m_theirs = mon;
			m_theirsId = p[0];
			m_hasTheirs = true;
			m_remoteConfirmed = false;
			break;
		}
		case Withdraw:
			if (!atTable()) {
				break;
			}
			m_hasTheirs = false;
			m_remoteConfirmed = false;
			if (m_initiator) {
				send(Release);
			}
			if (m_state == Sealed && !m_withdrawing) {
				m_state = Offered;      // my word was for that Pokemon
			}
			break;
		case Release:
			if (!m_initiator && m_state == Sealed && m_withdrawing) {
				m_withdrawing = false;
				m_state = Choose;
			}
			break;
		case Confirm:
			if (atTable() && n >= 2 && m_hasTheirs && p[0] == m_theirsId && p[1] == m_mineId && m_state != Choose) {
				m_remoteConfirmed = true;
				if (m_initiator && m_state == Sealed) {
					finish(game);
				}
			}
			break;
		case Commit:
			if (!m_initiator && m_state == Sealed && n >= 2 && m_hasTheirs && p[0] == m_theirsId && p[1] == m_mineId) {
				const std::string got = m_theirs.name;
				const bool done = commit(game);
				reset();
				banner(done ? doneText(game, got) : "ECHANGE INCOMPLET : PREVIENS " + m_peerName);
			}
			break;
		case Team: {
			if (m_state != Ready || n < 1) {
				break;
			}
			// [count] then, for each Pokemon, [size u16][the game's record].
			std::vector<Mon> team;
			size_t at = 1;
			for (int i = 0; i < p[0] && i < 6; i++) {
				if (at + 2 > n) {
					break;
				}
				const size_t len = size_t(p[at]) | (size_t(p[at + 1]) << 8);
				at += 2;
				if (len == 0 || len > kMostData || at + len > n) {
					break;
				}
				Mon m;
				m.data.assign(p + at, p + at + len);
				at += len;
				if (game.valid(m.data)) {
					team.push_back(std::move(m));
				}
			}
			if (team.empty() || int(team.size()) != p[0]) {
				send(Cancel);
				abort("EQUIPE ILLISIBLE");
				break;
			}
			m_team = std::move(team);
			m_hasTeam = true;
			m_timer = 0;
			break;
		}
		case Cancel:
			abort(m_state == Asking || m_state == Prompt || m_state == Ready ? m_peerName + " A ANNULE" : m_peerName + " A ANNULE L'ECHANGE");
			break;
		default:
			break;
		}
	}

	// The next message for the room, if any.
	bool take(std::vector<uint8_t>& out) {
		if (m_out.empty()) {
			return false;
		}
		out = std::move(m_out.front());
		m_out.pop_front();
		return true;
	}

	// The menu, on a w x h screen (put(x, y, r, g, b)).
	template <typename Put>
	void draw(int w, int h, Put put) const {
		CoopBlackjack::Blackjack::Painter<Put> p{ w, h, put };
		if (m_state == Idle || m_state == Fighting) {
			if (m_bannerFrames > 0) {
				// A word that stays a few seconds, at the top, the game still playing under it.
				// Cut again at the words to fit a narrow screen (the Game Boy's 160 pixels).
				const std::vector<std::string> lines = wrap(cut(m_banner), (w - 4 - 16) / 6);
				size_t widest = 0;
				for (const std::string& l : lines) {
					widest = std::max(widest, l.size());
				}
				const int bw = std::min(w - 4, int(widest) * 6 + 16), bh = int(lines.size()) * 10 + 8;
				const int left = (w - bw) / 2, top = 6;
				p.fill(left, top, bw, bh, 18, 22, 34);
				p.frame(left, top, bw, bh, 214, 172, 74);
				for (size_t i = 0; i < lines.size(); i++) {
					p.text(left + std::max(4, (bw - int(lines[i].size()) * 6) / 2), top + 5 + int(i) * 10, lines[i], 240, 240, 240, 1);
				}
			} else if (hintShown()) {
				const std::string hint = "A : MENU AVEC " + m_facingName;
				const int bw = std::min(w - 4, int(hint.size()) * 6 + 12), bh = 15;
				const int left = (w - bw) / 2, top = h - bh - 4;
				p.fill(left, top, bw, bh, 18, 22, 34);
				p.frame(left, top, bw, bh, 120, 130, 160);
				p.text(left + 6, top + 4, hint, 230, 230, 235, 1);
			}
			return;
		}
		const int bw = std::min(w - 8, 224), bh = 124;
		const int left = (w - bw) / 2, top = std::max(2, (h - bh) / 2 - 6);
		p.fill(left, top, bw, bh, 18, 22, 34);
		p.frame(left, top, bw, bh, 214, 172, 74);
		const auto centre = [&](int y, const std::string& text, uint8_t r, uint8_t g, uint8_t b) {
			const std::string s = squeeze(text, (bw - 8) / 6);
			p.text(left + std::max(4, (bw - int(s.size()) * 6) / 2), y, s, r, g, b, 1);
		};
		const auto row = [&](int y, const std::string& s, bool on) {
			if (on) {
				p.fill(left + 4, y - 3, bw - 8, 13, 46, 54, 82);
			}
			p.text(left + 12, y, s, on ? 255 : 215, on ? 236 : 215, on ? 180 : 220, 1);
		};
		const std::string help = m_note.empty() ? std::string() : m_note;
		centre(top + 6, m_peerName, 255, 214, 102);
		switch (m_state) {
		case Menu: {
			const char* const items[4] = { ("\x02" "CHANGER"), "COMBATTRE", m_canWave ? "SALUER" : "ANNULER", "ANNULER" };
			const int rows = m_canWave ? 4 : 3;
			for (int i = 0; i < rows; i++) {
				row(top + 30 + i * 16, items[i], i == m_cursor);
			}
			const bool wave = m_canWave && m_cursor == 2;
			if (m_canWave) {
				// The bubble SALUER will show, at the end of its row.
				drawEmote(w, h, put, left + bw - 24, top + 30 + 2 * 16 + 10, m_wave);
			}
			centre(top + bh - 14, wave ? "GAUCHE DROITE, A : MONTRER" : "HAUT BAS, A : CHOISIR", 150, 160, 190);
			break;
		}
		case Info: {
			const std::vector<std::string> lines = cut(m_info);
			for (size_t i = 0; i < lines.size(); i++) {
				centre(top + 30 + int(i) * 12, lines[i], 230, 230, 235);
			}
			centre(top + bh - 14, "A : FERMER", 150, 160, 190);
			break;
		}
		case Asking:
			centre(top + 44, m_battle ? "DEMANDE DE COMBAT ENVOY" "\x02" "E" : "DEMANDE D'" "\x02" "CHANGE ENVOY" "\x02" "E", 230, 230, 235);
			centre(top + 58, "EN ATTENTE DE SA R" "\x02" "PONSE...", 170, 180, 200);
			centre(top + bh - 14, "B : ANNULER", 150, 160, 190);
			break;
		case Prompt:
			centre(top + 40, m_battle ? "VEUT COMBATTRE" : "VEUT FAIRE UN " "\x02" "CHANGE", 230, 230, 235);
			centre(top + 54, m_battle ? "CONTRE TOI" : "AVEC TOI", 230, 230, 235);
			if (m_battle) {
				centre(top + 72, "SANS RISQUE : TON " "\x02" "QUIPE", 170, 180, 200);
				centre(top + 84, "REVIENT COMME AVANT", 170, 180, 200);
			}
			centre(top + bh - 14, "A : OUI     B : NON", 255, 214, 102);
			break;
		case Choose:
			centre(top + 18, "QUEL POK" "\x02" "MON DONNES-TU ?", 200, 210, 230);
			for (size_t i = 0; i < m_party.size() && i < 6; i++) {
				row(top + 32 + int(i) * 12, label(m_party[i]), int(i) == m_cursor);
			}
			centre(top + bh - 14, help.empty() ? theirLine() : help, help.empty() ? 150 : 255, help.empty() ? 160 : 140, help.empty() ? 190 : 110);
			break;
		case Ready:
			centre(top + 40, "COMBAT CONTRE L'" "\x02" "QUIPE", 230, 230, 235);
			centre(top + 52, "DE " + m_peerName, 230, 230, 235);
			centre(top + 72, m_hasTeam ? "LE COMBAT COMMENCE..." : "PR" "\x02" "PARATION...", 255, 214, 102);
			centre(top + bh - 14, "B : ANNULER", 150, 160, 190);
			break;
		case Offered:
		case Sealed: {
			p.text(left + 12, top + 24, "TU DONNES :", 150, 160, 190, 1);
			p.text(left + 12, top + 36, label(m_mine), 240, 240, 240, 1);
			p.text(left + 12, top + 54, "TU RE" "\x03" "OIS :", 150, 160, 190, 1);
			p.text(left + 12, top + 66, m_hasTheirs ? label(m_theirs) : m_peerName + " CHOISIT...", m_hasTheirs ? 240 : 170, m_hasTheirs ? 240 : 180,
			       m_hasTheirs ? 240 : 200, 1);
			std::string status;
			if (!help.empty()) {
				status = help;
			} else if (m_state == Sealed) {
				status = m_withdrawing ? "ANNULATION..." : "EN ATTENTE DE " + m_peerName;
			} else if (m_remoteConfirmed) {
				status = m_peerName + " EST D'ACCORD";
			}
			centre(top + 86, status, 255, 214, 102);
			centre(top + bh - 14, m_state == Sealed ? "B : REVENIR" : m_hasTheirs ? "A : " "\x02" "CHANGER   B : CHANGER" : "B : CHANGER", 150, 160, 190);
			break;
		}
		default:
			break;
		}
	}

	std::string debug() const {
		static const char* const names[] = { "repos", "menu", "demande", "question", "choix", "offert", "scelle", "info", "pret", "combat" };
		return std::string("echange etat=") + names[m_state] + " moi=" + std::to_string(m_me) + " pote=" + std::to_string(m_peer) + " curseur=" +
		       std::to_string(m_cursor) + " donne=" + (m_state == Offered || m_state == Sealed ? m_mine.name : std::string("-")) + " recoit=" +
		       (m_hasTheirs ? m_theirs.name : std::string("-")) + (m_remoteConfirmed ? " pote_ok" : "") + (m_bannerFrames > 0 ? " bandeau=\"" + m_banner + "\"" : "") +
		       (m_note.empty() ? "" : " note=\"" + m_note + "\"") +
		       (hintShown() ? " aide=\"A : MENU AVEC " + m_facingName + "\"" : "") +
		       (m_state == Menu && m_canWave ? std::string(" bulle=") + emoteName(m_wave) : std::string()) +
		       (emoteOf(m_me) ? std::string(" ma_bulle=") + emoteName(emoteOf(m_me)) : std::string());
	}

private:
	// The menu in front of a player: ÉCHANGER, COMBATTRE, (SALUER,) ANNULER.
	static int menuRows(Game& game) {
		return game.canEmote() ? 4 : 3;
	}
	bool hintShown() const {
		return m_state == Idle && m_bannerFrames == 0 && !m_facingName.empty() && m_facingFrames >= kHintFrames &&
		       m_facingFrames < kHintFrames + 300;
	}
	bool inSession() const {
		return m_state == Asking || m_state == Prompt || m_state == Ready || atTable();
	}
	bool atTable() const {
		return m_state == Choose || m_state == Offered || m_state == Sealed;
	}
	static std::vector<uint8_t> family(Game& game) {
		const uint32_t f = game.family();
		return { uint8_t(f), uint8_t(f >> 8), uint8_t(f >> 16), uint8_t(f >> 24) };
	}
	// Lines longer than `most` letters cut at their spaces.
	static std::vector<std::string> wrap(const std::vector<std::string>& lines, int most) {
		std::vector<std::string> out;
		for (const std::string& line : lines) {
			std::string rest = line;
			while (most > 4 && int(rest.size()) > most) {
				size_t at = rest.rfind(' ', size_t(most));
				if (at == std::string::npos || at == 0) {
					at = size_t(most);
				}
				out.push_back(rest.substr(0, at));
				rest = rest.substr(std::min(rest.size(), at + (rest[at] == ' ' ? 1 : 0)));
			}
			out.push_back(rest);
		}
		return out;
	}
	// Too long for `most` letters: the runs of spaces between two parts become one.
	static std::string squeeze(std::string s, int most) {
		size_t at;
		while (int(s.size()) > most && (at = s.find("  ")) != std::string::npos) {
			s.erase(at, 1);
		}
		return s;
	}
	static std::vector<std::string> cut(const std::string& text) {
		std::vector<std::string> lines(1);
		for (char c : text) {
			if (c == '\n') {
				lines.emplace_back();
			} else {
				lines.back() += c;
			}
		}
		return lines;
	}
	static std::string label(const Mon& m) {
		return m.egg ? std::string("OEUF") : m.name + "  N." + std::to_string(m.level) + (m.fit ? "" : "  K.O.");
	}
	std::string theirLine() const {
		return m_hasTheirs ? m_peerName + " DONNE " + label(m_theirs) : std::string("A : DONNER   B : ANNULER");
	}

	void send(Op op, uint8_t arg = 0, const std::vector<uint8_t>& payload = {}, int to = -1) {
		std::vector<uint8_t> m{ uint8_t(kVersion), uint8_t(op), uint8_t(to >= 0 ? to : m_peer), arg };
		m.insert(m.end(), payload.begin(), payload.end());
		m_out.push_back(std::move(m));
	}
	// The battle's link, each frame of Ready and Fighting: the game's blocks out, numbered and kept
	// until the other acknowledges them, sent again when that does not come (the relay lost them
	// with a reconnection: a TCP link loses nothing otherwise), and what came in acknowledged.
	void linkPump(Game& game) {
		std::vector<uint8_t> block;
		while (game.battleLinkOut(block)) {
			const uint16_t seq = ++m_linkSeq;
			block.insert(block.begin(), { uint8_t(seq), uint8_t(seq >> 8) });
			send(Link, 0, block);
			m_linkUnacked.emplace_back(seq, std::move(block));
		}
		if (m_linkUnacked.empty()) {
			m_linkResend = 0;
		} else if (++m_linkResend > kLinkResendFrames) {
			m_linkResend = 0;
			for (const auto& u : m_linkUnacked) {
				send(Link, 0, u.second);
			}
		}
		if (m_linkAckDue && ++m_linkAckTick >= kLinkAckFrames) {
			m_linkAckTick = 0;
			m_linkAckDue = false;
			send(LinkAck, 0, { uint8_t(m_linkGot), uint8_t(m_linkGot >> 8) });
		}
	}
	void sendOffer() {
		std::vector<uint8_t> p{ m_mineId, uint8_t(m_mine.level), uint8_t((m_mine.egg ? 1 : 0) | (m_mine.fit ? 2 : 0)), uint8_t(m_mine.name.size()) };
		p.insert(p.end(), m_mine.name.begin(), m_mine.name.end());
		p.insert(p.end(), m_mine.data.begin(), m_mine.data.end());
		send(Offer, 0, p);
	}
	// Into the battle: this party to the other player, then wait for theirs.
	void sendTeam(Game& game) {
		std::vector<Mon> mine;
		std::vector<uint8_t> p{ 0 };
		if (game.party(mine)) {
			for (const Mon& m : mine) {
				if (m.data.empty() || m.data.size() > kMostData || p[0] >= 6) {
					continue;
				}
				p.push_back(uint8_t(m.data.size()));
				p.push_back(uint8_t(m.data.size() >> 8));
				p.insert(p.end(), m.data.begin(), m.data.end());
				p[0]++;
			}
		}
		if (!p[0]) {
			send(Cancel);
			abort("TON " "\x02" "QUIPE EST ILLISIBLE");
			return;
		}
		send(Team, 0, p);
		m_teamSent = true;
		m_hasTeam = false;
		m_team.clear();
		m_state = Ready;
		m_timer = 0;
	}
	void banner(const std::string& text) {
		m_banner = text;
		m_bannerFrames = kBannerFrames;
		m_bannerNews = false;
	}
	// The banner goes (a menu opens over it): a piece of news not read to its end comes back
	// first once the menu is closed.
	void dropBanner() {
		if (m_bannerNews && m_bannerFrames > 0) {
			m_newsWaiting.insert(m_newsWaiting.begin(), m_banner);
		}
		m_bannerFrames = 0;
		m_bannerNews = false;
	}
	void beginSession(Game& game) {
		game.battleLinkNew();
		m_linkSeq = 0;
		m_linkGot = 0;
		m_linkUnacked.clear();
		m_linkResend = 0;
		m_linkAckDue = false;
		m_linkAckTick = 0;
		m_fightSilence = 0;
		m_goneFrames = 0;
		m_goneSent = false;
		m_timer = 0;
		m_silence = 0;
		m_pingTick = 0;
		m_hasTheirs = false;
		m_remoteConfirmed = false;
		m_withdrawing = false;
		m_note.clear();
		dropBanner();
	}
	void enterTable(Game& game) {
		m_state = Choose;
		m_cursor = 0;
		m_timer = 0;
		m_silence = 0;
		refreshParty(game);
	}
	void refreshParty(Game& game) {
		std::vector<Mon> now;
		if (game.party(now) && !now.empty()) {
			for (Mon& m : now) {
				m.name = caps(m.name);      // the 5 x 7 font has capitals only
			}
			m_party = std::move(now);
			if (m_cursor >= int(m_party.size())) {
				m_cursor = int(m_party.size()) - 1;
			}
		}
	}
	// After the trade the party still has a Pokemon that can fight.
	bool canPart(int slot) {
		int fit = 0;
		for (size_t i = 0; i < m_party.size(); i++) {
			fit += int(i) != slot && m_party[i].fit;
		}
		if (fit > 0 || (m_hasTheirs && m_theirs.fit)) {
			return true;
		}
		m_note = m_hasTheirs ? "GARDE UN POK" "\x02" "MON EN FORME" : "CHOISIS-EN UN AUTRE D'ABORD";
		// Without the other's Pokemon yet, the last fit one cannot go: it might come back as an egg.
		return false;
	}
	static std::string doneText(Game& game, const std::string& got) {
		const std::string to = caps(game.evolved());
		return "ECHANGE FAIT : " + got + " EST A TOI" + (to.empty() ? std::string() : "\nET IL \x02VOLUE EN " + to + " !");
	}
	// Writes the received Pokemon where the given one was, if it still is there.
	bool commit(Game& game) {
		std::vector<Mon> now;
		if (!game.free() || !game.party(now) || m_slot < 0 || m_slot >= int(now.size()) || now[size_t(m_slot)].data != m_mine.data) {
			return false;
		}
		return game.give(m_slot, m_theirs.data);
	}
	// The one who asked, with both words given.
	void finish(Game& game) {
		const std::string got = m_theirs.name;
		if (commit(game)) {
			send(Commit, 0, std::vector<uint8_t>{ m_mineId, m_theirsId });
			reset();
			banner(doneText(game, got));
		} else {
			send(Cancel);
			abort("ECHANGE IMPOSSIBLE ICI");
		}
	}
	void reset() {
		m_state = Idle;
		m_battle = false;
		m_teamSent = false;
		m_hasTeam = false;
		m_team.clear();
		m_hasTheirs = false;
		m_remoteConfirmed = false;
		m_withdrawing = false;
		m_note.clear();
		m_party.clear();
	}
	void abort(const std::string& why) {
		reset();
		banner(why);
	}

	State m_state = Idle;
	std::vector<std::string> m_newsWaiting;
	int m_facingSeat = -1, m_facingFrames = 0;
	int m_pendingSeat = -1, m_pendingFrames = 0;    // A went to the game in front of this player
	int m_sinceBusy = kAfterBusyFrames;             // frames since the game was last busy, up to kAfterBusyFrames
	uint8_t m_emote[kMaxSeats] = {};
	int m_emoteFrames[kMaxSeats] = {};
	std::string m_facingName;
	int m_me = -1;
	int m_peer = -1;
	std::string m_peerName;
	bool m_initiator = false;
	int m_cursor = 0;
	uint8_t m_wave = 1;         // the bubble SALUER shows (1 to kEmotes), kept from one time to the next
	bool m_canWave = false;     // the menu open has the SALUER row
	int m_timer = 0;
	int m_silence = 0;
	int m_pingTick = 0;
	uint32_t m_last = 0;
	std::vector<Mon> m_party;
	Mon m_mine;
	int m_slot = -1;
	uint8_t m_mineId = 0;
	Mon m_theirs;
	uint8_t m_theirsId = 0;
	bool m_hasTheirs = false;
	bool m_remoteConfirmed = false;
	bool m_withdrawing = false;
	std::string m_info;
	std::string m_note;
	std::string m_banner;
	int m_bannerFrames = 0;
	bool m_bannerNews = false;
	std::deque<std::vector<uint8_t>> m_out;
	uint32_t m_swallow = 0;         // keys down when the menu closed, kept from the game until let go
	bool m_battle = false;          // this session is for a battle
	bool m_teamSent = false;
	bool m_hasTeam = false;
	std::vector<Mon> m_team;        // the other player's party, to battle against
	std::string m_peerResult;       // how the other's battle went, while ours goes on
	uint16_t m_linkSeq = 0;         // the last Link message numbered here
	uint16_t m_linkGot = 0;         // the last one received in order
	std::deque<std::pair<uint16_t, std::vector<uint8_t>>> m_linkUnacked;
	int m_linkResend = 0, m_linkAckTick = 0;
	bool m_linkAckDue = false;
	int m_fightSilence = 0, m_goneFrames = 0;   // in a battle: no word from the other, the other out of the room
	bool m_goneSent = false;
};

} // namespace CoopTrade
