// Le vrai 1 contre 1 de la 6e génération (X, Y, Rubis Oméga, Saphir Alpha).  Inclus par
// usum_coop.cpp dans son espace anonyme, après UsumBattle (ub) et avant UsumDuel, qui lui passe les mots
// du lien (le même bonjour et la même graine, le message 4 pour le mode) et ses ticks.  Actif par défaut
// en X, Y, Rubis Oméga et Saphir Alpha (USUM_DUEL6=0 l'éteint).
//
// Même idée que UsumDuel (7e génération) : chaque console joue COMBATTRE comme UsumBattle le lance (son
// équipe = client 0, celle de l'autre = client 1, un dresseur de l'ordinateur), avec la même graine, et
// répond pour le client 1 ce que l'autre joueur a choisi sur sa console.
//
// VU au labo (X EUR, 2026-11-18 puis 2026-11-20, banc dev/mac/labo/duel6.py, traces GDB) :
//  - l'aléatoire du combat est un TinyMT du MainModule (next = 0x163CC4, appelé par Random 0x174BB4),
//    semé par Random::Init depuis un seul site ; le stub de graine lui donne notre graine : état
//    identique sur les deux consoles au premier menu.  L'IA du client 1 tire dans un autre générateur
//    (0x082109A4 au labo), l'affichage dans un troisième : ni l'un ni l'autre ne touche celui du combat ;
//  - adaptateurs (un par client, slot i du client set à +0x1C+12i) : +0 ptr de la réponse, +4 sa taille,
//    +0x1780 la commande (3 l'action, 4 « changer ? », 5 le remplaçant, 8 accusé, 0xA les mots du serveur),
//    +0x1781 l'identifiant du client, +0x1782 l'état (1 à envoyer, 3 attend, 4 répondu), +0x1783 bit 0
//    « réponse posée » (ReturnCmd 0x7196CC, en local, ne pose ptr/taille que si ce bit est à 0) ;
//  - le serveur lit les réponses juste après que le poll (0x713D7C) a rendu 1 : 0x713D04 (états à 0)
//    puis 0x713C44 (copie de [ptr], taille/4 mots).  Le jeu peut rappeler le poll après un 1 (commande 5) ;
//  - l'ancien stub « retenait » la réponse de l'IA en remettant l'état 3 : l'IA recalculait et
//    répondait de nouveau, et le serveur partait avec la réponse de l'IA (PV séparés dès le tour 0) ;
//  - le stub actuel, à l'entrée du poll, appelle le poll d'origine et corrige son résultat : quand il
//    vaut 1, la réponse de l'humain (commande 3, ou 5 non vide) part vers la boîte aux lettres une fois
//    par tour ; si l'adaptateur 1 a une commande 3 (ou 5 non vide), il rend 0 tant que la réponse de
//    l'autre n'est pas là, puis pointe ptr/taille de l'adaptateur 1 sur l'enregistrement reçu.  État et
//    drapeaux ne sont pas touchés : l'IA ne décide qu'une fois.  Action relayée telle quelle (0x55A1 =
//    Tonnerre, cible 0xA) : pas de miroir à faire en simple ;
//  - style « Fixe » : setup du combat ([MainModule+0x10]) +0x48 = 1, posé par le stub ; sans lui la
//    question « changer de Pokémon ? » (commande 4) n'est posée qu'au joueur dont l'adversaire tombe ;
//  - pas d'expérience : le bl des bonus d'expérience (0x6D6428 vers 0x6D5AC4) va vers un stub qui met
//    le tableau d'expérience à 0 (sans lui, montée de niveau d'un seul côté) ;
//  - l'équipe locale est soignée au début (heal), comme l'autre console soigne la sienne en face ;
//  - Sac fermé (0x6A9B24 : le « rien choisi » devient toujours vrai, retour au menu, rien n'est envoyé) ;
//  - FUITE = abandon : en combat de dresseur, le refus (0x6AADE0) va vers la question du combat en ligne ;
//    l'action relayée termine le combat des deux côtés, résultat 3 chez qui fuit, 4 en face (gagné) ;
//  - départ de l'autre : CoopTrade appelle UsumDuelGone après son silence (environ une minute au labo),
//    release désarme le stub et l'IA finit le combat ;
//  - résultat : combats complets identiques au labo (même état du TinyMT et PV en miroir à chaque repos,
//    trois K.O., deux remplaçants, fin du combat et retour sur la carte des deux côtés).
//  - l'équipe locale est soignée et ses oeufs mis en fin d'équipe (comme l'autre console voit l'équipe
//    d'en face) : numéros de Pokémon identiques pour un changement ou un remplaçant (vu avec oeufs et
//    Pokémon K.O. au départ des deux côtés) ;
//  - égalités de vitesse : les Random(2) des tris 0x70A314 (actions) et 0x70A500 (Pokémon par Vitesse)
//    sont inversés selon le propriétaire du Pokémon (comme la 7G) : six tours à égalité identiques ;
//  - double K.O. (Explosion), Ultralaser, Colère, équipes de 6 : identiques.
// VU aussi : Y a le même code fixe (aux numéros de version près) et la même DllBattle ; banc passé en Y.
// SUPPOSÉ, non mesuré : deux autres Random(2) entre deux Pokémon (0x6D3E68, 0x6D5050), rôle inconnu.
// VU en Rubis Oméga (2026-11-20) : même DllBattle à d'autres adresses (kDuel6OR) ; banc complet passé
// (repos, K.O., remplaçants, Sac, Fuite, départ, oeuf, égalités).
// VU en Saphir Alpha (2026-11-20) : DllBattle chargée à 0x6F3000 comme en Rubis Oméga ; 472 mots diffèrent
// (cibles des sauts vers le code fixe, décalées de 8), aucun de ceux de kDuel6OR ; Random 0x175D64,
// Random::Init, TinyMT, en-tête statique 0x1307000 et zone de graine identiques : même table.
// Chaque mot est vérifié avant d'être changé ; un jeu qui ne les a pas garde le combat contre l'ordinateur.
struct Duel6At {
    u32 staticHeader;               // the static module's header: the module list at +0x88
    u32 moduleBase;                 // DllBattle's base (the module is loaded at the same place each time)
    u32 randInit, randW0, randW1;   // Random::Init and its first two words
    u32 tinyInit;                   // TinyMT's initialisation (r0 the generator, r1 the seed)
    u32 seedSite;                   // the return address of the MainModule's call to Random::Init
    u32 seedZone, seedSize;         // dead code in the fixed code: flag, seed, count, stub (at +0x20)
    u32 poll, pollW0, pollW1;       // the client set's poll, in DllBattle, and its first two words
    u32 gap;                        // zero bytes at the end of DllBattle's text (0x600): stub, mailbox
    // DllBattle : { adresse, mot d'origine, mot posé } ou, pour un bl vers nos stubs, l'adresse et le mot.
    u32 obey, obeyWord, obeyNew;    // obéissance : toujours obéissant
    u32 bag, bagWord, bagNew;       // Sac : « rien choisi » toujours vrai
    u32 run, runWord, runNew;       // FUITE : le refus du dresseur va vers la question du combat en ligne
    u32 expCall, expWord;           // bl des bonus d'expérience
    u32 tieA, tieAWord, tieB, tieBWord;   // les deux Random(2) des tris (actions, Pokémon par Vitesse)
    u32 randThunk;                  // le saut de DllBattle vers Random(gen, max)
};
// X et Y (mesurés le 2026-11-18 et le 2026-11-20).
constexpr Duel6At kDuel6XY = {0x12B6000, 0x6A5000, 0x11E52C, 0xE92D4070, 0xE1A04000, 0x125308, 0x6B8D80, 0x5A5E90, 0x100,
                              0x713D7C, 0xE92D4FF8, 0xE3A04000, 0x772400,
                              0x6C1C30, 0x1A000045, 0xEA000045, 0x6A9B24, 0x0A000056, 0xEA000056, 0x6AADE0, 0x0A000002, 0x0A00002D,
                              0x6D6428, 0xEBFFFDA5, 0x70A314, 0xEBFE6C30, 0x70A500, 0xEBFE6BB5, 0x6A53DC};
