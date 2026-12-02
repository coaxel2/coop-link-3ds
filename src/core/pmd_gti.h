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

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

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
    bool partner = false;  // le partenaire (dans un donjon) : le centre de sa case
    float partnerX = 0, partnerZ = 0;
    u32 unit0 = 0;         // dans un donjon : l'unite du heros (le tableau des unites commence la)
};

// Le partenaire dans un donjon : les unites de la grille se suivent (pas de 0x514 depuis celle du
// heros, VU au labo le 2026-11-20) ; l'equipe a la vtable 0x82B0E8, les ennemis 0x82BCD8.
constexpr u32 kUnitStride = 0x514, kTeamVtable = 0x0082B0E8;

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
    out.unit0 = grid;
    out.partner = false;
    for (u32 i = 1; i < 4; i++) {
        const u32 unit = grid + kUnitStride * i;
        if (!Readable(m, p, unit, 0x20) || m.Read32(unit) != kTeamVtable) {
            continue;
        }
        const s32 cx = s32(m.Read32(unit + 0x18)), cy = s32(m.Read32(unit + 0x1C));
        if (cx >= 0 && cx <= 200 && cy >= 0 && cy <= 200) {
            out.partner = true;
            out.partnerX = float(cx) + 0.5f;
            out.partnerZ = float(cy) + 0.5f;
            break;
        }
    }
    return true;
}

// Le nom d'une carte (UTF-16, au plus 24 caracteres) en 24 bits, 0 s'il n'y en a pas.
inline u32 NameHash(Memory::MemorySystem& m, u32 at) {
    u32 h = 2166136261u;
    int n = 0;
    for (; n < 24; n++) {
        const u16 c = m.Read16(at + 2 * n);
        if (!c) {
            break;
        }
        if (c < 0x20 || c > 0x7E) {
            return 0;
        }
        h = (h ^ c) * 16777619u;
    }
    return n ? (h ^ (h >> 24)) & 0xFFFFFFu : 0;
}

// Hors donjon (Bourg-Commerce, ses maisons, la route ; VU au labo le 2026-12-01 sur dix cartes) : le
// gestionnaire [0x8F06EC] (vtable 0x8274B0), +0x20 -> l'objet du heros, sa place x, y, z en floats a
// +0xA8 (la racine des os c25 du corps dessine a 0.05 pres).  La carte : [0x9F0E30] (vtable 0x82A2B0),
// son nom en UTF-16 en +0x14 ("TW_011_SYUKUBA_OUT" le bourg, "TW_010_YADO_IN" l'auberge,
// "AR_010_KAIDOU" la route).  [[0x8F063C]] (le donjon) est nul hors donjon.
constexpr u32 kGroundGlobal = 0x008F06EC, kGroundVtable = 0x008274B0, kOffGroundHero = 0x20, kOffGroundPos = 0xA8;
constexpr u32 kGroundActorSize = 0xA94;   // la taille du bloc, ecrite en +4 de celui du heros
constexpr int kGroundActors = 16;
constexpr u32 kMapGlobal = 0x009F0E30, kMapVtable = 0x0082A2B0, kOffMapName = 0x14;

