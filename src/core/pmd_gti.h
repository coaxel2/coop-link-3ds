// Pokemon Donjon Mystere : Les Portes de l'Infini (3DS, Europe, titre 00040000000BA900).
// Mesure au labo le 2026-11-20 (docs/pmd/portes.md, ~/pokemon-labo/portes/RESULTATS.md).
//
// Meme plan d'etage pour tous les joueurs d'un salon : la carte aleatoire d'un etage vient de la
// graine de l'etage (table D+0x28, lue par 0x524D1C dans le constructeur 0x2281D8), et chaque etage
// resème trois aleas (Knuth soustractif, ran3) avec les graines de trois tables (lecture 0x524D28) ;
// on remplace ces quatre lectures par hash(graine de l'hote, n° du donjon, etage, table), comme la
// routine GenerateDungeonRngSeed des Donjon Mystere DS.  Les mots d'origine sont verifies avant
// d'ecrire ; un jeu qui ne les a pas garde son comportement normal.  Desactive par defaut :
// POKECOOP_GTI=1 l'active (POKECOOP_GTI_SEED=<hexa> : graine imposee, pour le labo).
#pragma once

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "common/common_types.h"
#include "core/core.h"
#include "core/hle/kernel/process.h"
#include "core/memory.h"
#include "video_core/pica/shader_setup.h"