// Rubis Oméga (mesuré le 2026-11-20) : DllBattle à 0x6F3000, même code que X à d'autres adresses ; la zone
// de graine est la fin de la zone libre d'UsumBattle (0x579F20-0x57A000, jamais effacée par elle).
constexpr Duel6At kDuel6OR = {0x1307000, 0x6F3000, 0x1122EC, 0xE92D4070, 0xE1A04000, 0x10FC60, 0x7078F4, 0x579F20, 0xE0,
                              0x767DB0, 0xE92D4FF8, 0xE3A04000, 0x7D9A00,
                              0x7107A8, 0x1A000045, 0xEA000045, 0x6F7DD0, 0x0A00004D, 0xEA00004D, 0x6F9068, 0x0A000002, 0x0A000037,
                              0x72568C, 0xEBFFFDA5, 0x75DCB8, 0xEBFE55C8, 0x75DEA4, 0xEBFE554D, 0x6F33E0};

// The two stubs, assembled in the lab (clang for ARM); 0xAAAAxxxx are placeholders the code fills in.
constexpr u32 kPoll6Code[] = {
    0xE92D4FF1, 0xE59FC1EC, 0xE58C0024, 0xE59C2000, 0xE3520000, 0x15901010, 0x13510000, 0x15911010,
    0x13510000, 0x13A02001, 0x15C12048, 0xE3A03000, 0xE590401C, 0xE3540000, 0x0A000003, 0xE2846C17,
    0xE5D66082, 0xE3560004, 0x158C3004, 0xE5905028, 0xE3550000, 0x0A000003, 0xE2856C17, 0xE5D66082,
    0xE3560004, 0x158C301C, 0xE1A0E00F, 0xEA00005D, 0xE59D1000, 0xE59FC17C, 0xE59C2000, 0xE3500000,
    0x13520000, 0x0A000055, 0xE591401C, 0xE5915028, 0xE3540000, 0x13550000, 0x0A000050, 0xE59C2004,
    0xE3520000, 0x1A000022, 0xE3A02001, 0xE58C2004, 0xE2846C17, 0xE5D6A080, 0xE35A0003, 0x135A0005,
    0x1A00001B, 0xE5947000, 0xE5943004, 0xE3570000, 0x0A000017, 0xE3530018, 0x83A03018, 0xE35A0005,
    0x1A000002, 0xE5978000, 0xE3580000, 0x0A000010, 0xE59C2008, 0xE2022003, 0xE08C2282, 0xE2822040,
    0xE582A000, 0xE5823004, 0xE282B008, 0xE3A08000, 0xE1580003, 0x2A000003, 0xE7979008, 0xE78B9008,
    0xE2888004, 0xEAFFFFF9, 0xE59C2008, 0xE2822001, 0xE58C2008, 0xE59C201C, 0xE3520000, 0x1A000027,
    0xE2857C17, 0xE5D7A080, 0xE35A0003, 0x135A0005, 0x1A000020, 0xE35A0005, 0x1A000005, 0xE5958000,
    0xE3580000, 0x0A00001B, 0xE5988000, 0xE3580000, 0x0A000018, 0xE59C200C, 0xE59C3010, 0xE1520003,
    0x1A000006, 0xE3A00000, 0xE3A02001, 0xE58C2020, 0xE59C202C, 0xE2822001, 0xE58C202C, 0xEA00000F,
    0xE2023003, 0xE08C3283, 0xE28330C0, 0xE5938004, 0xE2839008, 0xE5859000, 0xE5858004, 0xE2822001,
    0xE58C200C, 0xE59C2030, 0xE2822001, 0xE58C2030, 0xE3A02000, 0xE58C2020, 0xE3A02001, 0xE58C201C,
    0xE28DD004, 0xE8BD8FF0, 0xAAAA0002, 0xAAAA0003, 0xE51FF004, 0xAAAA0004, 0xAAAA0001,
};
constexpr u32 kTieA6Code[] = {
    0xE92D4010, 0xE59FC018, 0xE12FFF3C, 0xE5D5400C, 0xE59FC010, 0xE59CC028, 0xE154000C, 0x02200001,
    0xE8BD8010, 0xAAAA0005, 0xAAAA0001,
};
constexpr u32 kTieB6Code[] = {
    0xE92D4010, 0xE59FC028, 0xE12FFF3C, 0xE7954108, 0xE5D4401B, 0xE354000C, 0x33A04000, 0x23A04001,
    0xE59FC010, 0xE59CC028, 0xE154000C, 0x02200001, 0xE8BD8010, 0xAAAA0005, 0xAAAA0001,
};
constexpr u32 kNoExp6Code[] = {
    0xE59D0004, 0xE59D1054, 0xE5D11018, 0xE3A02000, 0xE2511001, 0x412FFF1E, 0xE4802014, 0xEAFFFFFB,
};
constexpr u32 kSeed6Code[] = {
    0xE59FC054, 0xE59C1000, 0xE3510000, 0x0A00000E, 0xE59F2048, 0xE15E0002,
    0x1A00000B, 0xE59C1004, 0xE92D4010, 0xE1A04001, 0xE59FC034, 0xE1A0E00F,
    0xE12FFF1C, 0xE59FC020, 0xE59C1008, 0xE2811001, 0xE58C1008, 0xE1A00004,
    0xE8BD8010, 0xAAAA0013, 0xAAAA0014, 0xE51FF004, 0xAAAA0015, 0xAAAA0010,
    0xAAAA0011, 0xAAAA0012,
};