// Le partenaire qui suit le heros au sol (Portes VU au bourg le 2026-12-01 ; Mega meme methode).  Les
// personnages de la carte sont des blocs de `stride` octets, le heros en `hero`, les autres a
// hero + stride * k (k de lo a hi, 0 exclu) ; position (x, z) en floats aux decalages offX, offZ ;
// `vtable` non nul : seuls les blocs de cette classe comptent.  Le partenaire n'a pas de place fixe :
// on retient le bloc qui bouge tout pres du heros (moins de 2.5), sinon, tant que rien n'a bouge, le
// plus proche a moins de 1.6 (l'arrivee sur la carte ; allowStill faux : jamais, Mega, pour ne pas prendre un
// villageois immobile pour un partenaire), et on le garde tant qu'il reste a moins de 3.
class GroundMate {
public:
    void Track(Memory::MemorySystem& m, const Kernel::Process& p, u32 name, float hx, float hz, u32 hero, u32 stride,
               int lo, int hi, u32 vtable, u32 offX, u32 offZ, HeroPlace& out, bool allowStill = true) {
        tick_++;
        if (name != mapSeen_) {
            mapSeen_ = name;
            mate_ = kNone;
            for (int i = 0; i < kMax; i++) {
                movedAt_[i] = 0;
                lastX_[i] = lastZ_[i] = 0.0f;
            }
        }
        int best = kNone, stillK = kNone;
        float bestD = 2.5f, still = 1.6f;
        for (int k = lo; k <= hi && k - lo < kMax; k++) {
            if (k == 0) {
                continue;
            }
            const int i = k - lo;
            const u32 b = hero + stride * u32(k);   // k negatif : l'arithmetique modulo 2^32 suffit
            if (!Readable(m, p, b, std::max(offX, offZ) + 4)) {
                if (k > 0) {
                    break;
                }
                lastX_[i] = lastZ_[i] = 0.0f;
                continue;
            }
            if (vtable && m.Read32(b) != vtable) {
                lastX_[i] = lastZ_[i] = 0.0f;
                continue;
            }
            float q[2];
            const u32 w[2] = {m.Read32(b + offX), m.Read32(b + offZ)};
            memcpy(q, w, 8);
            if (!std::isfinite(q[0]) || !std::isfinite(q[1])) {
                continue;
            }
            if ((lastX_[i] != 0.0f || lastZ_[i] != 0.0f) && std::fabs(q[0] - lastX_[i]) + std::fabs(q[1] - lastZ_[i]) > 0.01f) {
                movedAt_[i] = tick_;
            }
            lastX_[i] = q[0];
            lastZ_[i] = q[1];
            const float d = std::fabs(q[0] - hx) + std::fabs(q[1] - hz);
            if (k == mate_ && d < 3.0f) {
                best = k;
                bestD = -1.0f;   // deja retenu : il reste
            } else if (bestD >= 0.0f && d < bestD && movedAt_[i] && tick_ - movedAt_[i] < 60) {
                best = k;
                bestD = d;
            } else if (allowStill && bestD >= 0.0f && d < 1.6f && d < still) {
                stillK = k;   // personne n'a encore bouge : le plus proche, colle au heros
                still = d;
            }
        }
        if (best == kNone && stillK != kNone) {
            best = stillK;
        }
        mate_ = best;
        out.partner = mate_ != kNone;
        if (out.partner) {
            out.partnerX = lastX_[mate_ - lo];
            out.partnerZ = lastZ_[mate_ - lo];
        }
    }

private:
    static constexpr int kMax = 24, kNone = -1000;
    u32 tick_ = 0, mapSeen_ = 0;
    float lastX_[kMax] = {}, lastZ_[kMax] = {};
    u32 movedAt_[kMax] = {};
    int mate_ = kNone;
};

inline bool GroundPosition(Memory::MemorySystem& m, const Kernel::Process& p, HeroPlace& out) {
    if (DungeonObject(m, p) || !Readable(m, p, kGroundGlobal, 4) || !Readable(m, p, kMapGlobal, 4)) {
        return false;
    }
    const u32 g = m.Read32(kGroundGlobal), map = m.Read32(kMapGlobal);
    if (!g || !map || !Readable(m, p, g, kOffGroundHero + 4) || !Readable(m, p, map, kOffMapName + 48) ||
        m.Read32(g) != kGroundVtable || m.Read32(map) != kMapVtable) {
        return false;
    }
    const u32 hero = m.Read32(g + kOffGroundHero);
    if (!hero || !Readable(m, p, hero + kOffGroundPos, 12)) {
        return false;
    }
    float f[3];
    for (int i = 0; i < 3; i++) {
        const u32 v = m.Read32(hero + kOffGroundPos + 4 * i);
        memcpy(&f[i], &v, 4);
        if (!std::isfinite(f[i]) || std::fabs(f[i]) > 2000.0f) {
            return false;
        }
    }
    const u32 name = NameHash(m, map + kOffMapName);
    if (!name || (f[0] == 0.0f && f[2] == 0.0f)) {
        return false;   // pas de carte, ou un ecran sans heros (fondu)
    }
    out.x = f[0];
    out.y = f[1];
    out.z = f[2];
    out.cellX = out.cellY = -1;
    out.sliding = true;
    out.zone = 0x54000000u | name;   // 'T'
    // Le partenaire qui suit (VU au bourg) : voir GroundMate.
    static GroundMate mates;
    mates.Track(m, p, name, f[0], f[2], hero, kGroundActorSize, 1, kGroundActors - 1, 0, kOffGroundPos,
                kOffGroundPos + 8, out);
    return true;
}

// K.O. et experience partages (VU au labo le 2026-12-01).  Les unites de la grille se suivent depuis
// celle du heros ; avec la meme graine, les ennemis du debut de l'etage sont les memes, aux memes places
// du tableau, chez tous les joueurs.  Un vrai K.O. (Portes : Tepig met un Panpour K.O.) : PV (+0x1B0)
// a 0, moitie basse du mot +4 (l'espece) a 0, +0x164 a 1 ; l'equipe gagne l'experience (fiche de chaque
// membre [unite+0x1A8], experience en +0x18 : 327 -> 441 et 322 -> 436, +114 chacun).  Les memes
// ecritures faites de l'exterieur sur un ennemi vivant : il disparait et n'agit plus, le jeu continue.
// Mega : memes champs 0x2C plus loin (PV +0x1DC, fiche +0x1D4, experience +0x18), le drapeau en
// +0x18C, le mot +4 entier a 0, et la classe de l'unite change (0x8A80B4 -> 0x8A89B4).
struct KoLayout {
    u32 stride, teamVtable, enemyVtable, deadVtable, hp, record, exp, flag, speciesMask, cell;
};
constexpr KoLayout kKoGti = {kUnitStride, kTeamVtable, 0x0082BCD8, 0, 0x1B0, 0x1A8, 0x18, 0x164, 0xFFFF0000, 0x18};