namespace PmdGti {

constexpr u64 kTitle = 0x00040000000BA900ULL;
constexpr int kFirstBone = 25;       // os en espace monde, 3 lignes chacun (translation en w)
constexpr int kCameraRow = 90;       // c90-c92
constexpr int kPositionRow = 82;     // position du modele (x, y, z, 1)
constexpr float kUnit = 0.01f;       // une case = 1.0 monde (100 pour USUM)

// Le rendu est celui du chemin "worldBones" (6e generation) : meme signature de c94.
inline bool IsGtiFieldShader(const Pica::Uniforms& u) {
    return std::fabs(u.f[94].x.ToFloat32() - 0.125f) < 0.001f && std::fabs(u.f[94].z.ToFloat32() - 0.5f) < 0.001f &&
           std::fabs(u.f[89].z.ToFloat32() + 1.0f) < 0.001f;
}

// L'objet donjon D : [[0x8F063C]] (vtable 0x8257D0 ou 0x82B8D8).  +0x24 octet n° du donjon,
// +0x28 table des graines de carte (vtable 0x823644, +4 graine du donjon sur 24 bits, +8 les 128
// graines d'etage), +0x33C etage courant, +0x230 / +0x5A0 / +0x8A4 les trois aleas de l'etage.
constexpr u32 kDungeonGlobal = 0x008F063C;
constexpr u32 kDungeonVtableA = 0x008257D0, kDungeonVtableB = 0x0082B8D8;
constexpr u32 kSeedTableVtable = 0x00823644;
constexpr u32 kOffDungeonId = 0x24, kOffMapTable = 0x28, kOffFloor = 0x33C, kOffMapRng = 0x230;

// La fin de .text (0x7F4EE8, 0x118 octets a zero jusqu'a la page suivante) recoit le talon.
constexpr u32 kCave = 0x007F4EE8;
constexpr u32 kCaveSize = 0x118;
// Les trois appels "bl 0x524D28" (table, etage) -> graine, et l'entree du talon de chacun.
struct Site {
    u32 at, original, entry;
};
constexpr int kSiteCount = 4;
constexpr Site kSites[kSiteCount] = {
    {0x00241BDC, 0xEB0B8C51, kCave + 0x00},    // table D+0x28 -> alea D+0x230 (debut d'etage)
    {0x004BD2A8, 0xEB019E9E, kCave + 0x08},    // table D+0x398 -> alea D+0x5A0
    {0x004BD2C4, 0xEB019E97, kCave + 0x10},    // table D+0x69C -> alea D+0x8A4
    {0x00228320, 0xEB0BF27D, kCave + 0x64}};   // bl 0x524D1C(D) : la graine de la carte aleatoire
// r0 = la table, r1 = l'etage ; r3 = la place de la table dans D (0x28, 0x398, 0x69C) ; la 4e
// entree (+0x64) recoit D seul et lit l'etage elle-meme (r1 = [D+0x33C], r0 = D+0x28).
// Graine nulle : la lecture d'origine (r0 = [table + 8 + 4 * etage]).  Sinon :
//   x = graine ^ (donjon << 8) ^ (etage << 16) ^ (place << 20) ; x *= M ; x ^= x >> 15 ; x *= M ;
//   x ^= x >> 13 ; resultat x & 0x7FFFFFFF  (M = 0x6C078965), voir FloorSeed.
constexpr u32 kStubWords = 29;
constexpr u32 kStub[kStubWords] = {
    0xE3A03028, 0xEA000003,              // mov r3,#0x28 ; b commun
    0xE3A03FE6, 0xEA000001,              // mov r3,#0x398 ; b commun
    0xE3A03E69, 0xE283300C,              // mov r3,#0x690 ; add r3,r3,#0xC
    0xE59F203C,                          // commun : ldr r2,[graine]
    0xE3520000, 0x00800101, 0x05900008,  // cmp r2,#0 ; addeq r0,r0,r1,lsl#2 ; ldreq r0,[r0,#8]
    0x012FFF1E,                          // bxeq lr
    0xE040C003, 0xE5DCC024,              // sub ip,r0,r3 ; ldrb ip,[ip,#0x24]
    0xE022240C, 0xE0222801, 0xE0222A03,  // eor r2,r2,ip,lsl#8 ; eor r2,r2,r1,lsl#16 ; eor r2,r2,r3,lsl#20
    0xE59FC018, 0xE0000C92, 0xE02007A0,  // ldr ip,[M] ; mul r0,r2,ip ; eor r0,r0,r0,lsr#15
    0xE0020C90, 0xE02206A2, 0xE3C00102,  // mul r2,r0,ip ; eor r0,r2,r2,lsr#13 ; bic r0,r0,#0x80000000
    0xE12FFF1E,                          // bx lr
    0x00000000,                          // la graine partagee (kSeedWord)
    0x6C078965,                          // M
    0xE590133C, 0xE2800028,              // +0x64 : ldr r1,[r0,#0x33C] ; add r0,r0,#0x28
    0xE3A03028, 0xEAFFFFE8};             // mov r3,#0x28 ; b commun
constexpr u32 kSeedWord = 23;

inline u32 Bl(u32 at, u32 target) {
    return 0xEB000000u | (((target - (at + 8)) >> 2) & 0x00FFFFFFu);
}

// Ce que rend le talon (le labo s'en sert pour verifier).
inline u32 FloorSeed(u32 shared, u32 dungeon, u32 floor, u32 table) {
    u32 x = shared ^ (dungeon << 8) ^ (floor << 16) ^ (table << 20);
    x *= 0x6C078965u;
    x ^= x >> 15;
    x *= 0x6C078965u;
    x ^= x >> 13;
    return x & 0x7FFFFFFFu;
}

inline bool Readable(Memory::MemorySystem& m, const Kernel::Process& p, u32 a, u32 n) {
    return m.IsValidVirtualAddress(p, a) && m.IsValidVirtualAddress(p, a + n - 1);
}

// L'objet donjon, 0 s'il n'est pas la.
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
    if ((vt != kDungeonVtableA && vt != kDungeonVtableB) || m.Read32(d + kOffMapTable) != kSeedTableVtable) {
        return 0;
    }
    return d;
}

// La graine de carte naturelle de ce joueur (24 bits, elle avance a chaque entree dans un donjon
// depuis le village : UpdateDungeonSeed), 0 si inconnue.
inline u32 NaturalSeed(Memory::MemorySystem& m, const Kernel::Process& p) {
    const u32 d = DungeonObject(m, p);
    return d ? m.Read32(d + kOffMapTable + 4) & 0xFFFFFFu : 0;
}

// Melange d'une valeur en graine partagee jamais nulle.  L'hote annonce une graine tiree une fois par
// session (GtiFrame, usum_coop.cpp) : sa graine naturelle changeait a chaque entree dans un donjon et un
// invite entre avant lui n'avait pas le meme etage.
inline u32 SharedFromNatural(u32 natural) {
    return natural ? ((natural * 0x9E3779B1u) | 1u) : 0;
}

