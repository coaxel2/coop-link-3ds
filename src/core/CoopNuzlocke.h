/* Pokemon Coop: the Soul Link and level cap mods, shared by the three emulators (melonDS, mGBA,
 * Azahar).
 *
 * Soul Link (POKECOOP_MODS contains "soullink"): a Nuzlocke for two players or more.
 *   - A Pokemon whose HP falls to 0 is dead: from then on its HP is put back to 0 whenever it
 *     is in the party, so a Revive or a Pokemon Center does not bring it back.
 *   - The first Pokemon a player gets in a place (where it was met) is that player's Pokemon
 *     of the place.  Every other player's first Pokemon of the same place is linked to it: when
 *     one dies, all of them die, wherever they are (in the PC, it dies when it comes back to the
 *     party).  A Pokemon met where the player already has one is "outside the rules": shown,
 *     never linked, never killed for it.
 * Level cap (POKECOOP_MODS contains "plafond"): no Pokemon goes past the level of the next
 *   gym leader's strongest Pokemon.  At the cap, the EXP stays at the start of the level, so
 *   only a single gain worth a whole level could still take it further.
 *
 * The emulator decodes its own player's party (Game), sends and receives a few bytes over its
 * co-op link, and gives a function that puts a pixel: the rules, the saved state and the
 * banners are here, so the three behave the same.
 *
 * Environment, set by the launcher:
 *   POKECOOP_MODS        soullink, plafond (comma separated, with the other mods)
 *   POKECOOP_LEVELCAPS   the cap for 0, 1, 2... badges ("13,19,25..."), the last one applies
 *                        beyond; missing or empty: the level cap says it cannot work here
 *   POKECOOP_MOD_STATE   directory where soullink.txt is kept (the party's own directory)
 *
 * Header only, standard C++14 (mGBA's Qt frontend is built as C++14).  The copies in each emulator's mod are made by dev/mods/sync.sh:
 * edit this one.
 *
 * This program is free software: you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation, either version 2
 * of the License, or (at your option) any later version.
 */
#pragma once

#include "CoopRoulette.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <cwchar>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace CoopNuzlocke {

// One Pokemon of the party, as the emulator decoded it.  Fill it only from data that passed
// the game's checksum and looks sane: everything here may end up killing a Pokemon.
struct Mon {
	uint64_t id = 0;          // never 0 for a real Pokemon: PID | OT ids << 32 (3DS: PID | EC << 32)
	uint16_t species = 0;     // national Pokedex number
	uint16_t location = 0;    // the game's own number for the place where it was met (hatched, for an egg)
	bool egg = false;
	uint8_t level = 0;
	uint16_t hp = 0;          // current HP
	uint16_t maxHp = 0;
	uint32_t exp = 0;
	uint8_t growth = 0xFF;    // EXP curve if the emulator knows it (0 to 5, in the games' order), else 0xFF
};

// What each emulator gives: its own player's game.
struct Game {
	virtual ~Game() = default;
	// The party now.  False when it cannot be read with confidence (title screen, no save
	// loaded, a structure that fails its checksum): nothing is decided on that frame.
	virtual bool party(Mon (&out)[6], int& count) = 0;
	// Write into a party slot, encrypted and checksummed as the game wants it.  True when it is
	// written and reads back as asked.  Never called for a slot party() did not just give.
	virtual bool setHp(int slot, uint16_t hp) = 0;
	virtual bool setExp(int slot, uint32_t exp) = 0;
	// Badges owned (3DS: the milestones passed, see the launcher's caps), -1 when unknown.
	virtual int badges() = 0;
};

// EXP needed to reach a level, for the six curves in the games' order (gen 3 to 7):
// medium fast, erratic, fluctuating, medium slow, fast, slow.
inline uint32_t expForLevel(int curve, int n) {
	if (n <= 1) {
		return 0;
	}
	const int64_t n3 = int64_t(n) * n * n;
	int64_t v = n3;
	switch (curve) {
	case 1:
		if (n <= 50) {
			v = n3 * (100 - n) / 50;
		} else if (n <= 68) {
			v = n3 * (150 - n) / 100;
		} else if (n <= 98) {
			v = n3 * ((1911 - 10 * n) / 3) / 500;
		} else {
			v = n3 * (160 - n) / 100;
		}
		break;
	case 2:
		if (n <= 15) {
			v = n3 * ((n + 1) / 3 + 24) / 50;
		} else if (n <= 36) {
			v = n3 * (n + 14) / 50;
		} else {
			v = n3 * (n / 2 + 32) / 50;
		}
		break;
	case 3: v = 6 * n3 / 5 - 15 * int64_t(n) * n + 100 * n - 140; break;
	case 4: v = 4 * n3 / 5; break;
	case 5: v = 5 * n3 / 4; break;
	default: break;
	}
	return v < 0 ? 0 : uint32_t(v);
}

// The EXP a Pokemon can be brought down to without losing its level: the start of its level.
// With the curve unknown, the highest start among the curves its level and EXP fit, so the
// level is kept whichever curve it really has.  Returns exp when nothing fits.
inline uint32_t levelStart(int level, uint32_t exp, uint8_t growth) {
	if (level < 1 || level > 100) {
		return exp;
	}
	if (growth <= 5) {
		const uint32_t s = expForLevel(growth, level);
		return s <= exp ? s : exp;
	}
	bool any = false;
	uint32_t best = 0;
	for (int c = 0; c < 6; c++) {
		const uint32_t lo = expForLevel(c, level);
		const uint32_t hi = level >= 100 ? UINT32_MAX : expForLevel(c, level + 1);
		if (lo <= exp && exp < hi) {
			best = any ? std::max(best, lo) : lo;
			any = true;
		}
	}
	return any ? best : exp;
}