struct Duel6 {
    static constexpr u32 kMsg = 6;   // the link's message: a reply (cmd, size, its words)
    static constexpr u32 kTieThunk = 0xAAAA0005;
    static constexpr u32 kPollMb = 0xAAAA0001, kPollW0 = 0xAAAA0002, kPollW1 = 0xAAAA0003, kPollBack = 0xAAAA0004;
    static constexpr u32 kSeedFlag = 0xAAAA0010, kSeedSite = 0xAAAA0011, kSeedTiny = 0xAAAA0012, kSeedW0 = 0xAAAA0013,
                         kSeedW1 = 0xAAAA0014, kSeedBack = 0xAAAA0015;
    // La boîte aux lettres du stub du poll (gap + 0x400) ; le stub sans expérience à gap + 0x3C0.
    // +4 humanDone et +0x1C aiDone : marques du tour en cours (voir duel6_stubs.py).
    enum : u32 {
        kArmed = 0x00, kOutWr = 0x08, kInRd = 0x0C, kInWr = 0x10, kHeld = 0x20, kHolds = 0x2C, kApplied = 0x30,
        kOut = 0x40, kIn = 0xC0, kMbSize = 0x140, kMbAt = 0x400, kNoExpAt = 0x3C0, kRoleClient = 0x28,
        kTieAAt = 0x560, kTieBAt = 0x5A0
    };
    const Duel6At* at = nullptr;
    bool active = false, patched = false, seedGone = false;
    int role = 0;   // 0 : ce joueur a demandé COMBATTRE
    int frames = 0;
    u32 sent = 0, fed = 0, mb = 0;
    std::deque<std::vector<u8>> out, inQ;
    std::vector<u32> seedCode, pollCode;

