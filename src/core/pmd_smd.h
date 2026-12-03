// Pokemon Mega Donjon Mystere (Super Mystery Dungeon, 3DS, Europe, titre 0004000000174400).
// Mesure au labo le 2026-11-20 (docs/pmd/mega.md, ~/pokemon-labo/mega/RESULTATS.md).
//
// Le meme moteur que Les Portes de l'Infini (pmd_gti.h), d'autres adresses.  Meme plan d'etage pour
// tous les joueurs d'un salon : la carte aleatoire d'un etage vient de la graine de l'etage (table
// D+0x28, lue par 0x6DA014(D) dans les constructeurs de carte 0x33E6A8, 0x33F2EC et 0x33F5C4), et
// chaque etage resème trois aleas (Knuth soustractif, ran3) avec les graines de trois tables (D+0x28
// par 0x6DA014, D+0x3B0 et D+0x6BC par 0x6DA020).  On remplace ces six lectures par
// hash(graine de l'hote, n° du donjon, etage, table) : le meme hachage que pmd_gti.h.  Les mots
// d'origine sont verifies avant d'ecrire ; un jeu qui ne les a pas garde son comportement normal.
// Desactive par defaut : POKECOOP_SMD=1 l'active (POKECOOP_SMD_SEED=<hexa> : graine imposee, labo).
#pragma once

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/pmd_gti.h"