// French names, written for the banners' font (capitals, \002 is É).
// Files by UTF-8 path: in CoopRoulette.h, shared with the casino's money gift.
namespace file = CoopRoulette::file;

inline const char* speciesName(int n) {
	static const char* const kNames[] = {
	"BULBIZARRE", "HERBIZARRE", "FLORIZARRE", "SALAMECHE", "REPTINCEL", "DRACAUFEU", "CARAPUCE", "CARABAFFE",
	"TORTANK", "CHENIPAN", "CHRYSACIER", "PAPILUSION", "ASPICOT", "COCONFORT", "DARDARGNAN", "ROUCOOL",
	"ROUCOUPS", "ROUCARNAGE", "RATTATA", "RATTATAC", "PIAFABEC", "RAPASDEPIC", "ABO", "ARBOK", "PIKACHU",
	"RAICHU", "SABELETTE", "SABLAIREAU", "NIDORAN F", "NIDORINA", "NIDOQUEEN", "NIDORAN M", "NIDORINO",
	"NIDOKING", "M\002LOF\002E", "M\002LODELFE", "GOUPIX", "FEUNARD", "RONDOUDOU", "GRODOUDOU", "NOSFERAPTI",
	"NOSFERALTO", "MYSTHERBE", "ORTIDE", "RAFFLESIA", "PARAS", "PARASECT", "MIMITOSS", "A\002ROMITE",
	"TAUPIQUEUR", "TRIOPIKEUR", "MIAOUSS", "PERSIAN", "PSYKOKWAK", "AKWAKWAK", "F\002ROSINGE", "COLOSSINGE",
	"CANINOS", "ARCANIN", "PTITARD", "TETARTE", "TARTARD", "ABRA", "KADABRA", "ALAKAZAM", "MACHOC", "MACHOPEUR",
	"MACKOGNEUR", "CH\002TIFLOR", "BOUSTIFLOR", "EMPIFLOR", "TENTACOOL", "TENTACRUEL", "RACAILLOU",
	"GRAVALANCH", "GROLEM", "PONYTA", "GALOPA", "RAMOLOSS", "FLAGADOSS", "MAGN\002TI", "MAGN\002TON",
	"CANARTICHO", "DODUO", "DODRIO", "OTARIA", "LAMANTINE", "TADMORV", "GROTADMORV", "KOKIYAS", "CRUSTABRI",
	"FANTOMINUS", "SPECTRUM", "ECTOPLASMA", "ONIX", "SOPORIFIK", "HYPNOMADE", "KRABBY", "KRABBOSS", "VOLTORBE",
	"\002LECTRODE", "NOEUNOEUF", "NOADKOKO", "OSSELAIT", "OSSATUEUR", "KICKLEE", "TYGNON", "EXCELANGUE",
	"SMOGO", "SMOGOGO", "RHINOCORNE", "RHINOF\002ROS", "LEVEINARD", "SAQUEDENEU", "KANGOUREX", "HYPOTREMPE",
	"HYPOC\002AN", "POISSIRENE", "POISSOROY", "STARI", "STAROSS", "M. MIME", "INS\002CATEUR", "LIPPOUTOU",
	"\002LEKTEK", "MAGMAR", "SCARABRUTE", "TAUROS", "MAGICARPE", "L\002VIATOR", "LOKHLASS", "M\002TAMORPH",
	"\002VOLI", "AQUALI", "VOLTALI", "PYROLI", "PORYGON", "AMONITA", "AMONISTAR", "KABUTO", "KABUTOPS",
	"PT\002RA", "RONFLEX", "ARTIKODIN", "\002LECTHOR", "SULFURA", "MINIDRACO", "DRACO", "DRACOLOSSE", "MEWTWO",
	"MEW", "GERMIGNON", "MACRONIUM", "M\002GANIUM", "H\002RICENDRE", "FEURISSON", "TYPHLOSION", "KAIMINUS",
	"CROCRODIL", "ALIGATUEUR", "FOUINETTE", "FOUINAR", "HOOTHOOT", "NOARFANG", "COXY", "COXYCLAQUE", "MIMIGAL",
	"MIGALOS", "NOSTENFER", "LOUPIO", "LANTURN", "PICHU", "M\002LO", "TOUDOUDOU", "TOGEPI", "TOGETIC", "NATU",
	"XATU", "WATTOUAT", "LAINERGIE", "PHARAMP", "JOLIFLOR", "MARILL", "AZUMARILL", "SIMULARBRE", "TARPAUD",
	"GRANIVOL", "FLORAVOL", "COTOVOL", "CAPUMAIN", "TOURNEGRIN", "H\002LIATRONC", "YANMA", "AXOLOTO",
	"MARAISTE", "MENTALI", "NOCTALI", "CORNEBRE", "ROIGADA", "FEUFOREVE", "ZARBI", "QULBUTOK\002", "GIRAFARIG",
	"POMDEPIK", "FORETRESS", "INSOLOURDO", "SCORPLANE", "STEELIX", "SNUBBULL", "GRANBULL", "QWILFISH",
	"CIZAYOX", "CARATROC", "SCARHINO", "FARFURET", "TEDDIURSA", "URSARING", "LIMAGMA", "VOLCAROPOD",
	"MARCACRIN", "COCHIGNON", "CORAYON", "R\002MORAID", "OCTILLERY", "CADOIZO", "D\002MANTA", "AIRMURE",
	"MALOSSE", "D\002MOLOSSE", "HYPOROI", "PHANPY", "DONPHAN", "PORYGON2", "CERFROUSSE", "QUEULORIOR",
	"DEBUGANT", "KAPOERA", "LIPPOUTI", "\002LEKID", "MAGBY", "\002CR\002MEUH", "LEUPHORIE", "RAIKOU", "ENTEI",
	"SUICUNE", "EMBRYLEX", "YMPHECT", "TYRANOCIF", "LUGIA", "HO-OH", "CELEBI", "ARCKO", "MASSKO", "JUNGKO",
	"POUSSIFEU", "GALIFEU", "BRAS\002GALI", "GOBOU", "FLOBIO", "LAGGRON", "MEDHYENA", "GRAHYENA", "ZIGZATON",
	"LIN\002ON", "CHENIPOTTE", "ARMULYS", "CHARMILLON", "BLINDALYS", "PAPINOX", "N\002NUPIOT", "LOMBRE",
	"LUDICOLO", "GRAINIPIOT", "PIFEUIL", "TENGALICE", "NIRONDELLE", "H\002L\002DELLE", "GO\002LISE", "BEKIPAN",
	"TARSAL", "KIRLIA", "GARDEVOIR", "ARAKDO", "MASKADRA", "BALIGNON", "CHAPIGNON", "PARECOOL", "VIGOROTH",
	"MONAFLEMIT", "NINGALE", "NINJASK", "MUNJA", "CHUCHMUR", "RAMBOUM", "BROUHABAM", "MAKUHITA", "HARIYAMA",
	"AZURILL", "TARINOR", "SKITTY", "DELCATTY", "T\002N\002FIX", "MYSDIBULE", "GALEKID", "GALEGON", "GALEKING",
	"M\002DITIKKA", "CHARMINA", "DYNAVOLT", "\002LECSPRINT", "POSIPI", "N\002GAPI", "MUCIOLE", "LUMIVOLE",
	"ROS\002LIA", "GLOUPTI", "AVALTOUT", "CARVANHA", "SHARPEDO", "WAILMER", "WAILORD", "CHAMALLOT",
	"CAM\002RUPT", "CHARTOR", "SPOINK", "GRORET", "SPINDA", "KRAKNOIX", "VIBRANINF", "LIB\002GON", "CACNEA",
	"CACTURNE", "TYLTON", "ALTARIA", "MANGRIFF", "S\002VIPER", "S\002L\002ROC", "SOLAROC", "BARLOCHE",
	"BARBICHA", "\002CRAPINCE", "COLHOMARD", "BALBUTO", "KAORINE", "LILIA", "VACILYS", "ANORITH", "ARMALDO",
	"BARPAU", "MILOBELLUS", "MORPH\002O", "KECLEON", "POLICHOMBR", "BRANETTE", "SKEL\002NOX", "T\002RACLOPE",
	"TROPIUS", "\002OKO", "ABSOL", "OK\002OK\002", "STALGAMIN", "ONIGLALI", "OBALIE", "PHOGLEUR", "KAIMORSE",
	"COQUIPERL", "SERPANG", "ROSABYSS", "RELICANTH", "LOVDISC", "DRABY", "DRACKHAUS", "DRATTAK", "TERHAL",
	"M\002TANG", "M\002TALOSSE", "REGIROCK", "REGICE", "REGISTEEL", "LATIAS", "LATIOS", "KYOGRE", "GROUDON",
	"RAYQUAZA", "JIRACHI", "DEOXYS", "TORTIPOUSS", "BOSKARA", "TORTERRA", "OUISTICRAM", "CHIMPENFEU",
	"SIMIABRAZ", "TIPLOUF", "PRINPLOUF", "PINGOL\002ON", "\002TOURMI", "\002TOURVOL", "\002TOURAPTOR",
	"KEUNOTOR", "CASTORNO", "CRIKZIK", "M\002LOKRIK", "LIXY", "LUXIO", "LUXRAY", "ROZBOUTON", "ROSERADE",
	"KRANIDOS", "CHARKOS", "DINOCLIER", "BASTIODON", "CHENITI", "CHENISELLE", "PAPILORD", "APITRINI",
	"APIREINE", "PACHIRISU", "MUST\002BOU\002E", "MUST\002FLOTT", "CERIBOU", "CERIFLOR", "SANCOKI", "TRITOSOR",
	"CAPIDEXTRE", "BAUDRIVE", "GRODRIVE", "LAPOREILLE", "LOCKPIN", "MAGIREVE", "CORBOSS", "CHAGLAM",
	"CHAFFREUX", "KORILLON", "MOUFOUETTE", "MOUFFLAIR", "ARCH\002OMIRE", "ARCH\002ODONG", "MANZAI", "MIME JR.",
	"PTIRAVI", "PIJAKO", "SPIRITOMB", "GRIKNOT", "CARMACHE", "CARCHACROK", "GOINFREX", "RIOLU", "LUCARIO",
	"HIPPOPOTAS", "HIPPODOCUS", "RAPION", "DRASCORE", "CRADOPAUD", "COATOX", "VORTENTE", "\002CAYON",
	"LUMIN\002ON", "BABIMANTA", "BLIZZI", "BLIZZAROI", "DIMORET", "MAGN\002ZONE", "COUDLANGUE", "RHINASTOC",
	"BOULDENEU", "\002LEKABLE", "MAGANON", "TOGEKISS", "YANMEGA", "PHYLLALI", "GIVRALI", "SCORVOL", "MAMMOCHON",
	"PORYGON-Z", "GALLAME", "TARINORME", "NOCTUNOIR", "MOMARTIK", "MOTISMA", "CR\002HELF", "CR\002FOLLET",
	"CR\002FADET", "DIALGA", "PALKIA", "HEATRAN", "REGIGIGAS", "GIRATINA", "CRESSELIA", "PHIONE", "MANAPHY",
	"DARKRAI", "SHAYMIN", "ARCEUS", "VICTINI", "VIP\002LIERRE", "LIANAJA", "MAJASPIC", "GRUIKUI", "GROTICHON",
	"ROITIFLAM", "MOUSTILLON", "MATELOUTRE", "CLAMIRAL", "RATENTIF", "MIRADAR", "PONCHIOT", "PONCHIEN",
	"MASTOUFFE", "CHACRIPAN", "L\002OPARDUS", "FEUILLAJOU", "FEUILOUTAN", "FLAMAJOU", "FLAMOUTAN", "FLOTAJOU",
	"FLOTOUTAN", "MUNNA", "MUSHANA", "POICHIGEON", "COLOMBEAU", "D\002FLAISAN", "Z\002BIBRON", "Z\002BLITZ",
	"NODULITHE", "G\002OLITHE", "GIGALITHE", "CHOVSOURIR", "RHINOLOVE", "ROTOTAUPE", "MINOTAUPE",
	"NANM\002OUIE", "CHARPENTI", "OUVRIFIER", "B\002TOCHEF", "TRITONDE", "BATRACN\002", "CRAPUSTULE",
	"JUDOKRAK", "KARACL\002E", "LARVEYETTE", "COUVERDURE", "MANTERNEL", "VENIPATTE", "SCOBOLIDE", "BRUTAPODE",
	"DOUDOUVET", "FARFADUVET", "CHLOROBULE", "FRAGILADY", "BARGANTUA", "MASCAIMAN", "ESCROCO", "CROCORIBLE",
	"DARUMAROND", "DARUMACHO", "MARACACHI", "CRABICOQUE", "CRABARAQUE", "BAGGIGUANE", "BAGGAID", "CRYPT\002RO",
	"TUTAFEH", "TUTANKAFER", "CARAPAGOS", "M\002GAPAGOS", "ARK\002APTI", "A\002ROPT\002RYX", "MIAMIASME",
	"MIASMAX", "ZORUA", "ZOROARK", "CHINCHIDOU", "PASHMILLA", "SCRUTELLA", "MESM\002RELLA", "SID\002RELLA",
	"NUCL\002OS", "M\002IOS", "SYMBIOS", "COUANETON", "LAKM\002CYGNE", "SORB\002B\002", "SORBOUL", "SORBOUBOUL",
	"VIVALDAIM", "HAYDAIM", "EMOLGA", "CARABING", "LANCARGOT", "TROMPIGNON", "GAULET", "VISKUSE", "MOYADE",
	"MAMANBO", "STATITIK", "MYGAVOLT", "GRINDUR", "NOACIER", "TIC", "CLIC", "CLITICLIC", "ANCHWATT",
	"LAMP\002ROIE", "OHMASSACRE", "LEWSOR", "NEITRAM", "FUN\002CIRE", "M\002LANCOLUX", "LUGULABRE",
	"COUPENOTTE", "INCISACHE", "TRANCHODON", "POLARHUME", "POLAGRIFFE", "HEXAGEL", "ESCARGAUME", "LIMASPEED",
	"LIMONDE", "KUNGFOUINE", "SHAOFOUINE", "DRAKKARMIN", "GRINGOLEM", "GOLEMASTOC", "SCALPION", "SCALPROIE",
	"FRISON", "FURAIGLON", "GUERIAIGLE", "VOSTOURNO", "VAUTUTRICE", "AFLAMANOIR", "FERMITE", "SOLOCHI",
	"DIAMAT", "TRIOXHYDRE", "PYRONILLE", "PYRAX", "COBALTIUM", "TERRAKIUM", "VIRIDIUM", "BOR\002AS", "FULGURIS",
	"RESHIRAM", "ZEKROM", "D\002M\002T\002ROS", "KYUREM", "KELDEO", "MELOETTA", "GENESECT", "MARISSON",
	"BOGU\002RISSE", "BLIND\002PIQUE", "FEUNNEC", "ROUSSIL", "GOUPELIN", "GRENOUSSE", "CROAPORAL", "AMPHINOBI",
	"SAPEREAU", "EXCAVARENNE", "PASSEROUGE", "BRAISILLON", "FLAMBUSARD", "L\002PIDONILLE", "P\002R\002GRAIN",
	"PRISMILLON", "H\002LIONCEAU", "N\002M\002LIOS", "FLAB\002B\002", "FLOETTE", "FLORGES", "CABRIOLAINE",
	"CHEVROUM", "PANDESPIEGLE", "PANDARBARE", "COUAFAREL", "PSYSTIGRI", "MISTIGRIX", "MONORPALE", "DIMOCLES",
	"EXAGIDE", "FLUVETIN", "COCOTINE", "SUCROQUIN", "CUPCANAILLE", "SEPIATOP", "SEPIATROCE", "OPERMINE",
	"GOLGOPATHE", "VENALGUE", "KRAVARECH", "FLINGOUSTE", "GAMBLAST", "GALVARAN", "IGUOLTA", "PTYRANIDUR",
	"REXILLIUS", "AMAGARA", "DRAGMARA", "NYMPHALI", "BRUTALIBR\002", "DEDENNE", "STRASSIE", "MUCUSCULE",
	"COLIMUCUS", "MUPLODOCUS", "TROUSSELIN", "BROC\002LOME", "DESS\002LIANDE", "PITROUILLE", "BANSHITROUYE",
	"GRELACON", "S\002RACRAWL", "SONISTRELLE", "BRUYVERNE", "XERNEAS", "YVELTAL", "ZYGARDE", "DIANCIE", "HOOPA",
	"VOLCANION", "BRINDIBOU", "EFFLECHE", "ARCH\002DUC", "FLAMIAOU", "MATOUFEU", "F\002LINFERNO", "OTAQUIN",
	"OTARLETTE", "ORATORIA", "PICASSAUT", "PICLAIRON", "BAZOUCAN", "MANGLOUTON", "ARGOUSTE", "LARVIBULE",
	"CHRYSAPILE", "LUCANON", "CRABAGARRE", "CRABOMINABLE", "PLUMELINE", "BOMBYDOU", "RUBOMBELLE", "ROCABOT",
	"LOUGAROC", "FROUSSARDINE", "VORAST\002RIE", "PR\002DAST\002RIE", "TIBOUDET", "BOURRINOS", "ARAQUA",
	"TARENBULLE", "MIMANTIS", "FLORAMANTIS", "SPODODO", "LAMPIGNON", "TRITOX", "MALAMANDRE", "NOUNOURSON",
	"CHELOURS", "CROQUINE", "CANDINE", "SUCREINE", "GU\002RILANDE", "GOUROUTAN", "QUARTERMAC", "SOVKIPOU",
	"SARMURAI", "BACABOUH", "TR\002PASSABLE", "CONCOMBAFFE", "TYPE:0", "SILVALLI\002", "M\002T\002NO",
	"DODOALA", "BOUMATA", "TOGEDEMARU", "MIMIQUI", "DENTICRISSE", "DRAIEUL", "SINISTRAIL", "B\002B\002CAILLE",
	"\002CAID", "\002KAISER", "TOKORICO", "TOKOPIYON", "TOKOTORO", "TOKOPISCO", "COSMOG", "COSMOVUM",
	"SOLGALEO", "LUNALA", "Z\002ROID", "MOUSCOTO", "CANCRELOVE", "CABLIFERE", "BAMBOISELLE", "KATAGAMI",
	"ENGLOUTYRAN", "NECROZMA", "MAGEARNA", "MARSHADOW", "V\002MINI", "MANDRILLON", "AMA-AMA", "PIERROTEKNIK",
	"ZERAORA",
	};
	if (n >= 1 && n <= int(sizeof(kNames) / sizeof(kNames[0]))) {
		return kNames[n - 1];
	}
	return "POK\002MON";
}