    static const Duel6At* Layout() {
        // X, Y, Rubis Oméga et Saphir Alpha : prouvé au labo, actif par défaut (USUM_DUEL6=0 l'éteint).
        const char* on = getenv("USUM_DUEL6");
        if (on && on[0] == '0') return nullptr;
        if (gTitle == kX || gTitle == kY) return &kDuel6XY;
        if (gTitle == kOmegaRuby || gTitle == kAlphaSapphire) return &kDuel6OR;
        return nullptr;
    }
    static bool Readable(Memory::MemorySystem& memory, const Kernel::Process& process, u32 a, u32 size) {
        return a && memory.IsValidVirtualAddress(process, a) && memory.IsValidVirtualAddress(process, a + size - 1);
    }
    static void Fill(std::vector<u32>& code, std::initializer_list<std::pair<u32, u32>> subs) {
        for (u32& w : code) {
            for (const auto& [from, to] : subs) {
                if (w == from) {
                    w = to;
                }
            }
        }
    }

    void reset() {
        active = patched = seedGone = false;
        frames = 0;
        sent = fed = 0;
        out.clear();
        inQ.clear();
    }

    // Random::Init's stub, once per game: the seed hook.  False: this game does not hold our words.
    bool installSeed(Core::System& system) {
        at = Layout();
        if (!at) {
            return false;
        }
        auto process = system.Kernel().GetCurrentProcess();
        auto& memory = system.Memory();
        const u32 z = at->seedZone, stub = z + 0x20;
        if (!process || !Readable(memory, *process, z, at->seedSize) || !Readable(memory, *process, at->randInit, 8)) {
            return false;
        }
        const u32 w0 = memory.Read32(at->randInit), w1 = memory.Read32(at->randInit + 4);
        const bool hooked = w0 == 0xE51FF004 && w1 == stub;
        if (!hooked && (w0 != at->randW0 || w1 != at->randW1)) {
            return false;
        }
        seedCode.assign(std::begin(kSeed6Code), std::end(kSeed6Code));
        Fill(seedCode, {{kSeedFlag, z}, {kSeedSite, at->seedSite}, {kSeedTiny, at->tinyInit}, {kSeedW0, at->randW0},
                        {kSeedW1, at->randW1}, {kSeedBack, at->randInit + 8}});
        if (hooked) {
            return memory.Read32(stub) == seedCode[0];
        }
        for (u32 a = z; a < z + at->seedSize; a += 4) {
            const bool mine = a >= stub && a < stub + 4 * seedCode.size() && memory.Read32(a) == seedCode[(a - stub) / 4];
            if (memory.Read32(a) && !mine) {
                LOG_WARNING(Core, "coop duel6: dead code {:08X} holds {:08X}, no real one against one", a, memory.Read32(a));
                return false;
            }
        }
        if (stub + 4 * seedCode.size() > z + at->seedSize) {
            return false;
        }
        memory.WriteBlock(*process, stub, seedCode.data(), 4 * seedCode.size());
        memory.Write32(z, 0);
        memory.Write32(z + 8, 0);
        system.GetCore(0).InvalidateCacheRange(z, at->seedSize);
        memory.Write32(at->randInit + 4, stub);
        memory.Write32(at->randInit, 0xE51FF004);   // ldr pc, [pc, #-4] ; .word stub
        system.GetCore(0).InvalidateCacheRange(at->randInit, 8);
        return true;
    }