// La place du heros dans le donjon (VU au labo le 2026-11-20, Ragged Mountain 2F) : la case entiere
// [[D+0x368]+0xC]+0x18 (x, y en s32) ; le modele est dessine a (x + 0.5, 0, y + 0.5) dans le monde
// (c82 et l'os racine des c25), une case = 1.0.  Pendant un pas, la place glissante est dans
// l'entite de rendu du heros : [[D+0x1C]+0x2C0] -> en-tete de liste, +0x14 -> noeud, +0x20 ->
// entite (vtable 0x824694, +0x10 = l'objet grille du heros), floats x, y, z en +0x1A8.  Sur une carte
// fixe en relief (Ragged Mountain 3F) ni l'une ni l'autre ne donne la place dessinee : le mod ne
// montre l'ami que si le dessin du heros tombe sur cette place (IsHeroDraw, gtiSeen).
constexpr u32 kOffHeroHolder = 0x368, kOffHeroCell = 0x18, kOffPlayer = 0x1C;
constexpr u32 kEntityVtable = 0x00824694;

struct HeroPlace {
    float x = 0, y = 0, z = 0;
    u32 zone = 0;          // 'G' << 24 | donjon << 16 | etage
    s32 cellX = 0, cellY = 0;
    bool sliding = false;  // la place vient de l'entite de rendu
};

inline bool HeroPosition(Memory::MemorySystem& m, const Kernel::Process& p, HeroPlace& out) {
    const u32 d = DungeonObject(m, p);
    if (!d) {
        return false;
    }
    const u32 holder = m.Read32(d + kOffHeroHolder);
    if (!holder || !Readable(m, p, holder + 0xC, 4)) {
        return false;
    }
    const u32 grid = m.Read32(holder + 0xC);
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
    const u32 player = m.Read32(d + kOffPlayer);
    if (player && Readable(m, p, player + 0x2C0, 4)) {
        const u32 head = m.Read32(player + 0x2C0);
        if (head && Readable(m, p, head + 0x14, 4)) {
            const u32 node = m.Read32(head + 0x14);
            const u32 e = node + 0x20;
            if (node && Readable(m, p, e, 0x1B4) && m.Read32(e) == kEntityVtable && m.Read32(e + 0x10) == grid) {
                float f[3];
                for (int i = 0; i < 3; i++) {
                    const u32 v = m.Read32(e + 0x1A8 + 4 * i);
                    memcpy(&f[i], &v, 4);
                }
                // Seulement si elle est a moins d'une case de la case entiere (un pas en cours).
                if (std::fabs(f[0] - out.x) <= 1.01f && std::fabs(f[2] - out.z) <= 1.01f && std::fabs(f[1]) < 0.01f) {
                    out.x = f[0];
                    out.z = f[2];
                    out.sliding = true;
                }
            }
        }
    }
    out.zone = 0x47000000u | (u32(m.Read8(d + kOffDungeonId)) << 16) | (m.Read32(d + kOffFloor) & 0xFFFF);
    return true;
}

// Pose, met a jour ou retire le talon.  want : dans un salon (ou graine du labo) avec une graine.
class SeedPatch {
public:
    void Apply(Core::System& system, u32 seed, bool want) {
        auto process = system.Kernel().GetCurrentProcess();
        if (!process) {
            state_ = 0;
            return;
        }
        auto& m = system.Memory();
        if (!Readable(m, *process, kCave, kCaveSize)) {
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
            bool caveOk = true;   // la cave est vide, ou c'est deja notre talon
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

// Une ligne pour le labo : graines, etage, ce que l'alea de la carte a recu et ce qui etait attendu.
inline std::string Describe(Core::System& system, const SeedPatch& patch, u32 shared, bool link, bool host) {
    char line[256];
    u32 d = 0, natural = 0, dungeon = 0, floor = 0, got = 0;
    if (auto process = system.Kernel().GetCurrentProcess()) {
        auto& m = system.Memory();
        d = DungeonObject(m, *process);
        if (d) {
            natural = m.Read32(d + kOffMapTable + 4) & 0xFFFFFFu;
            dungeon = m.Read8(d + kOffDungeonId);
            floor = m.Read32(d + kOffFloor);
            got = m.Read32(d + kOffMapRng + 0x10);
        }
    }
    snprintf(line, sizeof(line),
             "gti role=%s link=%d D=%08X naturelle=%06X partagee=%08X patch=%d donjon=%u etage=%u graine_alea=%08X attendue=%08X",
             host ? "hote" : "invite", link ? 1 : 0, d, natural, shared, patch.State(), dungeon, floor, got,
             shared ? FloorSeed(shared, dungeon, floor, kOffMapTable) : 0);
    return line;
}

} // namespace PmdGti