class Engine {
public:
	// A value has to stay the same this many frames before it counts (a death, a new Pokemon).
	enum : int { kSteadyFrames = 30, kBannerFrames = 270, kSendEvery = 180 };

	// From the environment, once at start.
	void configure() {
		const char* mods = std::getenv("POKECOOP_MODS");
		m_soulLink = mods && std::strstr(mods, "soullink");
		m_levelCap = mods && std::strstr(mods, "plafond");
		m_caps.clear();
		if (const char* caps = std::getenv("POKECOOP_LEVELCAPS")) {
			std::stringstream in(caps);
			std::string item;
			while (std::getline(in, item, ',')) {
				const int v = std::atoi(item.c_str());
				if (v > 0 && v <= 100) {
					m_caps.push_back(v);
				}
			}
		}
		const char* dir = std::getenv("POKECOOP_MOD_STATE");
		m_statePath = dir && *dir ? std::string(dir) : std::string();
		if (m_soulLink) {
			load();
		}
		if (m_levelCap && m_caps.empty()) {
			say("PLAFOND DE NIVEAU INDISPONIBLE POUR CE JEU");
		}
	}

	bool enabled() const { return m_soulLink || m_levelCap; }
	bool soulLink() const { return m_soulLink; }
	bool levelCap() const { return m_levelCap; }