    // ub.start just took COMBATTRE: the seed for the MainModule's generator.
    bool begin(Core::System& system, u32 seed, int asker) {
        reset();
        role = asker;
        if (!installSeed(system)) {
            return false;
        }
        auto& memory = system.Memory();
        memory.Write32(at->seedZone + 4, seed);
        memory.Write32(at->seedZone + 8, 0);
        memory.Write32(at->seedZone, 1);
        heal(system);
        active = true;
        LOG_INFO(Core, "coop duel6: real one against one asked (seed {:08X})", seed);
        return true;
    }

    // L'autre console voit cette équipe soignée et sans ses oeufs (UsumBattle soigne l'équipe d'en face et
    // saute ce qui n'est pas un Pokémon plausible) : ici aussi, soignée, et les oeufs mis en fin d'équipe
    // (les données échangées entre les emplacements), pour que les numéros des Pokémon (changement,
    // remplaçant) soient les mêmes des deux côtés.  UsumBattle remet l'équipe comme avant après le combat.
    void heal(Core::System& system) {
        auto process = system.Kernel().GetCurrentProcess();
        auto& memory = system.Memory();
        if (!process) {
            return;
        }
        constexpr u32 kStored = UsumPk7::kStoredSize, kStats = UsumPk7::kPartySize - UsumPk7::kStoredSize;
        const u8 count = std::min<u8>(memory.Read8(gGen7->partyKnown + kPartyCountInArray), 6);
        u32 data[6], stats[6];
        std::vector<std::vector<u8>> mons, rest;   // en clair pour les Pokémon, tel quel pour le reste
        for (int i = 0; i < count; i++) {
            const u32 object = memory.Read32(gGen7->partyKnown + 4 * i);
            data[i] = object ? memory.Read32(object + kDataInObject) : 0;
            stats[i] = object ? memory.Read32(object + kStatsInObject) : 0;
            if (!Readable(memory, *process, data[i], kStored) || !Readable(memory, *process, stats[i], kStats)) {
                return;
            }
            std::vector<u8> raw(UsumPk7::kPartySize);
            u8 plain[UsumPk7::kPartySize];
            memory.ReadBlock(data[i], raw.data(), kStored);
            memory.ReadBlock(stats[i], raw.data() + kStored, kStats);
            if (UsumPk7::Decode(raw.data(), plain) != UsumPk7::Form::Encrypted || !UsumPk7::Plausible(plain) || UsumPk7::IsEgg(plain)) {
                rest.push_back(std::move(raw));
                continue;
            }
            UsumPk7::SetHp(plain, UsumPk7::MaxHp(plain));
            UsumPk7::Wr32(plain + 0xE8, 0);   // no status
            UsumPk7::Encrypt(plain);
            mons.emplace_back(plain, plain + UsumPk7::kPartySize);
        }
        int i = 0;
        for (auto* list : {&mons, &rest}) {
            for (const std::vector<u8>& m : *list) {
                memory.WriteBlock(*process, data[i], m.data(), kStored);
                memory.WriteBlock(*process, stats[i], m.data() + kStored, kStats);
                i++;
            }
        }
    }