// La cle d'un ennemi ne depend pas de sa place dans le tableau : ceux du debut de l'etage gardent leur
// place (meme graine, meme etage : memes ennemis, memes places, chez tous) ; ceux apparus en cours
// d'etage recoivent un numero d'apparition (1, 2, 3...), le n-ieme apparu ici est le n-ieme apparu chez
// l'autre.  En dernier recours : la meme espece, la plus proche de la case du K.O.
class KoShare {
public:
    struct Event {
        u32 zone = 0;
        u32 exp = 0;     // ce que le K.O. a rapporte au heros de ce joueur
        u8 slot = 0;
        u8 cellX = 0, cellY = 0;
        u8 pad = 0;
        u16 species = 0;
        u16 spawn = 0;   // 0 : la place du tableau fait foi ; sinon le numero d'apparition sur l'etage
    };
    static constexpr int kSlots = 24;
    static constexpr u32 kStartFrames = 120;   // un ennemi vu dans ces images est du debut de l'etage

    // Chaque image dans un donjon : les ennemis tombes ici (pas ceux qu'un autre a mis K.O.) partent
    // dans `out` une fois l'experience comptee (ou apres trois secondes sans experience).
    void Scan(Memory::MemorySystem& m, const Kernel::Process& p, u32 unit0, u32 zone, const KoLayout& L, u32 frame,
              std::vector<Event>& out) {
        if (!Readable(m, p, unit0, L.stride * kSlots)) {
            return;
        }
        const u32 exp = HeroExp(m, p, unit0, L);
        if (zone != zone_) {
            zone_ = zone;
            zoneFrame_ = frame;
            spawns_ = 0;
            for (int i = 0; i < kSlots; i++) {
                species_[i] = 0;
                remote_[i] = false;
                spawn_[i] = 0;
            }
            mine_.clear();
            pending_.clear();
            lastExp_ = exp;
        }
        for (int i = 1; i < kSlots; i++) {
            const u32 u = unit0 + L.stride * i;
            const u32 vt = m.Read32(u), w4 = m.Read32(u + 4);
            const u16 sp = u16(L.speciesMask ? w4 >> 16 : w4 & 0xFFFF);
            const bool alive = vt == L.enemyVtable && (w4 & 0xFFFF) && m.Read32(u + L.hp) != 0;
            if (alive && species_[i] && sp != species_[i]) {
                species_[i] = 0;   // la place a change d'ennemi sans qu'on le voie tomber
            }
            if (alive) {
                if (!species_[i]) {
                    spawn_[i] = frame - zoneFrame_ < kStartFrames ? 0 : u16(++spawns_);
                }
                species_[i] = sp;
                remote_[i] = false;
                const s32 cx = s32(m.Read32(u + L.cell)), cy = s32(m.Read32(u + L.cell + 4));
                if (cx >= 0 && cx < 256 && cy >= 0 && cy < 256) {
                    cellX_[i] = u8(cx);
                    cellY_[i] = u8(cy);
                }
            } else if (species_[i]) {
                if (!remote_[i] && (vt == L.enemyVtable || (L.deadVtable && vt == L.deadVtable))) {
                    Event e;
                    e.zone = zone;
                    e.slot = u8(i);
                    e.species = species_[i];
                    e.spawn = spawn_[i];
                    e.cellX = cellX_[i];
                    e.cellY = cellY_[i];
                    mine_.push_back(Key(e.slot, e.spawn));   // tombe ici : son experience est deja comptee
                    pending_.push_back({e, frame});
                }
                species_[i] = 0;
                remote_[i] = false;
            }
        }
        const u32 gained = exp > lastExp_ && exp - lastExp_ < 100000 ? exp - lastExp_ : 0;
        lastExp_ = exp;
        for (size_t k = 0; k < pending_.size();) {
            if (gained && !pending_[k].first.exp) {
                pending_[k].first.exp = gained;
            }
            if (pending_[k].first.exp || frame - pending_[k].second > 180) {
                out.push_back(pending_[k].first);
                pending_.erase(pending_.begin() + k);
            } else {
                k++;
            }
        }
    }