	// Emulation thread, once per frame.
	void frame(Game& game) {
		m_frame++;
		if (!enabled()) {
			return;
		}
		Mon party[6];
		int count = 0;
		if (!game.party(party, count) || count < 0 || count > 6) {
			for (Slot& s : m_slots) {
				s.frames = 0;
			}
			flush();
			return;
		}
		int cap = 0;
		if (m_levelCap && !m_caps.empty()) {
			const int badges = game.badges();
			if (badges >= 0) {
				cap = m_caps[std::min<size_t>(size_t(badges), m_caps.size() - 1)];
				if (cap != m_shownCap) {
					say("PLAFOND DE NIVEAU : " + std::to_string(cap));
					m_shownCap = cap;
				}
			}
		}
		// A whole party of dead Pokemon: the run is lost.  Their HP is left alone then, since a
		// game with nobody standing outside a battle can hang (HeartGold stays on a black fade).
		int standing = 0, members = 0;
		for (int i = 0; i < count; i++) {
			const Mon& m = party[i];
			if (m.id == 0 || m.egg || m.species == 0) {
				continue;
			}
			members++;
			const auto c = m_captures.find(m.location);
			const bool zoneMon = c != m_captures.end() && c->second.id == m.id;
			if (!m_dead.count(m.id) && !(zoneMon && m_deadZones.count(m.location)) && m.hp > 0) {
				standing++;
			}
		}
		m_partyLost = m_soulLink && members > 0 && standing == 0 && !m_dead.empty();
		if (m_partyLost && !m_saidLost) {
			say("TOUTE TON \002QUIPE EST MORTE : PARTIE PERDUE");
			m_saidLost = true;
		} else if (!m_partyLost) {
			m_saidLost = false;
		}
		for (int i = 0; i < 6; i++) {
			Slot& s = m_slots[i];
			const Mon& m = party[i];
			if (i >= count || m.id == 0 || m.egg || m.species == 0) {
				s = Slot{};
				continue;
			}
			if (s.id != m.id) {
				s = Slot{};
				s.id = m.id;
			}
			s.frames++;
			s.zeroFrames = m.hp == 0 ? s.zeroFrames + 1 : 0;
			if (s.frames < kSteadyFrames) {
				continue;
			}
			if (m_soulLink) {
				soulLinkSlot(game, i, m, s);
			}
			if (cap > 0) {
				capSlot(game, i, m, cap);
			}
		}
		flush();
	}

