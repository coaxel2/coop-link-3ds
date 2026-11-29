// Pokemon Coop: the Pokemon of Ultra Sun and Ultra Moon as the games keep them (PK7, 0x104 bytes
// in the party), decoded and written back for the Soul Link and level cap mods.
//
// Everything follows PKHeX (PokeCrypto.Decrypt67/Encrypt67, PK7, G6PKM): the encryption
// constant at 0x00 is the seed of a LCG (0x41C64E6D, 0x6073) whose high halves are XORed onto
// the u16 words of 0x08-0xE7 and, from a fresh seed, of the party stats 0xE8-0x103; the four
// 56-byte blocks of 0x08-0xE7 are shuffled by ((EC >> 13) & 31) through BlockPosition.  The
// checksum at 0x06 is the sum of the u16 words of 0x08-0xE7, decrypted; 0x04 is 0.
//
// Header only, no dependency: the unit test builds it on its own.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace UsumPk7 {

constexpr size_t kPartySize = 0x104;
constexpr size_t kStoredSize = 0xE8;
constexpr size_t kBlockSize = 56;
constexpr int kMaxSpecies = 807;

// PKHeX's BlockPosition (24 orders, then 0-7 again so that a 5-bit value needs no modulo).
constexpr uint8_t kBlockPosition[32 * 4] = {
    0, 1, 2, 3, 0, 1, 3, 2, 0, 2, 1, 3, 0, 3, 1, 2, 0, 2, 3, 1, 0, 3, 2, 1, 1, 0, 2, 3, 1, 0, 3, 2,
    2, 0, 1, 3, 3, 0, 1, 2, 2, 0, 3, 1, 3, 0, 2, 1, 1, 2, 0, 3, 1, 3, 0, 2, 2, 1, 0, 3, 3, 1, 0, 2,
    2, 3, 0, 1, 3, 2, 0, 1, 1, 2, 3, 0, 1, 3, 2, 0, 2, 1, 3, 0, 3, 1, 2, 0, 2, 3, 1, 0, 3, 2, 1, 0,
    0, 1, 2, 3, 0, 1, 3, 2, 0, 2, 1, 3, 0, 3, 1, 2, 0, 2, 3, 1, 0, 3, 2, 1, 1, 0, 2, 3, 1, 0, 3, 2,
};
constexpr uint8_t kBlockPositionInvert[32] = {
    0, 1, 2, 4, 3, 5, 6, 7, 12, 18, 13, 19, 8, 10, 14, 20, 16, 22, 9, 11, 15, 21, 17, 23,
    0, 1, 2, 4, 3, 5, 6, 7,
};

inline uint16_t Rd16(const uint8_t* p) {
    return uint16_t(p[0] | (p[1] << 8));
}
inline uint32_t Rd32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
inline void Wr16(uint8_t* p, uint16_t v) {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
}
inline void Wr32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; i++) {
        p[i] = uint8_t(v >> (8 * i));
    }
}

inline void Crypt(uint8_t* data, size_t size, uint32_t seed) {
    for (size_t i = 0; i + 1 < size; i += 2) {
        seed = 0x41C64E6Du * seed + 0x00006073u;
        Wr16(data + i, uint16_t(Rd16(data + i) ^ uint16_t(seed >> 16)));
    }
}

// Block i becomes the block that was at kBlockPosition[sv * 4 + i] (PKHeX's Shuffle).
inline void Shuffle(uint8_t* blocks, uint32_t sv) {
    uint8_t copy[4 * kBlockSize];
    memcpy(copy, blocks, sizeof(copy));
    for (int i = 0; i < 4; i++) {
        memcpy(blocks + i * kBlockSize, copy + kBlockPosition[sv * 4 + i] * kBlockSize, kBlockSize);
    }
}

inline void Decrypt(uint8_t* d) {
    const uint32_t ec = Rd32(d);
    Crypt(d + 8, kStoredSize - 8, ec);
    Crypt(d + kStoredSize, kPartySize - kStoredSize, ec);
    Shuffle(d + 8, (ec >> 13) & 31);
}

inline void Encrypt(uint8_t* d) {
    const uint32_t ec = Rd32(d);
    Shuffle(d + 8, kBlockPositionInvert[(ec >> 13) & 31]);
    Crypt(d + 8, kStoredSize - 8, ec);
    Crypt(d + kStoredSize, kPartySize - kStoredSize, ec);
}

inline uint16_t Checksum(const uint8_t* d) {
    uint16_t sum = 0;
    for (size_t i = 8; i < kStoredSize; i += 2) {
        sum = uint16_t(sum + Rd16(d + i));
    }
    return sum;
}

// Decrypted data whose sanity word and checksum agree.
inline bool ChecksumValid(const uint8_t* d) {
    return Rd16(d + 4) == 0 && Checksum(d) == Rd16(d + 6);
}