    // Un K.O. venu d'un autre joueur : le meme ennemi tombe ici aussi (meme etage, voir la cle plus haut,
    // encore debout) ; l'experience va a l'equipe des qu'on est dans le meme donjon.
    void Apply(Memory::MemorySystem& m, const Kernel::Process& p, u32 unit0, u32 zone, const KoLayout& L, const Event& e) {
        if (!Readable(m, p, unit0, L.stride * kSlots) || e.slot == 0 || e.slot >= kSlots) {
            return;
        }
        if ((zone & 0xFFFF0000u) != (e.zone & 0xFFFF0000u)) {
            return;   // pas dans ce donjon
        }
        if (zone == e.zone) {
            const u32 key = Key(e.slot, e.spawn);
            for (u32 k : mine_) {
                if (k == key) {
                    return;   // les deux l'ont mis K.O. : chacun garde la sienne, pas de double
                }
            }
            int target = -1;
            if (!e.spawn) {
                if (Alive(m, unit0, L, e.slot) && species_[e.slot] == e.species && !spawn_[e.slot]) {
                    target = e.slot;
                }
            } else {
                // Un ennemi apparu en cours d'etage : de preference un apparu de la meme espece, le plus
                // ancien encore debout (l'aleatoire d'apparition diverge entre les jeux, le rang ne dit
                // pas l'espece) ; a defaut, celui du meme rang.
                u16 oldest = 0xFFFF;
                for (int i = 1; i < kSlots; i++) {
                    if (spawn_[i] && species_[i] == e.species && spawn_[i] < oldest && Alive(m, unit0, L, i)) {
                        oldest = spawn_[i];
                        target = i;
                    }
                }
                for (int i = 1; i < kSlots && target < 0; i++) {
                    if (spawn_[i] == e.spawn && Alive(m, unit0, L, i)) {
                        target = i;
                    }
                }
            }
            if (target < 0) {   // en dernier recours : meme espece, la plus proche de la case du K.O.
                int best = 1 << 30;
                for (int i = 1; i < kSlots; i++) {
                    if (species_[i] != e.species || !Alive(m, unit0, L, i)) {
                        continue;
                    }
                    const int d = std::abs(int(cellX_[i]) - int(e.cellX)) + std::abs(int(cellY_[i]) - int(e.cellY));
                    if (d < best && d <= 12) {
                        best = d;
                        target = i;
                    }
                }
            }
            if (target > 0) {
                const u32 u = unit0 + L.stride * target;
                const u32 w4 = m.Read32(u + 4);
                m.Write32(u + L.hp, 0);
                m.Write32(u + 4, w4 & L.speciesMask);
                m.Write32(u + L.flag, 1);
                if (L.deadVtable) {
                    m.Write32(u, L.deadVtable);
                }
                remote_[target] = true;
            }
        }
        if (e.exp && e.exp < 100000) {
            // L'experience seulement : le jeu fait lui-meme monter de niveau a la fin de l'action suivante
            // (VU au labo, Portes et Mega : messages, stats, attaques).
            for (int i = 0; i < 4; i++) {
                const u32 u = unit0 + L.stride * i;
                if (m.Read32(u) != L.teamVtable) {
                    continue;
                }
                const u32 rec = m.Read32(u + L.record);
                if (rec < 0x00800000 || rec >= 0x00B00000 || !Readable(m, p, rec + L.exp, 4)) {
                    continue;   // les fiches d'equipe sont dans les donnees du jeu, pas dans le tas
                }
                m.Write32(rec + L.exp, m.Read32(rec + L.exp) + e.exp);
            }
            lastExp_ = HeroExp(m, p, unit0, L);   // pas un gain a renvoyer
        }
    }

private:
    static u32 Key(u8 slot, u16 spawn) {
        return spawn ? 0x10000u | spawn : slot;
    }
    static bool Alive(Memory::MemorySystem& m, u32 unit0, const KoLayout& L, int i) {
        const u32 u = unit0 + L.stride * i;
        return m.Read32(u) == L.enemyVtable && (m.Read32(u + 4) & 0xFFFF) && m.Read32(u + L.hp) != 0;
    }
    static u32 HeroExp(Memory::MemorySystem& m, const Kernel::Process& p, u32 unit0, const KoLayout& L) {
        const u32 rec = m.Read32(unit0 + L.record);
        return rec >= 0x00800000 && rec < 0x00B00000 && Readable(m, p, rec + L.exp, 4) ? m.Read32(rec + L.exp) : 0;
    }
    u32 zone_ = 0, lastExp_ = 0, zoneFrame_ = 0, spawns_ = 0;
    u16 species_[kSlots] = {};
    u16 spawn_[kSlots] = {};
    u8 cellX_[kSlots] = {}, cellY_[kSlots] = {};
    bool remote_[kSlots] = {};
    std::vector<u32> mine_;
    std::vector<std::pair<Event, u32>> pending_;
};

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