	// What to send to the partners now (empty: nothing due).  The receiver takes the union.
	std::vector<uint8_t> outgoing() {
		std::vector<uint8_t> out;
		if (!m_soulLink || (!m_sendNow && m_frame - m_lastSend < kSendEvery)) {
			return out;
		}
		m_sendNow = false;
		m_lastSend = m_frame;
		std::set<uint16_t> places = m_deadZones;
		for (const auto& c : m_captures) {
			places.insert(c.first);
		}
		const size_t n = std::min<size_t>(places.size(), size_t(kMaxEntries));
		out = { 'S', 'L', 1, uint8_t(n & 0xFF), uint8_t(n >> 8) };
		size_t k = 0;
		for (uint16_t place : places) {
			if (k++ == n) {
				break;
			}
			const auto c = m_captures.find(place);
			const uint16_t species = c == m_captures.end() ? 0 : c->second.species;
			const uint8_t flags = m_deadZones.count(place) ? 1 : 0;
			out.insert(out.end(), { uint8_t(place & 0xFF), uint8_t(place >> 8), uint8_t(species & 0xFF), uint8_t(species >> 8), flags });
		}
		return out;
	}

	// Another player's message, with the name they play under: their whole state each time.
	void receive(const uint8_t* data, size_t size, const std::string& from) {
		if (!m_soulLink || size < 5 || data[0] != 'S' || data[1] != 'L' || data[2] != 1) {
			return;
		}
		const size_t n = size_t(data[3] | (data[4] << 8));
		if (n > kMaxEntries || size < 5 + n * 5) {
			return;
		}
		const std::string who = upper(from);
		std::map<uint16_t, Partner>& theirs = m_partners[who];
		for (size_t k = 0; k < n; k++) {
			const uint8_t* e = data + 5 + k * 5;
			const uint16_t place = uint16_t(e[0] | (e[1] << 8));
			const uint16_t species = uint16_t(e[2] | (e[3] << 8));
			const bool dead = e[4] & 1;
			Partner& p = theirs[place];
			if (species && p.species != species) {
				p.species = species;
				m_dirty = true;
				const auto mine = m_captures.find(place);
				if (mine != m_captures.end() && !m_deadZones.count(place)) {
					say(std::string(speciesName(mine->second.species)) + " EST LI\002 A " + speciesName(species) + of(who));
				}
			}
			if (dead && !p.dead) {
				p.dead = true;
				m_dirty = true;
			}
			if (dead && !m_deadZones.count(place)) {
				m_deadZones.insert(place);
				m_dirty = true;
				m_sendNow = true;
				const auto mine = m_captures.find(place);
				if (mine != m_captures.end() && !m_dead.count(mine->second.id)) {
					say(std::string(speciesName(species ? species : 0)) + of(who) + " EST MORT. " + speciesName(mine->second.species) +
					    " MEURT AVEC LUI");
				}
			}
		}
	}