// Fields of decrypted data (PK7).
inline uint32_t EncryptionConstant(const uint8_t* d) { return Rd32(d + 0x00); }
inline uint16_t Species(const uint8_t* d) { return Rd16(d + 0x08); }
inline uint32_t Exp(const uint8_t* d) { return Rd32(d + 0x10); }
inline uint32_t Pid(const uint8_t* d) { return Rd32(d + 0x18); }
inline bool IsEgg(const uint8_t* d) { return (Rd32(d + 0x74) >> 30) & 1; }
inline uint16_t MetLocation(const uint8_t* d) { return Rd16(d + 0xDA); }
inline uint8_t Level(const uint8_t* d) { return d[0xEC]; }
inline uint16_t Hp(const uint8_t* d) { return Rd16(d + 0xF0); }
inline uint16_t MaxHp(const uint8_t* d) { return Rd16(d + 0xF2); }
// Shiny from generation 6 on: the trainer's ID (0x0C) and secret ID (0x0E) against the PID's halves.
inline bool IsShiny(const uint8_t* d) {
    const uint32_t pid = Pid(d);
    return (Rd16(d + 0x0C) ^ Rd16(d + 0x0E) ^ (pid & 0xFFFF) ^ (pid >> 16)) < 16;
}

// The highest EXP any curve allows at level 100 (fluctuating).
constexpr uint32_t kMaxExp = 1640000;

// A party Pokemon whose values make sense: what is decided from it may kill a Pokemon.
inline bool Plausible(const uint8_t* d) {
    const uint16_t species = Species(d);
    if (species == 0 || species > kMaxSpecies || Exp(d) > kMaxExp) {
        return false;
    }
    if (IsEgg(d)) {
        return true;
    }
    const uint8_t level = Level(d);
    const uint16_t maxHp = MaxHp(d);
    return level >= 1 && level <= 100 && maxHp >= 1 && maxHp <= 999 && Hp(d) <= maxHp;
}

enum class Form { None, Encrypted, Plain };

// Raw bytes from memory into decrypted ones.  The games keep their Pokemon encrypted; data that
// is already in clear (the game in the middle of reading it) is read too but tells Form::Plain,
// and is never written back.
inline Form Decode(const uint8_t* raw, uint8_t* plain) {
    memcpy(plain, raw, kPartySize);
    Decrypt(plain);
    if (ChecksumValid(plain) && Species(plain) != 0) {
        return Form::Encrypted;
    }
    if (ChecksumValid(raw) && Species(raw) != 0) {
        memcpy(plain, raw, kPartySize);
        return Form::Plain;
    }
    return Form::None;
}

// Changes on decrypted data, the checksum kept right.
inline void SetHp(uint8_t* d, uint16_t hp) {
    Wr16(d + 0xF0, hp);      // party stats: outside the checksum
}
inline void SetExp(uint8_t* d, uint32_t exp) {
    Wr32(d + 0x10, exp);
    Wr16(d + 6, Checksum(d));
}


// The trade evolutions of Ultra Sun and Ultra Moon, as the games do them after a trade: the
// species, the item it must hold (0: none, which an Everstone stops) or the species it must be
// traded for (Karrablast and Shelmet).  The evolution table is not in memory; this one is
// Bulbapedia's "Methods of evolution", trade (generation VII).
struct TradeEvolution {
    uint16_t from, item, partner, to;
    const char16_t* french;
    const char16_t* english;
};
constexpr uint16_t kEverstone = 229;
constexpr TradeEvolution kTradeEvolutions[] = {
    {64, 0, 0, 65, u"Alakazam", u"Alakazam"},
    {67, 0, 0, 68, u"Mackogneur", u"Machamp"},
    {75, 0, 0, 76, u"Grolem", u"Golem"},
    {93, 0, 0, 94, u"Ectoplasma", u"Gengar"},
    {525, 0, 0, 526, u"Gigalithe", u"Gigalith"},
    {533, 0, 0, 534, u"B\u00e9tochef", u"Conkeldurr"},
    {708, 0, 0, 709, u"Dess\u00e9liande", u"Trevenant"},
    {710, 0, 0, 711, u"Banshitrouye", u"Gourgeist"},
    {588, 0, 616, 589, u"Lan\u00e7argot", u"Escavalier"},
    {616, 0, 588, 617, u"Limaspeed", u"Accelgor"},
    {61, 221, 0, 186, u"Tarpaud", u"Politoed"},      // King's Rock
    {79, 221, 0, 199, u"Roigada", u"Slowking"},
    {95, 233, 0, 208, u"Steelix", u"Steelix"},       // Metal Coat
    {123, 233, 0, 212, u"Cizayox", u"Scizor"},
    {117, 235, 0, 230, u"Hyporoi", u"Kingdra"},      // Dragon Scale
    {137, 252, 0, 233, u"Porygon2", u"Porygon2"},    // Up-Grade
    {366, 226, 0, 367, u"Serpang", u"Huntail"},      // Deep Sea Tooth
    {366, 227, 0, 368, u"Rosabyss", u"Gorebyss"},    // Deep Sea Scale
    {112, 321, 0, 464, u"Rhinastoc", u"Rhyperior"},  // Protector
    {125, 322, 0, 466, u"\u00c9lekable", u"Electivire"},  // Electirizer
    {126, 323, 0, 467, u"Maganon", u"Magmortar"},    // Magmarizer
    {233, 324, 0, 474, u"Porygon-Z", u"Porygon-Z"},  // Dubious Disc
    {356, 325, 0, 477, u"Noctunoir", u"Dusknoir"},   // Reaper Cloth
    {349, 537, 0, 350, u"Milobellus", u"Milotic"},   // Prism Scale
    {682, 647, 0, 683, u"Cocotine", u"Aromatisse"},  // Sachet
    {684, 646, 0, 685, u"Cupcanaille", u"Slurpuff"}, // Whipped Dream
};