namespace PmdSmd {

constexpr u64 kTitle = 0x0004000000174400ULL;

// L'objet donjon D : [[0x967490]] (vtable 0x8A7B0C dans Open Pass ; les autres classes du meme
// parent : 0x8941CC, 0x899C18, 0x89C310).  +0x24 octet n° du donjon, +0x28 table des graines de carte
// (vtable 0x894270, +4 graine du donjon sur 24 bits, +8 les 128 graines d'etage = ran3(graine)),
// +0x344 etage courant, +0x230 / +0x5B8 / +0x8C4 les trois aleas de l'etage, +0x36C la grille,
// +0x370 le meneur (+0xC l'objet grille du heros, case en +0x1C), +0x388 l'objet etage.
constexpr u32 kDungeonGlobal = 0x00967490;
constexpr u32 kDungeonVtables[] = {0x008A7B0C, 0x008941CC, 0x00899C18, 0x0089C310};
constexpr u32 kSeedTableVtable = 0x00894270;
constexpr u32 kOffDungeonId = 0x24, kOffMapTable = 0x28, kOffFloor = 0x344, kOffMapRng = 0x230;

// La fin de .text (0x85608C) est suivie de zeros jusqu'a la page 0x857000 : le talon va en 0x856100.
constexpr u32 kCave = 0x00856100;
constexpr u32 kCaveSize = 0xF00;
struct Site {
    u32 at, original, entry;
};
constexpr int kSiteCount = 6;
constexpr Site kSites[kSiteCount] = {
    {0x00356DCC, 0xEB0E0C90, kCave + 0x14},    // bl 0x6DA014(D) -> alea D+0x230 (debut d'etage)
    {0x006828C8, 0xEB015DD4, kCave + 0x00},    // bl 0x6DA020(D+0x3B0, etage) -> alea D+0x5B8
    {0x006828E8, 0xEB015DCC, kCave + 0x08},    // bl 0x6DA020(D+0x6BC, etage) -> alea D+0x8C4
    {0x0033E82C, 0xEB0E6DF8, kCave + 0x14},    // bl 0x6DA014(D) : carte de type 2 (0x33E6A8)
    {0x0033F3EC, 0xEB0E6B08, kCave + 0x14},    // bl 0x6DA014(D) : carte aleatoire (0x33F2EC)
    {0x0033F80C, 0xEB0E6A00, kCave + 0x14}};   // bl 0x6DA014(D) : carte aleatoire (0x33F5C4)
// Entrees : +0x00 table D+0x3B0 (r0 = table, r1 = etage), +0x08 table D+0x6BC, +0x14 D seul (lit
// r1 = [D+0x344], r0 = D+0x28).  r3 = la place de la table dans D.  Graine nulle : la lecture
// d'origine (r0 = [table + 8 + 4 * etage]), sinon PmdGti::FloorSeed(graine, donjon, etage, place).
constexpr u32 kStubWords = 27;
constexpr u32 kStub[kStubWords] = {
    0xE3A03FEC, 0xEA000005,              // +0x00 mov r3,#0x3B0 ; b commun
    0xE3A03C06, 0xE28330BC, 0xEA000002,  // +0x08 mov r3,#0x600 ; add r3,r3,#0xBC ; b commun
    0xE5901344, 0xE2800028, 0xE3A03028,  // +0x14 ldr r1,[r0,#0x344] ; add r0,r0,#0x28 ; mov r3,#0x28
    0xE59F203C,                          // +0x20 commun : ldr r2,[graine]
    0xE3520000, 0x00800101, 0x05900008,  // cmp r2,#0 ; addeq r0,r0,r1,lsl#2 ; ldreq r0,[r0,#8]
    0x012FFF1E,                          // bxeq lr
    0xE040C003, 0xE5DCC024,              // sub ip,r0,r3 ; ldrb ip,[ip,#0x24]
    0xE022240C, 0xE0222801, 0xE0222A03,  // eor r2,r2,ip,lsl#8 ; eor r2,r2,r1,lsl#16 ; eor r2,r2,r3,lsl#20
    0xE59FC018, 0xE0000C92, 0xE02007A0,  // ldr ip,[M] ; mul r0,r2,ip ; eor r0,r0,r0,lsr#15
    0xE0020C90, 0xE02206A2, 0xE3C00102,  // mul r2,r0,ip ; eor r0,r2,r2,lsr#13 ; bic r0,r0,#0x80000000
    0xE12FFF1E,                          // bx lr
    0x00000000,                          // la graine partagee (kSeedWord)
    0x6C078965};                         // M
constexpr u32 kSeedWord = 25;

using PmdGti::Bl;
using PmdGti::FloorSeed;
using PmdGti::HeroPlace;
using PmdGti::NameHash;
using PmdGti::Readable;
using PmdGti::SharedFromNatural;

inline u32 DungeonObject(Memory::MemorySystem& m, const Kernel::Process& p) {
    if (!Readable(m, p, kDungeonGlobal, 4)) {
        return 0;
    }
    const u32 holder = m.Read32(kDungeonGlobal);
    if (!holder || !Readable(m, p, holder, 4)) {
        return 0;
    }
    const u32 d = m.Read32(holder);
    if (!d || !Readable(m, p, d, 0x900)) {
        return 0;
    }
    const u32 vt = m.Read32(d);
    bool known = false;
    for (u32 v : kDungeonVtables) {
        known = known || vt == v;
    }
    if (!known || m.Read32(d + kOffMapTable) != kSeedTableVtable) {
        return 0;
    }
    return d;
}

inline u32 NaturalSeed(Memory::MemorySystem& m, const Kernel::Process& p) {
    const u32 d = DungeonObject(m, p);
    return d ? m.Read32(d + kOffMapTable + 4) & 0xFFFFFFu : 0;
}

// La place du heros (VU au labo le 2026-11-20, Open Pass B2F) : la case entiere [[D+0x370]+0xC]+0x1C
// (x, y en s32) ; le corps est dessine a (x + 0.5, 0, y + 0.5), une case = 1.0 (os racine des c25).
// Pendant un pas, la place glissante : [[[D+0x370]+0x64]+0xBC] (vtable 0x8A6EB0), floats en +0x3C.
constexpr u32 kOffLeader = 0x370, kOffHeroGrid = 0xC, kOffHeroCell = 0x1C;
constexpr u32 kOffLeaderEntity = 0x64, kOffEntityRender = 0xBC, kOffRenderPos = 0x3C;
constexpr u32 kRenderVtable = 0x008A6EB0;
// Les unites de la grille se suivent (pas de 0x710 depuis celle du heros) ; l'equipe a la vtable
// 0x8A7084, les ennemis 0x8A80B4 (VU au labo le 2026-11-20).
constexpr u32 kUnitStride = 0x710, kTeamVtable = 0x008A7084;
// K.O. et experience partages (PmdGti::KoShare) : voir pmd_gti.h.
constexpr PmdGti::KoLayout kKoSmd = {kUnitStride, kTeamVtable, 0x008A80B4, 0x008A89B4, 0x1DC, 0x1D4, 0x18, 0x18C, 0, kOffHeroCell};

inline bool HeroPosition(Memory::MemorySystem& m, const Kernel::Process& p, HeroPlace& out) {
    const u32 d = DungeonObject(m, p);
    if (!d) {
        return false;
    }
    const u32 leader = m.Read32(d + kOffLeader);
    if (!leader || !Readable(m, p, leader, 0x68)) {
        return false;
    }
    const u32 grid = m.Read32(leader + kOffHeroGrid);
    if (!grid || !Readable(m, p, grid + kOffHeroCell, 8)) {
        return false;
    }
    out.cellX = s32(m.Read32(grid + kOffHeroCell));
    out.cellY = s32(m.Read32(grid + kOffHeroCell + 4));
    if (out.cellX < 0 || out.cellX > 200 || out.cellY < 0 || out.cellY > 200) {
        return false;
    }
    out.x = float(out.cellX) + 0.5f;
    out.y = 0.0f;
    out.z = float(out.cellY) + 0.5f;
    out.sliding = false;
    const u32 entity = m.Read32(leader + kOffLeaderEntity);
    if (entity && Readable(m, p, entity + kOffEntityRender, 4)) {
        const u32 r = m.Read32(entity + kOffEntityRender);
        if (r && Readable(m, p, r, kOffRenderPos + 12) && m.Read32(r) == kRenderVtable) {
            float f[3];
            for (int i = 0; i < 3; i++) {
                const u32 v = m.Read32(r + kOffRenderPos + 4 * i);
                memcpy(&f[i], &v, 4);
            }
            if (std::fabs(f[0] - out.x) <= 1.01f && std::fabs(f[2] - out.z) <= 1.01f && std::fabs(f[1]) < 0.05f) {
                out.x = f[0];
                out.z = f[2];
                out.sliding = true;
            }
        }
    }
    out.zone = 0x53000000u | (u32(m.Read8(d + kOffDungeonId)) << 16) | (m.Read32(d + kOffFloor) & 0xFFFF);
    out.unit0 = grid;
    out.partner = false;
    for (u32 i = 1; i < 4; i++) {
        const u32 unit = grid + kUnitStride * i;
        if (!Readable(m, p, unit, 0x24) || m.Read32(unit) != kTeamVtable) {
            continue;
        }
        const s32 cx = s32(m.Read32(unit + kOffHeroCell)), cy = s32(m.Read32(unit + kOffHeroCell + 4));
        if (cx >= 0 && cx <= 200 && cy >= 0 && cy <= 200) {
            out.partner = true;
            out.partnerX = float(cx) + 0.5f;
            out.partnerZ = float(cy) + 0.5f;
            break;
        }
    }
    return true;
}

// Hors donjon (le "sol" : Bourg-Calme, les maisons ; VU au labo le 2026-12-01, maison de Nuzleaf et
// village) : le gestionnaire G = [0x967578] (vtable 0x89D168) ; [G+0x9C] = le personnage que le joueur
// dirige (P, P-4 un objet de vtable 0x8AA064 quand c'est un personnage ; pendant une scene, un autre
// objet) : x en P+0x18, z en P+0x1C, la hauteur du sol en P+0x20 (2.07 sur la place, 0 dans la maison),
// la racine des os c25 du corps dessine a 0.03 pres.  [G+0x20] n'est pas toujours le heros (au village,
// un autre personnage).  Le nom de la carte en UTF-16 en G+0xA8 ("TW00_HOME01" la maison, "TW00_ALL"
// le village) fait la zone.  [0x967490] (le donjon) vaut 0 au sol.
constexpr u32 kGroundGlobal = 0x00967578, kGroundVtable = 0x0089D168;
constexpr u32 kOffGroundCompanion = 0x98;
constexpr u32 kOffGroundPlayer = 0x9C, kOffGroundName = 0xA8;
constexpr u32 kGroundActorStride = 0xB00;
constexpr u32 kActorVtable = 0x008AA064, kOffPlayerX = 0x18, kOffPlayerZ = 0x1C, kOffPlayerY = 0x20;

inline bool GroundPosition(Memory::MemorySystem& m, const Kernel::Process& p, HeroPlace& out) {
    if (DungeonObject(m, p) || !Readable(m, p, kGroundGlobal, 4)) {
        return false;
    }
    const u32 g = m.Read32(kGroundGlobal);
    if (!g || !Readable(m, p, g, kOffGroundName + 48) || m.Read32(g) != kGroundVtable) {
        return false;
    }
    // Le personnage dirige (VU au labo le 2026-12-03).  Chapitre 2 (village, maison) : [G+0x9C].  Ensuite
    // [G+0x9C] n'est plus un acteur ; [G+0x98] est le COMPAGNON (acteur de vtable 0x8AA064 : le partenaire
    // qui suit au village, TW00_ALL ; a la guilde TW00_SCHOOL02 le voisin du heros) et le heros est
    // l'acteur du tableau (blocs de 0xB00 octets) le plus proche de lui.
    auto actorAt = [&](u32 c) {
        return c >= 4 && Readable(m, p, c - 4, kOffPlayerY + 8) && m.Read32(c - 4) == kActorVtable;
    };
    auto place = [&](u32 c, float& x, float& z) {
        const u32 vx = m.Read32(c + kOffPlayerX), vz = m.Read32(c + kOffPlayerZ);
        memcpy(&x, &vx, 4);
        memcpy(&z, &vz, 4);
        return std::isfinite(x) && std::isfinite(z) && std::fabs(x) < 2000.0f && std::fabs(z) < 2000.0f;
    };
    u32 player = 0;
    const u32 comp = m.Read32(g + kOffGroundCompanion);
    const bool haveComp = actorAt(comp);
    if (actorAt(m.Read32(g + kOffGroundPlayer))) {
        player = m.Read32(g + kOffGroundPlayer);
    } else if (haveComp) {
        float cx, cz, best = 6.0f;
        if (place(comp, cx, cz)) {
            for (int k = -14; k <= 14; k++) {
                const u32 c = comp + kGroundActorStride * u32(k);
                float x, z;
                if (k != 0 && actorAt(c) && place(c, x, z) && std::fabs(x - cx) + std::fabs(z - cz) < best) {
                    best = std::fabs(x - cx) + std::fabs(z - cz);
                    player = c;
                }
            }
        }
    }
    if (!player) {
        return false;   // pas de personnage dirige (une scene)
    }
    float f[3];
    const u32 offs[3] = {kOffPlayerX, kOffPlayerY, kOffPlayerZ};
    for (int i = 0; i < 3; i++) {
        const u32 v = m.Read32(player + offs[i]);
        memcpy(&f[i], &v, 4);
        if (!std::isfinite(f[i]) || std::fabs(f[i]) > 2000.0f) {
            return false;
        }
    }
    const u32 name = NameHash(m, g + kOffGroundName);
    if (!name) {
        return false;
    }
    out.x = f[0];
    out.y = f[1];
    out.z = f[2];
    out.cellX = out.cellY = -1;
    out.sliding = true;
    out.zone = 0x54000000u | name;   // 'T'
    // Le partenaire qui suit : les personnages de la carte sont des blocs de 0xB00 octets (vtable
    // 0x8AA064, VU au village le 2026-12-02 : le heros est le bloc 1, les autres a +/- k * 0xB00),
    // place x en +0x1C, z en +0x20 du bloc.  Meme choix que Portes (PmdGti::GroundMate).
    float mx, mz;
    if (haveComp && comp != player && place(comp, mx, mz)) {
        out.partner = true;   // le compagnon du chapitre 3 et suivants : [G+0x98]
        out.partnerX = mx;
        out.partnerZ = mz;
        return true;
    }
    static PmdGti::GroundMate mates;
    mates.Track(m, p, name, f[0], f[2], player - 4, kGroundActorStride, -2, 14, kActorVtable, kOffPlayerX + 4,
                kOffPlayerZ + 4, out, false);
    return true;
}

// Pose, met a jour ou retire le talon (meme conduite que PmdGti::SeedPatch).
class SeedPatch {
public:
    void Apply(Core::System& system, u32 seed, bool want) {
        auto process = system.Kernel().GetCurrentProcess();
        if (!process) {
            state_ = 0;
            return;
        }
        auto& m = system.Memory();
        if (!Readable(m, *process, kCave, kStubWords * 4)) {
            state_ = 0;
            return;
        }
        int orig = 0, ours = 0;
        for (const Site& s : kSites) {
            if (!Readable(m, *process, s.at, 4)) {
                state_ = 0;
                return;
            }
            const u32 w = m.Read32(s.at);
            orig += w == s.original;
            ours += w == Bl(s.at, s.entry);
        }
        if (orig + ours != kSiteCount) {
            state_ = 3;   // pas les mots attendus : on ne touche a rien
            return;
        }
        if (want && seed) {
            bool caveOk = true;
            for (u32 i = 0; i < kStubWords; i++) {
                const u32 w = m.Read32(kCave + 4 * i);
                if (w != 0 && w != kStub[i] && i != kSeedWord) {
                    caveOk = false;
                }
            }
            if (!caveOk) {
                state_ = 3;
                return;
            }
            if (m.Read32(kCave) != kStub[0] || m.Read32(kCave + 4 * kSeedWord) != seed) {
                u32 code[kStubWords];
                for (u32 i = 0; i < kStubWords; i++) {
                    code[i] = kStub[i];
                }
                code[kSeedWord] = seed;
                m.WriteBlock(*process, kCave, code, sizeof(code));
                system.InvalidateCacheRange(kCave, sizeof(code));
            }
            if (ours != kSiteCount) {
                for (const Site& s : kSites) {
                    m.Write32(s.at, Bl(s.at, s.entry));
                    system.InvalidateCacheRange(s.at, 4);
                }
            }
            seed_ = seed;
            state_ = 2;
        } else {
            if (ours) {
                for (const Site& s : kSites) {
                    m.Write32(s.at, s.original);
                    system.InvalidateCacheRange(s.at, 4);
                }
            }
            seed_ = 0;
            state_ = 1;
        }
    }
    // 0 pas de jeu, 1 d'origine, 2 talon pose, 3 mots inconnus (rien touche).
    int State() const {
        return state_;
    }
    u32 Seed() const {
        return seed_;
    }

private:
    int state_ = 0;
    u32 seed_ = 0;
};

inline std::string Describe(Core::System& system, const SeedPatch& patch, u32 shared, bool link, bool host) {
    char line[300];
    u32 d = 0, natural = 0, dungeon = 0, floor = 0, got = 0;
    HeroPlace place;
    bool known = false;
    if (auto process = system.Kernel().GetCurrentProcess()) {
        auto& m = system.Memory();
        d = DungeonObject(m, *process);
        if (d) {
            natural = m.Read32(d + kOffMapTable + 4) & 0xFFFFFFu;
            dungeon = m.Read8(d + kOffDungeonId);
            floor = m.Read32(d + kOffFloor);
            got = m.Read32(d + kOffMapRng + 0x18);   // la graine que l'alea a recue (ran3 : +0x18)
            known = PmdSmd::HeroPosition(m, *process, place);
        }
    }
    snprintf(line, sizeof(line),
             "smd role=%s link=%d D=%08X naturelle=%06X partagee=%08X patch=%d donjon=%u etage=%u graine_alea=%08X "
             "attendue=%08X case=%d,%d place=%.2f,%.2f glisse=%d",
             host ? "hote" : "invite", link ? 1 : 0, d, natural, shared, patch.State(), dungeon, floor, got,
             shared ? FloorSeed(shared, dungeon, floor, kOffMapTable) : 0, known ? place.cellX : -1,
             known ? place.cellY : -1, place.x, place.z, place.sliding ? 1 : 0);
    return line;
}

} // namespace PmdSmd