	// A partner just joined: send everything at once.
	void peerJoined() { m_sendNow = true; }

	// Draws the current banner at the top of a w x h screen (put(x, y, r, g, b)), any thread
	// (the emulator holds its own lock around frame() and draw()).
	template <typename Put>
	void draw(int w, int h, Put put) const {
		if (m_banners.empty() || w < 64 || h < 32) {
			return;
		}
		const std::string& text = m_banners.front();
		const int perLine = std::max(8, (w - 16) / 6);
		std::vector<std::string> lines = wrap(text, size_t(perLine));
		if (lines.size() > 3) {
			lines.resize(3);
		}
		const int boxH = 8 + int(lines.size()) * 10;
		auto fill = [&](int x, int y, int fw, int fh, uint8_t r, uint8_t g, uint8_t b) {
			for (int j = 0; j < fh; j++) {
				for (int i = 0; i < fw; i++) {
					const int px = x + i, py = y + j;
					if (px >= 0 && py >= 0 && px < w && py < h) {
						put(px, py, r, g, b);
					}
				}
			}
		};
		fill(4, 4, w - 8, boxH, 18, 22, 34);
		fill(4, 4, w - 8, 1, 214, 172, 74);
		fill(4, 4 + boxH - 1, w - 8, 1, 214, 172, 74);
		fill(4, 4, 1, boxH, 214, 172, 74);
		fill(w - 5, 4, 1, boxH, 214, 172, 74);
		for (size_t l = 0; l < lines.size(); l++) {
			const std::string& s = lines[l];
			const int x0 = std::max(8, (w - int(s.size()) * 6) / 2), y0 = 9 + int(l) * 10;
			for (size_t c = 0; c < s.size(); c++) {
				const uint8_t* rows = CoopRoulette::detail::glyph(s[c]);
				if (!rows) {
					continue;
				}
				for (int row = 0; row < 7; row++) {
					for (int col = 0; col < 5; col++) {
						if (rows[row] & (0x10 >> col)) {
							fill(x0 + int(c) * 6 + col, y0 + row, 1, 1, 255, 236, 180);
						}
					}
				}
			}
		}
	}

	// For the test labs.
	std::string debug() const {
		size_t linked = 0;
		for (const auto& player : m_partners) {
			linked += player.second.size();
		}
		std::string s = "soullink=" + std::to_string(m_soulLink) + " plafond=" + std::to_string(m_levelCap) +
		                " captures=" + std::to_string(m_captures.size()) + " morts=" + std::to_string(m_dead.size()) +
		                " zonesmortes=" + std::to_string(m_deadZones.size()) + " horsregle=" + std::to_string(m_extras.size()) +
		                " joueurs=" + std::to_string(m_partners.size()) + " lies=" + std::to_string(linked) + " cap=" + std::to_string(m_shownCap);
		if (!m_banners.empty()) {
			s += " bandeau=\"" + m_banners.front() + "\"";
		}
		return s;
	}