// A personal entry (0x54 bytes in these games): base HP, Attack, Defence, Speed, Sp. Attack,
// Sp. Defence at 0-5, the three abilities at 0x18-0x1A, the index of the forms' entries at 0x1C.
using PersonalFn = const uint8_t* (*)(void* ctx, uint16_t species, uint8_t form);

// Its stats from a personal entry, as the games compute them (generation III to VII).
inline void Stats(const uint8_t* d, const uint8_t* personal, uint16_t out[6]) {
    const uint32_t iv32 = Rd32(d + 0x74);
    const uint8_t hyperTrained = d[0xDE];   // hyper training: HP, Atk, Def, SpA, SpD, Spe
    static const int kHyperBit[6] = {0, 1, 2, 5, 3, 4};
    const int level = Level(d), nature = d[0x1C] % 25;
    for (int st = 0; st < 6; st++) {
        const int iv = ((hyperTrained >> kHyperBit[st]) & 1) ? 31 : int((iv32 >> (5 * st)) & 31);
        const int n = (2 * personal[st] + iv + d[0x1E + st] / 4) * level / 100;
        if (st == 0) {
            out[0] = uint16_t(n + level + 10);
            continue;
        }
        const int i = st - 1;   // attack, defence, speed, sp. attack, sp. defence
        int v = n + 5;
        if (nature / 5 != nature % 5) {
            if (nature / 5 == i) {
                v = v * 110 / 100;
            } else if (nature % 5 == i) {
                v = v * 90 / 100;
            }
        }
        out[st] = uint16_t(v);
    }
}

// A received Pokemon (decrypted, checksum right), traded for one of `given` species: evolved
// if its species does so by trade, as the game would after a trade (item taken, ability of the
// same slot, stats, name if never nicknamed, damage kept).  The evolved species' name in its
// language comes back in `name`; false and nothing changed when it does not evolve.
inline bool TradeEvolve(uint8_t* d, uint16_t given, PersonalFn personal, void* ctx, const char16_t** name) {
    if (IsEgg(d)) {
        return false;
    }
    const uint16_t species = Species(d), item = Rd16(d + 0x0A);
    const uint8_t form = uint8_t(d[0x1D] >> 3);
    if (item == kEverstone) {
        return false;
    }
    const TradeEvolution* e = nullptr;
    for (const TradeEvolution& t : kTradeEvolutions) {
        if (t.from == species && (t.item == 0 || t.item == item) && (t.partner == 0 || t.partner == given)) {
            e = &t;
            break;
        }
    }
    if (!e) {
        return false;
    }
    const uint8_t* p = personal(ctx, e->to, form);
    if (!p) {
        return false;
    }
    Wr16(d + 0x08, e->to);
    if (e->item) {
        Wr16(d + 0x0A, 0);
    }
    const uint8_t slot = d[0x15] == 4 ? 2 : d[0x15] == 2 ? 1 : 0;
    d[0x14] = p[0x18 + slot];
    const char16_t* shown = d[0xE3] == 3 ? e->french : e->english;
    if (!((Rd32(d + 0x74) >> 31) & 1) && (d[0xE3] == 2 || d[0xE3] == 3)) {
        // Never nicknamed: the species' name (12 letters at most, then 0).
        uint8_t nick[0x1A] = {};
        for (size_t k = 0; k < 12 && shown[k]; k++) {
            Wr16(nick + 2 * k, uint16_t(shown[k]));
        }
        memcpy(d + 0x40, nick, sizeof(nick));
    }
    Wr16(d + 6, Checksum(d));
    uint16_t st[6];
    Stats(d, p, st);
    const int oldMax = MaxHp(d), hp = Hp(d);
    Wr16(d + 0xF2, st[0]);
    for (int i = 1; i < 6; i++) {
        Wr16(d + 0xF2 + 2 * i, st[i]);
    }
    if (hp != 0) {
        const int now = hp + int(st[0]) - oldMax;
        Wr16(d + 0xF0, uint16_t(now < 1 ? 1 : now > st[0] ? st[0] : now));
    }
    if (name) {
        *name = shown;
    }
    return true;
}

} // namespace UsumPk7