    // DllBattle in the module list: its base (0 if it is not loaded).
    u32 findBattle(Memory::MemorySystem& memory, const Kernel::Process& process) {
        if (!Readable(memory, process, at->staticHeader + 0x88, 4)) {
            return 0;
        }
        u32 a = memory.Read32(at->staticHeader + 0x88);
        for (int n = 0; a && n < 64; n++) {
            if (!Readable(memory, process, a, 0x100)) {
                return 0;
            }
            const u32 name = memory.Read32(a + 0xC0), size = memory.Read32(a + 0xC4);
            if (size == 10 && Readable(memory, process, name, 9) && memory.Read32(a + 0x80) == 0x44584946) {   // "FIXD"
                char text[9];
                memory.ReadBlock(name, text, sizeof(text));
                if (std::memcmp(text, "DllBattle", 9) == 0) {
                    return a;
                }
            }
            a = memory.Read32(a + 0x88);
        }
        return 0;
    }

    // DllBattle is there: the poll's stub and the mailbox.
    bool patch(Core::System& system) {
        auto process = system.Kernel().GetCurrentProcess();
        auto& memory = system.Memory();
        if (!process || findBattle(memory, *process) != at->moduleBase) {
            return false;
        }
        const u32 stub = at->gap, box = at->gap + kMbAt;
        if (!Readable(memory, *process, at->gap, 0x600) || !Readable(memory, *process, at->poll, 8)) {
            return false;
        }
        const u32 w0 = memory.Read32(at->poll), w1 = memory.Read32(at->poll + 4);
        if (w0 == 0xE51FF004 || w0 != at->pollW0 || w1 != at->pollW1) {
            LOG_WARNING(Core, "coop duel6: the poll holds {:08X} {:08X}, no real one against one", w0, w1);
            return false;
        }
        for (u32 a = at->gap; a < at->gap + 0x600; a += 4) {
            if (memory.Read32(a)) {
                LOG_WARNING(Core, "coop duel6: DllBattle's padding {:08X} holds {:08X}, no real one against one", a, memory.Read32(a));
                return false;
            }
        }
        // Fixes so that both consoles tell the same battle (X/Y): { address, original word, new word }.
        const u32 noExp = at->gap + kNoExpAt;
        const auto Bl = [](u32 from, u32 to) { return 0xEB000000u | (((to - (from + 8)) >> 2) & 0xFFFFFF); };
        const u32 kFix[][3] = {
            {at->obey, at->obeyWord, at->obeyNew},   // obéissance : le test ne tirait que pour le client local
            // Pas d'expérience : seul le client 0 en gagne, une montée de niveau d'un seul côté sépare les combats.
            {at->expCall, at->expWord, Bl(at->expCall, noExp)},
            // Le Sac : après le Sac, le « pas d'objet choisi, retour au menu » (beq) devient b : un objet
            // utilisé d'un seul côté séparerait les deux combats.
            {at->bag, at->bagWord, at->bagNew},
            // FUITE : en combat de dresseur (competitor 1), la branche du refus va vers la question du
            // combat en ligne (« abandonner ? ») ; l'action de fuite est relayée, résultat 3 ici, 4 en face.
            {at->run, at->runWord, at->runNew},
            // Égalités de vitesse : les deux Random(2) des tris vont vers nos stubs (gap + 0x560, + 0x5A0).
            {at->tieA, at->tieAWord, Bl(at->tieA, at->gap + kTieAAt)},
            {at->tieB, at->tieBWord, Bl(at->tieB, at->gap + kTieBAt)},
        };
        for (const auto& f : kFix) {
            if (!Readable(memory, *process, f[0], 4) || memory.Read32(f[0]) != f[1]) {
                LOG_WARNING(Core, "coop duel6: fix {:08X} does not match, no real one against one", f[0]);
                return false;
            }
        }
        for (const auto& f : kFix) {
            memory.Write32(f[0], f[2]);
            system.GetCore(0).InvalidateCacheRange(f[0], 4);
        }
        pollCode.assign(std::begin(kPoll6Code), std::end(kPoll6Code));
        Fill(pollCode, {{kPollMb, box}, {kPollW0, at->pollW0}, {kPollW1, at->pollW1}, {kPollBack, at->poll + 8}});
        if (4 * pollCode.size() > kNoExpAt || kNoExpAt + sizeof(kNoExp6Code) > kMbAt) {
            return false;
        }
        mb = box;
        memory.WriteBlock(*process, stub, pollCode.data(), 4 * pollCode.size());
        memory.WriteBlock(*process, noExp, kNoExp6Code, sizeof(kNoExp6Code));
        for (const auto& [where, code, size] : {std::tuple{kTieAAt, kTieA6Code, sizeof(kTieA6Code)},
                                                std::tuple{kTieBAt, kTieB6Code, sizeof(kTieB6Code)}}) {
            std::vector<u32> tie(code, code + size / 4);
            Fill(tie, {{kPollMb, box}, {kTieThunk, at->randThunk}});
            memory.WriteBlock(*process, at->gap + where, tie.data(), size);
        }
        for (u32 a = mb; a < mb + kMbSize; a += 4) {
            memory.Write32(a, 0);
        }
        sent = fed = 0;
        memory.Write32(mb + kRoleClient, role == 0 ? 0 : 1);   // le client du joueur du rôle 0, ici
        memory.Write32(mb + kArmed, 1);
        system.GetCore(0).InvalidateCacheRange(stub, 0x600);
        memory.Write32(at->poll + 4, stub);
        memory.Write32(at->poll, 0xE51FF004);
        system.GetCore(0).InvalidateCacheRange(at->poll, 8);
        LOG_INFO(Core, "coop duel6: DllBattle at {:08X}, poll hooked", at->moduleBase);
        return true;
    }