	// For the test labs: what is known about a Pokemon of the party.
	bool isDead(uint64_t id) const { return m_dead.count(id) != 0; }

private:
	enum : size_t { kMaxEntries = 400 };

	struct Slot {
		uint64_t id = 0;
		int frames = 0;
		int zeroFrames = 0;
		int writes = 0;
	};
	struct Capture {
		uint64_t id = 0;
		uint16_t species = 0;
	};
	struct Partner {
		uint16_t species = 0;
		bool dead = false;
	};

	void soulLinkSlot(Game& game, int slot, const Mon& m, Slot& s) {
		const auto mine = m_captures.find(m.location);
		const bool known = (mine != m_captures.end() && mine->second.id == m.id) || m_extras.count(m.id) || m_dead.count(m.id);
		if (!known) {
			if (mine == m_captures.end()) {
				m_captures[m.location] = { m.id, m.species };
				m_dirty = true;
				m_sendNow = true;
				int links = 0;
				const std::string linked = linkedTo(m.location, links);
				if (m_deadZones.count(m.location)) {
					say(std::string(speciesName(m.species)) + (links > 1 ? " MEURT : SES LI\002S " + linked + " SONT D\002JA MORTS"
					                                            : " MEURT : SON LI\002 " + (links ? linked + " " : std::string()) + "EST D\002JA MORT"));
				} else if (links) {
					say(std::string(speciesName(m.species)) + " EST LI\002 A " + linked);
				} else {
					say(std::string(speciesName(m.species)) + " EST TON POK\002MON DE CETTE ZONE");
				}
			} else {
				m_extras.insert(m.id);
				m_dirty = true;
				say(std::string(speciesName(m.species)) + " EST HORS R\002GLE : ZONE D\002JA PRISE");
			}
		}
		const bool zoneMon = m_captures.count(m.location) && m_captures[m.location].id == m.id;
		bool dead = m_dead.count(m.id) || (zoneMon && m_deadZones.count(m.location));
		if (!dead && s.zeroFrames >= kSteadyFrames) {
			m_dead.insert(m.id);
			m_dirty = true;
			dead = true;
			if (zoneMon) {
				m_deadZones.insert(m.location);
				m_sendNow = true;
				int links = 0;
				const std::string linked = linkedTo(m.location, links);
				if (links) {
					say(std::string(speciesName(m.species)) + " EST MORT. " + linked + (links > 1 ? " MEURENT AUSSI" : " MEURT AUSSI"));
				} else {
					say(std::string(speciesName(m.species)) + " EST MORT");
				}
			} else {
				say(std::string(speciesName(m.species)) + " EST MORT");
			}
		}
		if (dead && !m_dead.count(m.id)) {
			m_dead.insert(m.id);
			m_dirty = true;
		}
		// Put a dead Pokemon back to 0 HP; pause after a few refusals so a stuck write does not
		// run every frame (a battle refuses them for a while), and try again every 5 seconds.
		if (s.writes >= 20 && m_frame % 300 == 0) {
			s.writes = 0;
		}
		if (dead && m.hp != 0 && s.writes < 20 && !m_partyLost) {
			s.writes++;
			if (game.setHp(slot, 0)) {
				s.zeroFrames = kSteadyFrames;
			}
		}
	}

	void capSlot(Game& game, int slot, const Mon& m, int cap) {
		if (m.level < cap || m.level >= 100) {
			return;
		}
		if (!m_atCap.count(m.id)) {
			m_atCap.insert(m.id);
			say(std::string(speciesName(m.species)) + (m.level > cap ? " D\002PASSE LE PLAFOND (" : " A ATTEINT LE PLAFOND (") +
			    std::to_string(cap) + ")");
		}
		const uint32_t start = levelStart(m.level, m.exp, m.growth);
		if (m.exp > start) {
			game.setExp(slot, start);
		}
	}

	// " DE <name>" for a player's Pokemon (nothing when the name is unknown).
	static std::string of(const std::string& name) {
		return name.empty() ? std::string() : " DE " + name;
	}

	// The other players' Pokemon of a place: "SALAMECHE DE ALEX, CARAPUCE DE SAM ET ..." and how many.
	std::string linkedTo(uint16_t place, int& count) const {
		std::vector<std::string> names;
		for (const auto& player : m_partners) {
			const auto p = player.second.find(place);
			if (p != player.second.end() && p->second.species) {
				names.push_back(std::string(speciesName(p->second.species)) + of(player.first));
			}
		}
		count = int(names.size());
		std::string out;
		for (size_t i = 0; i < names.size(); i++) {
			out += (i == 0 ? "" : i + 1 == names.size() ? " ET " : ", ") + names[i];
		}
		return out;
	}

	static std::string upper(const std::string& s) {
		std::string out;
		for (char c : s) {
			if (c >= 'a' && c <= 'z') {
				c = char(c - 'a' + 'A');
			}
			out += CoopRoulette::detail::glyph(c) || c == ' ' ? c : '?';
			if (out.size() >= 12) {
				break;
			}
		}
		return out;
	}

	static std::string trimmed(const std::string& s) {
		const size_t a = s.find_first_not_of(" \t\r\n");
		if (a == std::string::npos) {
			return std::string();
		}
		const size_t b = s.find_last_not_of(" \t\r\n");
		return s.substr(a, b - a + 1);
	}

	static std::vector<std::string> wrap(const std::string& text, size_t width) {
		std::vector<std::string> lines;
		std::string line, word;
		std::stringstream in(text);
		while (in >> word) {
			if (!line.empty() && line.size() + 1 + word.size() > width) {
				lines.push_back(line);
				line.clear();
			}
			while (word.size() > width) {
				lines.push_back(word.substr(0, width));
				word = word.substr(width);
			}
			line += (line.empty() ? "" : " ") + word;
		}
		if (!line.empty()) {
			lines.push_back(line);
		}
		return lines;
	}

	void say(const std::string& text) {
		if (m_banners.size() >= 6) {
			m_banners.pop_back();
		}
		m_banners.push_back(text);
		if (m_banners.size() == 1) {
			m_bannerUntil = m_frame + kBannerFrames;
		}
	}

	void flush() {
		if (!m_banners.empty() && m_frame >= m_bannerUntil) {
			m_banners.pop_front();
			m_bannerUntil = m_frame + kBannerFrames;
		}
		if (m_dirty && m_frame - m_lastSave >= 30) {
			save();
			m_lastSave = m_frame;
		}
	}

	std::string statePath() const {
		return m_statePath + "/soullink.txt";
	}

	void load() {
		if (m_statePath.empty()) {
			return;
		}
		std::string text;
		if (FILE* f = file::open(statePath(), "rb")) {
			char buffer[4096];
			size_t got;
			while ((got = std::fread(buffer, 1, sizeof(buffer), f)) > 0) {
				text.append(buffer, got);
			}
			std::fclose(f);
		}
		std::istringstream in(text);
		std::string word, oldName;
		while (in >> word) {
			if (word == "cap") {
				unsigned place = 0, species = 0;
				std::string id;
				in >> place >> id >> species;
				m_captures[uint16_t(place)] = { std::strtoull(id.c_str(), nullptr, 16), uint16_t(species) };
			} else if (word == "extra" || word == "dead") {
				std::string id;
				in >> id;
				(word == "extra" ? m_extras : m_dead).insert(std::strtoull(id.c_str(), nullptr, 16));
			} else if (word == "zone") {
				unsigned place = 0;
				in >> place;
				m_deadZones.insert(uint16_t(place));
			} else if (word == "partner") {
				// v2: the player's name ends the line; v1 had one partner, named by a "name" line.
				unsigned place = 0, species = 0, dead = 0;
				std::string who;
				in >> place >> species >> dead;
				std::getline(in, who);
				m_partners[upper(trimmed(who))][uint16_t(place)] = { uint16_t(species), dead != 0 };
			} else if (word == "name") {
				std::getline(in, oldName);
				oldName = upper(trimmed(oldName));
			} else {
				std::string rest;
				std::getline(in, rest);
			}
		}
		// A file of the two players' version: its partner lines belong to the name it kept.
		const auto unnamed = m_partners.find(std::string());
		if (!oldName.empty() && unnamed != m_partners.end()) {
			std::map<uint16_t, Partner>& theirs = m_partners[oldName];
			for (const auto& p : unnamed->second) {
				theirs.insert(p);
			}
			m_partners.erase(std::string());
		}
	}

	void save() {
		m_dirty = false;
		if (m_statePath.empty()) {
			return;
		}
		char id[20];
		std::ostringstream out;
		out << "v2\n";
		for (const auto& c : m_captures) {
			std::snprintf(id, sizeof(id), "%016llx", static_cast<unsigned long long>(c.second.id));
			out << "cap " << c.first << ' ' << id << ' ' << c.second.species << '\n';
		}
		for (uint64_t x : m_dead) {
			std::snprintf(id, sizeof(id), "%016llx", static_cast<unsigned long long>(x));
			out << "dead " << id << '\n';
		}
		for (uint64_t x : m_extras) {
			std::snprintf(id, sizeof(id), "%016llx", static_cast<unsigned long long>(x));
			out << "extra " << id << '\n';
		}
		for (uint16_t z : m_deadZones) {
			out << "zone " << z << '\n';
		}
		for (const auto& player : m_partners) {
			for (const auto& p : player.second) {
				out << "partner " << p.first << ' ' << p.second.species << ' ' << (p.second.dead ? 1 : 0) << ' ' << player.first << '\n';
			}
		}
		const std::string target = statePath(), temp = target + ".tmp", data = out.str();
		FILE* f = file::open(temp, "wb");
		if (!f) {
			return;
		}
		const bool written = std::fwrite(data.data(), 1, data.size(), f) == data.size();
		if (std::fclose(f) != 0 || !written) {
			file::remove(temp);
			return;
		}
		// Windows does not replace an existing file by renaming onto it.
		if (!file::rename(temp, target)) {
			file::remove(target);
			file::rename(temp, target);
		}
	}

	bool m_soulLink = false;
	bool m_levelCap = false;
	std::vector<int> m_caps;
	std::string m_statePath;

	uint64_t m_frame = 0;
	uint64_t m_lastSend = 0;
	uint64_t m_lastSave = 0;
	uint64_t m_bannerUntil = 0;
	bool m_sendNow = true;
	bool m_dirty = false;
	bool m_partyLost = false;
	bool m_saidLost = false;
	int m_shownCap = 0;

	Slot m_slots[6];
	std::map<uint16_t, Capture> m_captures;   // place -> the player's Pokemon of the place
	std::set<uint64_t> m_dead;
	std::set<uint64_t> m_extras;
	std::set<uint16_t> m_deadZones;            // places whose linked Pokemon are dead (anyone's death)
	std::map<std::string, std::map<uint16_t, Partner>> m_partners;   // player -> place -> their Pokemon of the place
	std::set<uint64_t> m_atCap;                // said once per Pokemon
	std::deque<std::string> m_banners;
};

} // namespace CoopNuzlocke