    // Désarmé, le stub rend le résultat du poll tel quel : l'IA joue de nouveau le client 1.
    void release(Core::System& system, const char* why) {
        if (patched && mb) {
            system.Memory().Write32(mb + kArmed, 0);
        }
        LOG_WARNING(Core, "coop duel6: client 1 back to the computer ({})", why);
        patched = false;
        active = false;
    }

    void stopSeed(Core::System& system) {
        if (at && !seedGone) {
            system.Memory().Write32(at->seedZone, 0);
            seedGone = true;
        }
    }

    // peerMode: 0 when the other console plays against the computer.  false: no longer in a battle.
    void tick(Core::System& system, int peerMode) {
        if (!active) {
            return;
        }
        auto process = system.Kernel().GetCurrentProcess();
        auto& memory = system.Memory();
        if (ub.phase == UsumBattle::Off || ub.phase == UsumBattle::Over) {
            stopSeed(system);
            if (patched) {
                release(system, "the battle is over");
            }
            active = false;
            inQ.clear();
            return;
        }
        frames++;
        if (!seedGone && memory.Read32(at->seedZone + 8) >= 1) {
            stopSeed(system);   // the MainModule's generator has its seed
        }
        if (!patched) {
            if (peerMode == 0) {
                stopSeed(system);
                active = false;
                return;
            }
            if (patch(system)) {
                patched = true;
            } else if (frames > 60 * 60) {
                stopSeed(system);
                out.push_back({4, 0});   // the other console plays the computer too
                active = false;
            }
            return;
        }
        if (!process || findBattle(memory, *process) != at->moduleBase) {
            release(system, "the battle module is gone");
            return;
        }
        if (peerMode == 0) {
            release(system, "the other plays against the computer");
            return;
        }
        // This player's replies, out to the other console.
        const u32 wr = memory.Read32(mb + kOutWr);
        while (sent != wr && wr - sent <= 4) {
            const u32 rec = mb + kOut + 0x20 * (sent & 3);
            const u32 cmd = memory.Read32(rec), size = std::min<u32>(memory.Read32(rec + 4), 0x18);
            std::vector<u8> block(4 + 0x18, 0);
            block[0] = u8(kMsg);
            block[1] = u8(cmd);
            block[2] = u8(size);
            memory.ReadBlock(rec + 8, block.data() + 4, 0x18);
            out.push_back(std::move(block));
            sent++;
        }
        if (wr - sent > 4) {
            sent = wr;   // lost some: the two battles will part
        }
        // The other player's, into the mailbox, as the computer's answers.
        while (!inQ.empty() && fed - memory.Read32(mb + kInRd) < 4) {
            const std::vector<u8>& b = inQ.front();
            const u32 rec = mb + kIn + 0x20 * (fed & 3);
            memory.Write32(rec + 4, std::min<u32>(b[2], 0x18));
            memory.WriteBlock(*process, rec + 8, b.data() + 4, 0x18);
            std::atomic_thread_fence(std::memory_order_release);
            fed++;
            memory.Write32(mb + kInWr, fed);
            inQ.pop_front();
        }
    }

    bool take(std::vector<u8>& block) {
        if (out.empty()) {
            return false;
        }
        block = std::move(out.front());
        out.pop_front();
        return true;
    }
    void put(const std::vector<u8>& block) {
        if (block.size() == 4 + 0x18 && block[0] == kMsg && inQ.size() < 64) {
            inQ.push_back(block);
        }
    }
    void gone(Core::System& system) {
        if (active && patched) {
            release(system, "the other player left");
        }
    }
};
Duel6 d6;
