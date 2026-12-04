#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "core/CoopNuzlocke.h"
#include "core/CoopBlackjack.h"
#include "core/CoopLook.h"
#include "core/CoopRoulette.h"
#include "core/CoopTrade.h"
#include "core/CoopRescue.h"
#include "core/CoopNotice.h"
#include "common/logging/log.h"
#include "core/core.h"
#include "core/hle/kernel/process.h"
#include "core/loader/loader.h"
#include "core/memory.h"
#include "core/usum_pk7.h"
#include "core/usum_coop.h"
#include "core/usum_lab.h"
#include "core/pmd_gti.h"
#include "core/pmd_smd.h"
#include "core/usum_names.h"
#include "video_core/pica/shader_setup.h"
#include <memory>
#include "common/zstd_compression.h"
#include "core/hle/kernel/kernel.h"
#include "core/hle/kernel/memory.h"
#include "core/usum_model.h"
#include "video_core/gpu.h"
#include "video_core/rasterizer_interface.h"
#include "video_core/renderer_base.h"

namespace UsumCoop {

namespace {

// Found in the running game (Ultra Moon, European version), the same after a restart and
// after a change of map.
constexpr u32 kPositionAddress = 0x30001B2C; // X, Y, Z floats, in the world's units
// Ultra Sun and Ultra Moon's: kUsum below has them, and Sun and Moon's.

constexpr u64 kUltraSun = 0x00040000001B5000;
constexpr u64 kUltraMoon = 0x00040000001B5100;
constexpr u64 kSun = 0x0004000000164800;
constexpr u64 kMoon = 0x0004000000175E00;
constexpr u64 kX = 0x0004000000055D00, kY = 0x0004000000055E00;
constexpr u64 kOmegaRuby = 0x000400000011C400, kAlphaSapphire = 0x000400000011C500;

// COMBATTRE and REJOINDRE in Omega Ruby and Alpha Sapphire (measured in the lab on 2026-11-16).
// The field's code is a module of its own (DllField, at 0x6F3000, replaced by DllBattle during a
// battle and loaded again at the same place after it): slot 3 of field::FieldmapProc's vtable runs
// each tick and is set again after each battle.  Its stub (UsumBattle::kSixField) takes the
// mailbox's orders: REJOINDRE by the script command _MapChangeCore (0x747AA4: zone, x and z in
// squares, y, direction, 4 flags; another map included, with its fade), COMBATTRE by
// EventBattleCall::CallTrainer(GameManager[0xC], parameter: trainer u16 at +4), the event's
// "no white out" byte (+0x2B) set and the enemy party (event+0x80: its slot objects, PK6 at +0x40,
// stats through [object+8]) filled with the mailbox's in that same tick; the money kept.  Slot 4
// of EventBattleCall's vtable logs the event's state and outcome (+0x14C: 1 won, 0 lost) and puts
// the money back from state 5 on.  Alpha Sapphire's DllField is the same byte for byte, its
// executable 4 bytes earlier (the GameManager, CallTrainer and the event's update).
struct Gen6Battle {
    u32 fieldSlot, fieldOriginal;   // slot 3 of FieldmapProc's vtable (DllField), its function
    u32 eventSlot, eventOriginal;   // slot 4 of EventBattleCall's vtable, its function
    u32 getManager, callTrainer;
    u32 fieldStub;                  // where the mod's field stub goes (its slot points there)
    int kind = 0;                   // 0 Omega Ruby and Alpha Sapphire, 1 X and Y (their own stub)
};
constexpr Gen6Battle kOrBattle = {0x7FA2D0, 0x0070F6DC, 0x5DEDAC, 0x003DAF34, 0x003FE5C8, 0x003D9DE0, 0x579620};
constexpr Gen6Battle kAsBattle = {0x7FA2D0, 0x0070F6DC, 0x5DEDAC, 0x003DAF30, 0x003FE5C0, 0x003D9DDC, 0x579620};
// X and Y (the same addresses in both, measured in the lab on 2026-11-16): DllField at 0x6A5000,
// slot 3 of FieldmapProc's vtable 0x7AA4BC (0x6C9048); the stub at 0x5A5A50 (the end of .text),
// its words at 0x5A5E00, the enemy party's mailbox in the zero bytes at the end of .bss (0x660920).
// COMBATTRE by EventBattleCall::CallTrainer 0x3BC1E0(GameManager, parameter: trainer u16 at +4,
// flags at +8, 4 = a defeat without money lost nor Pokemon Center), the enemy party at
// [event+0x7C]; the outcome in GameData+0x1CC (1 won, 0 lost).  REJOINDRE by 0x3B8CE8
// (GameManager, zone, x y z floats, direction; on the stack 0, 0, 0, 1: EventMapChangeDefault
// given to the event manager), the zone being GameData+0x124's (0x640B2C is the map's matrix).
constexpr Gen6Battle kXyBattle = {0x7AA4BC, 0x006C9048, 0, 0, 0x003DCFC8, 0x003BC1E0, 0x5A5A50, 1};

// What differs between Sun and Moon and Ultra Sun and Ultra Moon (the same engine, the same hero
// models and shaders; Sun and Moon measured in the lab on 2026-11-11, identical to each other).
struct Gen7Game {
    u32 posHeader, posVtable;      // the player object (its X, Y, Z floats at +0xC)
    u32 zone;                      // the zone number
    u32 partyKnown;                // the party's array (its count at +0x18)
    u32 miscBefore;                // UnionPokemon's object before Misc's
    u32 miscNext[3];               // the three objects after Misc's
    u32 world;                     // added to the zone (high byte): Sun/Moon zones are not USUM's
    // The battle on the spot and REJOINDRE (UsumBattle below): Ultra Moon's stubs, carried over to
    // the game's addresses.  Sun and Moon (the same code) measured in the lab on 2026-11-16: the
    // functions found by their code, EventBattleCall's fields 4 bytes earlier up to 0x324 and 8 from
    // the outcome on (0x3F8 for Ultra Moon's 0x400).
    struct Battle {
        u32 fieldSlot, fieldOriginal;  // slot 27 of the field's per-tick table, its function
        u32 eventSlot, eventOriginal;  // slot 4 of EventBattleCall's vtable, its function
        u32 stub;                      // dead code at the end of .text (0x280 bytes, zero)
        u32 mail;                      // zero bytes after the data (the mailbox)
        u32 callTrainer, fadeManager, requestIn, mapJump;
        u32 foesInEvent;               // the enemy party's slot objects in the event
        u32 eventShift;                // the event's fields from 0x3FC on: Ultra Moon's minus this
        u32 control, controlVtable;    // the field's control object (0 while the hero is free)
    } battle;
    // The 6th generation (X and Y, Omega Ruby and Alpha Sapphire, measured in the lab on 2026-11-12
    // and 2026-11-16): the player's X, Y, Z at a fixed place (0 in a cutscene), a square of 18
    // units (100 in the 7th), the hero's bones from c25 in the world's space (in the camera's from
    // c10 in the 7th), the camera in c90-c92.
    u32 fixedPos = 0;
    float unit = 1.0f;                 // the world's units for one of Ultra Moon's
    int firstBone = 10, paletteBones = 24;
    bool worldBones = false;
    u32 busyWord = 0;                  // 6th generation: not zero while a menu of the game is open
    const Gen6Battle* six = nullptr;   // 6th generation: its battle and map change (Gen6Battle)
    u32 realZone = 0;                  // X and Y: the game's zone (u16); `zone` is the map's matrix
    // 6th generation: not zero while a scene of the game runs (a dialogue, the moves of a script).
    // Omega Ruby 0x08603AC8 (0x100 in a scene, 0 when the player has the hero; its neighbour
    // 0x08603A4C the other way), measured on 2026-12-01: the arrival in Littleroot, Mom's lines,
    // the house, against the truck and the house when free.  REJOINDRE in a scene moved the hero
    // while the game's script went on: a hero in the truck for the eye, the game still in the
    // town (the place and the zone never written again, the scene never over).
    u32 sceneWord = 0;
    // 6th generation: the money (Misc's u32 at +8; PKHeX Misc6) at a fixed place, the badges' byte
    // (one bit per badge) 4 bytes after it.  X: 0x08C6A69C, Omega Ruby: 0x08C6DDD0.
    u32 moneyAt = 0;
};
constexpr Gen7Game kUsum = {0x30001B20, 0x007B3E38, 0x300019CC, 0x33F7F9B8, 0x310, {0x200, 0x250, 0x258}, 0,
                            {0x7B33C8, 0x71AFB4, 0x649DDC, 0x398FD0, 0x5B9A00, 0x6D4000,
                             0x3982C8, 0x35FE70, 0x35FA8C, 0x391994, 0xB0, 0, 0x30008D04, 0x007B335C}};
constexpr Gen7Game kSunMoon = {0x30001B00, 0x0077EBC4, 0x300019AC, 0x34195D84, 0x108, {0x204, 0x228, 0x230}, 1,
                               {0x77DEB4, 0x6E556C, 0x61B010, 0x38B0B8, 0x595800, 0x6A2620,
                                0x38A440, 0x3577C8, 0x3573E4, 0x383DC8, 0xAC, 8, 0x30008C5C, 0x0077DE48}};
// The party as in the 7th generation (6 slot objects, the count at +0x18, the PK6 at +0x40 and its
// stats at +0x198, encrypted the same way; X and Y 0x08CE1C5C, Omega Ruby 0x08CF71F0, the same in
// every state, 2026-11-16).  No money and no battle yet (zero).
// X and Y: no busy word (0x6436B0 is 1 and 0 in X with the menu, but stays 1 in Y, menu or not):
// the guess from the X key stays (UsumTrade::menuGuess).
constexpr Gen7Game kXY = {0, 0, 0x00640B2C, 0x08CE1C5C, 0, {0, 0, 0}, 2, {}, 0x0818290C, 0.18f, 25, 20, true, 0, &kXyBattle, 0x08C67180, 0, 0x08C6A69C};
constexpr Gen7Game kOmegaRubyGame = {0, 0, 0x08187BD4, 0x08CF71F0, 0, {0, 0, 0}, 3, {}, 0x08187BF4, 0.18f, 25, 20, true, 0x0066F9CC, &kOrBattle, 0, 0x08603AC8, 0x08C6DDD0};
constexpr Gen7Game kAlphaSapphireGame = {0, 0, 0x08187BD4, 0x08CF71F0, 0, {0, 0, 0}, 3, {}, 0x08187BF4, 0.18f, 25, 20, true, 0x0066F9CC, &kAsBattle, 0, 0x08603AC8, 0x08C6DDD0};
const Gen7Game* GameOf(u64 title) {
    if (title == kUltraMoon || title == kUltraSun) {
        return &kUsum;
    }
    if (title == kSun || title == kMoon) {
        return &kSunMoon;
    }
    if (title == kX || title == kY) {
        return &kXY;
    }
    if (title == kOmegaRuby) {
        return &kOmegaRubyGame;
    }
    if (title == kAlphaSapphire) {
        return &kAlphaSapphireGame;
    }
    return nullptr;
}
// Les Portes de l'Infini (pmd_gti.h, POKECOOP_GTI=1) : le heros dans le monde du donjon (une case = 1.0,
// os en espace monde des c25 comme la 6e generation, palette de 19 os avant c82), sans combat ni echange.
constexpr Gen7Game kGtiGame = {0, 0, 0, 0, 0, {0, 0, 0}, 4, {}, 0, 0.01f, 25, 19, true, 0, nullptr, 0};
bool gGtiOn = false;              // POKECOOP_GTI et le titre des Portes de l'Infini (ou POKECOOP_SMD et Mega)
// Les deux Donjon Mystere 3DS (meme moteur) : Les Portes de l'Infini et Mega (pmd_smd.h, POKECOOP_SMD=1).
bool IsPmdTitle(u64 title) { return title == PmdGti::kTitle || title == PmdSmd::kTitle; }
u32 gGtiSeen = 0;                 // st.frame ou le dessin du heros (c82) etait a la place lue en memoire
// Le partenaire du joueur dans un donjon (le centre de sa case) : ses dessins partent avec la pose du
// heros, a leur place relative, et les autres le voient aussi.
bool gGtiPartner = false;
float gGtiPartnerX = 0, gGtiPartnerZ = 0;
const Gen7Game* gGen7 = &kUsum;   // the running game's, once known
u64 gTitle = 0;                   // the running game's title, once known
// COMBATTRE and REJOINDRE exist in the running game (Ultra Moon's stubs moved, or the 6th's).
bool BattleKnown() { return gGen7->battle.stub || gGen7->six; }
// Distances below are in Ultra Moon's units (a square of 100): times this in the running game's.
#define gUnit (gGen7->unit)

// One message each time something changes, and every second: where a player is.
struct Wire {
    u8 magic[2];
    u8 name_len;
    u8 reserved;
    u32 zone;
    float x, y, z;
    float yaw;                       // where the character looks, from its root bone
    char name[16];
};
static_assert(sizeof(Wire) == 40);

const char kRelayHost[] = "193.122.236.144"; // the same relay as the melonDS rooms
constexpr int kRelayPort = 7833;
constexpr int kWireVersion = 37; // the relay refuses a melonDS player, and an older mod, in this room
                                 // (35: up to 8 players, each frame says whose it is; 36: the menu
                                 // between two players; 37: the real model, kModel and kModelAsk,
                                 // the part's number in each pose)

// A room holds up to 8 players: the host (seat 0) and up to 7 joiners (seats 1 to 7), each one
// linked to the host through the relay.  The host passes on what each player says to the others.
// Every frame: 'C', '7', u8 seat of the player it is about, u8 kind, u16 size, then size bytes.  A
// joiner writes 0xFF as its seat: the host knows it by the connection.
constexpr int kSeats = kMaxPartners;
constexpr size_t kFrameHead = 6;
enum : u8 {
    kPos = 1,       // a Wire
    kPose = 2,      // the hero's pose (see EncodePose)
    kSoul = 3,      // the Soul Link mod's message (CoopNuzlocke.h)
    kLeft = 4,      // the player of that seat is gone (no data)
    kWelcome = 5,   // to a new joiner: its seat (one byte)
    kJoined = 6,    // someone new came in: send the Soul Link again (no data)
    kTrade = 7,     // the menu between two players: a CoopTrade message (it says whom it is for)
    kModel = 8,     // a piece of the player's real model: u32 id, u32 total, u32 offset, then the bytes
    kModelAsk = 9,  // a model came with blocks this player never got: everyone sends theirs whole again
    kGtiSeed = 10,  // Les Portes de l'Infini : la graine partagee de l'hote (u32), chaque seconde
    kPmdKo = 11,    // Donjon Mystere 3DS : un ennemi mis K.O. ici (PmdGti::KoShare::Event)
    kMail = 12,     // a joiner to the host: the code of its mailbox room (see MailboxThread), not relayed
    kGtiCount = 14, // Donjon Mystere 3DS : le nombre d'entrees dans un donjon de ce joueur (u32), relaye par l'hote
    kRescue = 13,   // the host to a new joiner: "first code:secret", the key of the fallback channel (CoopRescue.h)
};

// A player's pose: each part of their hero, as the bones of that draw relative to the body's
// root, and the root itself in the world.
constexpr int kBones = 24;                 // the palette, rows 10 to 81
constexpr int kMaxPoseDraws = 24;
constexpr float kRotScale = 8192.0f;       // int16: rotations up to 4
constexpr float kMoveScale = 32.0f;        // int16: 1/32 of a unit, up to 1024 from the root

struct PoseDraw {
    u32 vertices = 0;                      // tells the parts of two models apart
    u32 mask = 0;                          // the palette's slots this part uses
    bool root = false;                     // the body: its bone 0 stands on the player
    float bones[kBones][3][4] = {};
};

// One pose of another player, as received.
struct PoseSample {
    u32 stamp = 0;                         // the sender's clock, in ms
    u32 arrival = 0;                       // ours
    float root[3][4] = {};
    std::vector<PoseDraw> parts;
};

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kNoSocket = INVALID_SOCKET;
void CloseSocket(Socket s) {
    closesocket(s);
}
bool WouldBlock() {
    return WSAGetLastError() == WSAEWOULDBLOCK;
}
void SetNonBlocking(Socket s) {
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
}
#else
using Socket = int;
constexpr Socket kNoSocket = -1;
void CloseSocket(Socket s) {
    close(s);
}
bool WouldBlock() {
    return errno == EAGAIN || errno == EWOULDBLOCK;
}
void SetNonBlocking(Socket s) {
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
}
#endif

// Another player's real model, and where it was put in emulated memory.
struct Remote {
    UsumModel::Model model;
    u32 id = 0;
    std::array<s16, 256> byId{};     // a part's place in model.parts by its number, -1 none
    u32 pool = 0, poolSize = 0;      // FCRAM offset and size of our copy of their data
    int region = 0;                  // the kernel's memory region it was taken from
    bool installed = false;
    bool failed = false;
    void Index() {
        byId.fill(-1);
        for (size_t k = 0; k < model.parts.size(); k++) {
            byId[model.parts[k].id & 0xFF] = s16(k);
        }
    }
};

// Each copy made in FCRAM, freed once its model is no longer anyone's (FrameUpdate).
struct Pool {
    std::weak_ptr<Remote> owner;
    u32 offset = 0, size = 0, id = 0;
    int region = 0;
};

// Another player, as the emulation thread knows them.
struct Partner {
    bool known = false;
    u32 zone = 0;
    float x = 0, y = 0, z = 0;       // where the network says
    float shownX = 0, shownY = 0, shownZ = 0;
    float nameX = -1, nameY = -1;    // test lab: where the name was last drawn (-1: not)
    int dir = 0;                     // 0 front, 1 back, 2 left, 3 right
    int walk = 0;
    float yaw = 0;
    std::string name;
    u32 seenMs = 0;                  // when their last position came (a fast-forward runs many frames a second)

    // Their pose, played a little in the past (see ShowPose).
    std::deque<PoseSample> poseHistory;      // the last poses received, oldest first
    std::deque<s32> poseDelays;              // how late each one arrived (clock gap included)
    s32 poseDelay = 0;                       // the smallest of them
    std::vector<PoseDraw> pose;              // relative to their root
    float root[3][4] = {};                   // their root in the world
    u32 poseFrame = 0;                       // st.frame of their last pose
    u32 partsUsed = 0;                       // their parts already drawn this frame
    std::shared_ptr<Remote> remote;          // their real model, once received
    u32 modelFrame = 0;                      // st.frame when their model was last drawn
};

// What came from one seat, waiting for the emulation thread.
struct Inbox {
    Wire wire = {};
    bool wireFresh = false;
    std::vector<u8> pose;
    bool poseFresh = false;
    bool left = false;
    // Their model, piece by piece.
    u32 modelId = 0;
    std::vector<u8> modelBuf;
    std::vector<u8> modelHave;      // which pieces came (one byte per kilobyte)
    std::vector<u8> modelDone;      // the whole of it, for the emulation thread
    u32 modelDoneId = 0;
    bool modelFresh = false;
    std::map<u64, std::vector<u8>> blocks;   // every block received from them, by hash (emulation thread)
};

struct State {
    bool checked = false;
    bool usum = false;
    std::vector<std::pair<float, float>> ghosts;   // test lab: fake players, dx, dz from the player
    bool online = false;
    bool roulette = false;           // the roulette mod (POKECOOP_MODS)
    bool nuzlocke = false;           // the Soul Link and level cap mods (POKECOOP_MODS)
    std::string mode, code, codeFile, name;

    // The camera of this frame, in the game's own rows.
    float view[3][4] = {};
    // Where the hero's bones are given: the camera's space in the 7th generation, the world's
    // (an identity) in the 6th.
    float boneView[3][4] = {};
    float proj[4][4] = {};
    bool cameraThisFrame = false;
    struct Candidate {
        int count = 0;
        float view[3][4];
        float proj[4][4];
    };
    Candidate candidates[64];
    u32 posHeader = 0x30001B20;        // where the player object is found (the game's posHeader once known)
    bool posOk = false;
    bool cameraVerified = false;       // the hero's bones were seen where this camera puts the player
    int heroMoved = 0;                 // hero parts redrawn since the last status
    int heroMovedShown = 0;
    FILE* logFile = nullptr;
    int logLines = 0;
    std::string lastLog;
    int cameraAge = 1000;
    float ownX = 0, ownY = 0, ownZ = 0;
    u32 ownZone = 0;
    float ownYaw = 0;
    bool yawKnown = false;
    struct Mesh {
        u32 key = 0;
        u32 frame = 0;
    };
    Mesh heroMeshes[64];
    size_t nextMesh = 0;
    u32 drawIndex = 0;
    u32 lastHeroDraw = 0;
    bool rootDraw = false;
    bool heroDrawn = false;

    std::vector<u32> pixels;
    bool hasPixels = false;
    u32 frame = 0;

    std::mutex lock;       // what follows is shared with the network thread
    Wire out = {};
    bool outDirty = false;
    Inbox inbox[kSeats];
    bool linkUp = false;         // the host has a joiner, or the joiner is with its host
    int seat = 0;                // ours: the host is 0, a joiner learns its own
    std::string roomCode;
    std::string mailCode;                // a joiner: its mailbox's code, once the relay gave it
    std::vector<std::string> mailCodes;  // the host: the joiners' mailboxes
    std::string rescueOrigin, rescueSecret;  // fallback channel when host and joiners lose the relay together
    std::vector<u8> poseOut;     // the next pose to send
    bool poseDirty = false;
    std::vector<u8> soulOut;     // the Soul Link message to send
    bool soulDirty = false;
    std::deque<std::pair<int, std::vector<u8>>> soulIn;  // received (seat, message), for the emulation thread
    bool soulResend = false;     // someone joined: the Soul Link state again
    std::deque<std::vector<u8>> tradeOut;                    // the menu between two players: to send,
    std::deque<std::pair<int, std::vector<u8>>> tradeIn;     // and what came (seat, message)
    std::deque<PmdGti::KoShare::Event> koOut;                // Donjon Mystere 3DS : les K.O. faits ici,
    std::deque<PmdGti::KoShare::Event> koIn;                 // et ceux des autres

    // Emulation thread only.
    Partner partners[kSeats];
    std::vector<PoseDraw> capture;           // this frame's draws of the player's hero
    std::vector<u32> ownShapes;              // the vertex counts of the hero's last whole frame of draws
    std::deque<std::vector<u8>> ghostPoses;  // test lab: the player's last poses
    int heroDrawThisFrame = 0;               // which part of the hero is being drawn
    int currentPart = -1;                    // the number of the hero's part being drawn (real model)
    u32 currentVertices = 0;
    int poseParts = 0;                       // drawn with a player's own pose, for the log
    int poseBytes = 0;                       // the size of the last pose, for the log
    bool field = false;                      // this frame: the player stands on the field, on screen
    bool gameBusy = false;                   // this frame: a dialogue, the X menu or a map change (USUM)

    // The real model (usum_model.h).
    UsumModel::Model localModel;             // this player's hero, part by part
    std::vector<u32> partSeen;               // st.frame each part was last drawn
    std::map<u32, u32> signatureToId;        // a draw's signature: the part it is
    u32 nextId = 0;                          // the last number given to a part
    u32 localVersion = 0;                    // grows with each change of the parts
    u32 localChanged = 0;                    // st.frame of the last change
    u32 publishedVersion = 0;                // the version sent (or kept for the ghosts)
    u32 modelZone = 0xFFFFFFFF;              // where the parts were recorded
    u32 zoneChanged = 0;                     // st.frame the zone changed: the parts not seen again go
    std::set<u64> blocksSent;                // what the others have (until someone joins or asks)
    std::vector<Pool> pools;
    bool realModel = false;
    std::vector<u8> lastPose;                // the last pose made, for the model's rest pose
    std::shared_ptr<Remote> selfRemote;      // the lab's ghosts: this player's own model
    std::shared_ptr<Remote> fileRemote;      // the lab's ghosts: a model read from USUM_GHOST_MODEL
    std::string dumpPath;                    // USUM_MODEL_DUMP: the model written there once steady
    u32 dumpedVersion = 0;
    std::string modelNote;                   // test lab: sizes and state
    // Sent through the network thread (under the lock).
    std::vector<u8> modelOut;                // compressed
    u32 modelOutId = 0;
    size_t modelSent = 0;
    std::chrono::steady_clock::time_point lastModelPiece{};
    std::chrono::steady_clock::time_point modelStartAt{};   // a whole model again: each seat in its turn
    bool modelWhole = false;                 // someone joined or asked: send everything again
    bool modelAsk = false;                   // to send: a kModelAsk
    // Les Portes de l'Infini (pmd_gti.h), sous le verrou : la graine que l'hote annonce, celle recue.
    u32 gtiSeedOut = 0;
    u32 gtiCountOut = 0, gtiCountIn = 0;                     // entrees dans un donjon : les miennes, le plus grand compte des autres
    std::chrono::steady_clock::time_point gtiCountSent{};
    u32 gtiSeedIn = 0;
    std::chrono::steady_clock::time_point gtiSent{};
    size_t modelRate = 40000;                // bytes a second (USUM_MODEL_RATE)
};
State st;

// ---------------------------------------------------------------------------
// Network: a room through the relay, the host in the middle.
// ---------------------------------------------------------------------------

Socket Dial() {
    Socket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kNoSocket) {
        return kNoSocket;
    }
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(kRelayPort);
    inet_pton(AF_INET, kRelayHost, &a.sin_addr);
    // The lab only (never set for a player): POKECOOP_RELAY_ADDR=ip:port sends the room through a local
    // proxy that adds the latency and the cuts of a real Internet line.
    if (const char* lab = getenv("POKECOOP_RELAY_ADDR")) {
        const std::string v = lab;
        const size_t c = v.rfind(':');
        if (c != std::string::npos) {
            inet_pton(AF_INET, v.substr(0, c).c_str(), &a.sin_addr);
            a.sin_port = htons(static_cast<uint16_t>(atoi(v.c_str() + c + 1)));
        }
    }
    if (connect(s, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) != 0) {
        CloseSocket(s);
        return kNoSocket;
    }
    int yes = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&yes), sizeof(yes));
    return s;
}

// A blocking socket, or a non-blocking one with a few bytes (the relay's lines).
bool SendAll(Socket s, const char* data, int n) {
    int stalls = 0;
    while (n > 0) {
        const int r = send(s, data, n, 0);
        if (r > 0) {
            data += r;
            n -= r;
        } else if (r < 0 && WouldBlock() && ++stalls < 200) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        } else {
            return false;
        }
    }
    return true;
}

bool SendLine(Socket s, const std::string& line) {
    return SendAll(s, line.data(), int(line.size()));
}

bool Readable(Socket s, int ms) {
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(s, &rd);
    timeval tv{ms / 1000, (ms % 1000) * 1000};
    return select(int(s) + 1, &rd, nullptr, nullptr, &tv) > 0;
}

// One line of the relay's handshake, byte by byte: what follows it belongs to the stream.
bool ReadLine(Socket s, std::string& line, int ms) {
    line.clear();
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (!Readable(s, 200)) {
            continue;
        }
        char c;
        if (recv(s, &c, 1, 0) != 1) {
            return false;
        }
        if (c == '\n') {
            return true;
        }
        if (c != '\r' && line.size() < 200) {
            line += c;
        }
    }
    return false;
}

// The next line of a non-blocking socket, a byte at a time: 1 a line, 0 not yet, -1 gone.
int PollLine(Socket s, std::string& partial, std::string& line) {
    while (true) {
        char c;
        const int r = recv(s, &c, 1, 0);
        if (r == 1) {
            if (c == '\n') {
                line.swap(partial);
                partial.clear();
                return 1;
            }
            if (c != '\r' && partial.size() < 200) {
                partial += c;
            }
            continue;
        }
        return r < 0 && WouldBlock() ? 0 : -1;
    }
}

std::string SafeName(const std::string& name) {
    std::string n;
    for (char c : name) {
        n += (c == ' ' || static_cast<unsigned char>(c) < 0x20) ? '_' : c;
    }
    return n.empty() ? std::string("Joueur") : n;
}

// Milliseconds of the machine's steady clock: the pose carries the moment it was made.
u32 NowMs() {
    return u32(std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
                   .count());
}

u32 StampOf(const u8* pose) {
    return u32(pose[0]) | (u32(pose[1]) << 8) | (u32(pose[2]) << 16) | (u32(pose[3]) << 24);
}

// Test lab: the journey of each pose (the instances share the clock of one machine).
void NetLog(const char* what, u32 value, u32 extra) {
    static FILE* f = nullptr;
    static int lines = 0;
    static std::mutex logLock;
    const char* lab = getenv("AZAHAR_LAB");
    if (!lab || lines > 50000) {
        return;
    }
    std::lock_guard g(logLock);
    if (!f) {
        f = fopen((std::string(lab) + "/net.txt").c_str(), "w");
        if (!f) {
            return;
        }
    }
    fprintf(f, "%u %s %u %u\n", NowMs(), what, value, extra);
    if (++lines % 30 == 0) {
        fflush(f);
    }
}

void AppendFrame(std::string& out, u8 seat, u8 kind, const void* data, size_t size) {
    const char head[kFrameHead] = {'C', '7', char(seat), char(kind), char(size & 0xFF), char(size >> 8)};
    out.append(head, kFrameHead);
    if (size) {
        out.append(static_cast<const char*>(data), size);
    }
}

// One stream of frames, non-blocking once the relay has joined it.
struct Link {
    Socket s = kNoSocket;
    std::string rx, tx;

    bool Up() const {
        return s != kNoSocket;
    }
    void Shut() {
        if (s != kNoSocket) {
            CloseSocket(s);
        }
        s = kNoSocket;
        rx.clear();
        tx.clear();
    }
    // Reads what came: false when the stream is gone.
    bool Fill() {
        char buffer[1 << 15];
        while (true) {
            const int r = recv(s, buffer, int(sizeof(buffer)), 0);
            if (r > 0) {
                rx.append(buffer, size_t(r));
                if (rx.size() > (4u << 20)) {
                    return false;
                }
                continue;
            }
            return r < 0 && WouldBlock();
        }
    }
    // Sends what it can: false when the stream is gone, or so far behind it is as good as gone.
    bool Flush() {
        while (!tx.empty()) {
            const int r = send(s, tx.data(), int(std::min<size_t>(tx.size(), 1 << 16)), 0);
            if (r > 0) {
                tx.erase(0, size_t(r));
            } else if (r < 0 && WouldBlock()) {
                break;
            } else {
                return false;
            }
        }
        return tx.size() < (4u << 20);
    }
    // The next whole frame: 1 one, 0 none yet, -1 the stream makes no sense.
    int Next(u8& seat, u8& kind, std::string& data) {
        if (rx.size() < kFrameHead) {
            return 0;
        }
        if (rx[0] != 'C' || rx[1] != '7') {
            return -1;
        }
        const size_t size = u8(rx[4]) | (size_t(u8(rx[5])) << 8);
        if (rx.size() < kFrameHead + size) {
            return 0;
        }
        seat = u8(rx[2]);
        kind = u8(rx[3]);
        data.assign(rx, kFrameHead, size);
        rx.erase(0, kFrameHead + size);
        return 1;
    }
};

// What this player has to say now, as frames about `seat`; the pose apart, since a link already
// behind skips it (the next one comes a thirtieth of a second later).
std::string Collect(u8 seat, std::chrono::steady_clock::time_point& lastPos, std::string& pose) {
    std::string out;
    pose.clear();
    std::lock_guard g(st.lock);
    if (st.soulDirty) {
        if (!st.soulOut.empty() && st.soulOut.size() < 0x10000) {
            AppendFrame(out, seat, kSoul, st.soulOut.data(), st.soulOut.size());
        }
        st.soulOut.clear();
        st.soulDirty = false;
    }
    for (const std::vector<u8>& m : st.tradeOut) {
        if (m.size() < 0x10000) {
            AppendFrame(out, seat, kTrade, m.data(), m.size());
        }
    }
    st.tradeOut.clear();
    for (const PmdGti::KoShare::Event& e : st.koOut) {
        AppendFrame(out, seat, kPmdKo, &e, sizeof(e));
    }
    st.koOut.clear();
    const auto now = std::chrono::steady_clock::now();
    if (st.gtiCountOut && now - st.gtiCountSent > std::chrono::seconds(2)) {
        AppendFrame(out, seat, kGtiCount, &st.gtiCountOut, sizeof(st.gtiCountOut));
        st.gtiCountSent = now;
    }
    // Nothing before the player has been on the field once (the title screen).
    if (st.out.magic[0] == 'U' && (st.outDirty || now - lastPos > std::chrono::seconds(1))) {
        AppendFrame(out, seat, kPos, &st.out, sizeof(st.out));
        st.outDirty = false;
        lastPos = now;
    }
    if (st.poseDirty) {
        if (!st.poseOut.empty() && st.poseOut.size() < 0x10000) {
            AppendFrame(pose, seat, kPose, st.poseOut.data(), st.poseOut.size());
            NetLog("tx", NowMs() - StampOf(st.poseOut.data()), 0);
        }
        st.poseOut.clear();
        st.poseDirty = false;
    }
    if (st.gtiSeedOut && now - st.gtiSent > std::chrono::seconds(1)) {
        AppendFrame(out, seat, kGtiSeed, &st.gtiSeedOut, sizeof(st.gtiSeedOut));
        st.gtiSent = now;
    }
    if (st.modelAsk) {
        AppendFrame(out, seat, kModelAsk, nullptr, 0);
        st.modelAsk = false;
    }
    // The real model, a piece at a time: the relay limits each player's rate.
    constexpr size_t kPiece = 4096;
    const auto every = std::chrono::microseconds(1000000ull * kPiece / std::max<size_t>(st.modelRate, 1024));
    if (st.modelSent < st.modelOut.size() && now - st.lastModelPiece >= every && now >= st.modelStartAt) {
        const size_t n = std::min(kPiece, st.modelOut.size() - st.modelSent);
        std::vector<u8> piece(12 + n);
        const u32 head[3] = {st.modelOutId, u32(st.modelOut.size()), u32(st.modelSent)};
        memcpy(piece.data(), head, 12);
        memcpy(piece.data() + 12, st.modelOut.data() + st.modelSent, n);
        AppendFrame(out, seat, kModel, piece.data(), piece.size());
        st.modelSent += n;
        st.lastModelPiece = now;
    }
    return out;
}

// A frame about another player, for the emulation thread.
void Deliver(int seat, u8 kind, const std::string& data) {
    if (seat < 0 || seat >= kSeats) {
        return;
    }
    std::lock_guard g(st.lock);
    Inbox& in = st.inbox[seat];
    switch (kind) {
    case kPos:
        if (data.size() == sizeof(Wire)) {
            memcpy(&in.wire, data.data(), sizeof(Wire));
            in.wireFresh = true;
        }
        break;
    case kPose:
        if (data.size() >= 4) {
            NetLog("rx", NowMs() - StampOf(reinterpret_cast<const u8*>(data.data())), u32(seat));
        }
        in.pose.assign(data.begin(), data.end());
        in.poseFresh = true;
        break;
    case kSoul:
        if (st.soulIn.size() < 64) {
            st.soulIn.emplace_back(seat, std::vector<u8>(data.begin(), data.end()));
        }
        break;
    case kTrade:
        if (st.tradeIn.size() < 64) {
            st.tradeIn.emplace_back(seat, std::vector<u8>(data.begin(), data.end()));
        }
        break;
    case kModel: {
        u32 head[3];
        if (data.size() <= 12) {
            break;
        }
        memcpy(head, data.data(), 12);
        const u32 id = head[0], total = head[1], offset = head[2];
        const size_t n = data.size() - 12;
        if (total == 0 || total > (8u << 20) || offset + n > total) {
            break;
        }
        if (in.modelId != id || in.modelBuf.size() != total) {
            in.modelId = id;
            in.modelBuf.assign(total, 0);
            in.modelHave.assign((total + 4095) / 4096, 0);
        }
        memcpy(in.modelBuf.data() + offset, data.data() + 12, n);
        in.modelHave[offset / 4096] = 1;
        if (std::all_of(in.modelHave.begin(), in.modelHave.end(), [](u8 b) { return b != 0; })) {
            in.modelDone.swap(in.modelBuf);
            in.modelDoneId = id;
            in.modelFresh = true;
            in.modelBuf.clear();
            in.modelHave.clear();
            in.modelId = 0;
        }
        break;
    }
    case kPmdKo:
        if (data.size() == sizeof(PmdGti::KoShare::Event) && st.koIn.size() < 256) {
            PmdGti::KoShare::Event e;
            memcpy(&e, data.data(), sizeof(e));
            st.koIn.push_back(e);
        }
        break;
    case kGtiCount:
        if (data.size() == sizeof(u32)) {
            u32 n = 0;
            memcpy(&n, data.data(), sizeof(u32));
            st.gtiCountIn = std::max(st.gtiCountIn, n);
        }
        break;
    case kGtiSeed:
        if (seat == 0 && data.size() == sizeof(u32)) {   // seule celle de l'hote compte
            memcpy(&st.gtiSeedIn, data.data(), sizeof(u32));
        }
        break;
    case kLeft:
        in = Inbox();
        in.left = true;
        break;
    case kJoined:
    case kModelAsk:
        if (kind == kJoined) {
            st.soulResend = true;
        }
        // The newcomer (or someone who missed blocks) needs the model whole: each seat waits its
        // turn so that the models of a full room do not all go through the host at once.
        st.modelWhole = true;
        st.modelStartAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500 * st.seat);
        break;
    default:
        break;
    }
}

// Everyone else is gone.
void ForgetAll() {
    std::lock_guard g(st.lock);
    st.linkUp = false;
    for (Inbox& in : st.inbox) {
        in = Inbox();
        in.left = true;
    }
    st.soulIn.clear();
    st.tradeIn.clear();
    st.tradeOut.clear();
}

void WriteCodeFile(const std::string& code) {
    if (FILE* f = fopen(st.codeFile.c_str(), "w")) {
        fputs(code.c_str(), f);
        fclose(f);
    }
}

void PostCode(const std::string& code);

void RunHost() {
    Socket control = Dial();
    if (control == kNoSocket) {
        return;
    }
    std::string line;
    SendLine(control, "PMRELAY1 HOST " + std::to_string(kWireVersion) + " " + SafeName(st.name) + "\n");
    if (!ReadLine(control, line, 20000) || line.rfind("OK ", 0) != 0) {
        CloseSocket(control);
        return;
    }
    const std::string code = line.substr(3);
    {
        std::lock_guard g(st.lock);
        st.roomCode = code;
        st.seat = 0;
    }
    WriteCodeFile(code);
    PostCode(code);
    {
        std::string origin, secret;
        {
            std::lock_guard g(st.lock);
            if (st.rescueSecret.empty()) {
                st.rescueSecret = CoopRescue::newSecret();
                st.rescueOrigin = code;
            }
            origin = st.rescueOrigin;
            secret = st.rescueSecret;
        }
        if (code != origin) {
            std::thread([origin, secret, code]() {
                for (int i = 0; i < 6; ++i) {
                    if (CoopRescue::put(origin, secret, code)) {
                        return;
                    }
                    std::this_thread::sleep_for(std::chrono::seconds(5));
                }
            }).detach();
        }
    }
    SetNonBlocking(control);
    struct Pending {
        Socket s;
        std::string partial;
        std::chrono::steady_clock::time_point until;
    };
    std::vector<Pending> pending;
    Link peers[kSeats];        // seats 1 to 7
    std::string controlPartial;
    auto lastPos = std::chrono::steady_clock::now() - std::chrono::seconds(2);
    auto lastControl = std::chrono::steady_clock::now();

    const auto drop = [&](int seat) {
        peers[seat].Shut();
        std::string left;
        AppendFrame(left, u8(seat), kLeft, nullptr, 0);
        for (int o = 1; o < kSeats; ++o) {
            if (peers[o].Up()) {
                peers[o].tx += left;
            }
        }
        Deliver(seat, kLeft, std::string());
    };

    // A pose is dropped for a link with this much still to send: it would only arrive late.
    constexpr size_t kBehind = 64 * 1024;
    bool alive = true;
    std::string pose;
    while (alive) {
        const std::string mine = Collect(0, lastPos, pose);
        bool any = false;
        for (int s = 1; s < kSeats; ++s) {
            if (peers[s].Up()) {
                peers[s].tx += mine;
                if (peers[s].tx.size() < kBehind) {
                    peers[s].tx += pose;
                }
                any = true;
            }
        }
        {
            std::lock_guard g(st.lock);
            st.linkUp = any;
        }

        fd_set rd, wr;
        FD_ZERO(&rd);
        FD_ZERO(&wr);
        FD_SET(control, &rd);
        int top = int(control);
        for (const Pending& p : pending) {
            FD_SET(p.s, &rd);
            top = std::max(top, int(p.s));
        }
        for (int s = 1; s < kSeats; ++s) {
            if (peers[s].Up()) {
                FD_SET(peers[s].s, &rd);
                if (!peers[s].tx.empty()) {
                    FD_SET(peers[s].s, &wr);
                }
                top = std::max(top, int(peers[s].s));
            }
        }
        // Short: a pose made by the game leaves within 2 ms instead of waiting up to a frame.
        timeval tv{0, 2000};
        select(top + 1, &rd, &wr, nullptr, &tv);
        const auto now = std::chrono::steady_clock::now();

        // The relay: "PING", and "JOIN <ticket>" when someone asks for the room.
        if (FD_ISSET(control, &rd)) {
            int got;
            while ((got = PollLine(control, controlPartial, line)) == 1) {
                lastControl = now;
                if (line.rfind("PING", 0) == 0) {
                    SendLine(control, "PONG\n");
                } else if (line.rfind("JOIN ", 0) == 0) {
                    Socket s = Dial();
                    if (s == kNoSocket) {
                        continue;
                    }
                    SendLine(s, "PMRELAY1 ACCEPT " + code + " " + line.substr(5) + "\n");
                    SetNonBlocking(s);
                    pending.push_back({s, std::string(), now + std::chrono::seconds(20)});
                }
            }
            if (got < 0) {
                alive = false;
            }
        }
        // The relay never stays quiet that long: it pings every few seconds.
        if (now - lastControl > std::chrono::seconds(120)) {
            alive = false;
        }

        // The accepted connections: the relay's "OK", then they are players.
        for (size_t i = 0; i < pending.size();) {
            Pending& p = pending[i];
            const int got = FD_ISSET(p.s, &rd) ? PollLine(p.s, p.partial, line) : 0;
            const bool done = got != 0 || now > p.until;
            if (got == 1 && line.rfind("OK", 0) == 0) {
                int seat = 0;
                for (int s = 1; s < kSeats && !seat; ++s) {
                    if (!peers[s].Up()) {
                        seat = s;
                    }
                }
                if (seat) {
                    peers[seat].s = p.s;
                    p.s = kNoSocket;
                    const u8 you = u8(seat);
                    AppendFrame(peers[seat].tx, 0, kWelcome, &you, 1);
                    {
                        std::string key;
                        {
                            std::lock_guard g(st.lock);
                            key = st.rescueOrigin + ":" + st.rescueSecret;
                        }
                        AppendFrame(peers[seat].tx, 0, kRescue, key.data(), key.size());
                    }
                    std::string joined;
                    AppendFrame(joined, u8(seat), kJoined, nullptr, 0);
                    for (int o = 1; o < kSeats; ++o) {
                        if (o != seat && peers[o].Up()) {
                            peers[o].tx += joined;
                        }
                    }
                    Deliver(seat, kJoined, std::string());   // ours again too
                }
            }
            if (done) {
                if (p.s != kNoSocket) {
                    CloseSocket(p.s);       // gone, refused, or no seat left: the room is full
                }
                pending.erase(pending.begin() + long(i));
            } else {
                ++i;
            }
        }

        // The players: what each one says goes to the others, tagged with its seat.
        for (int s = 1; s < kSeats; ++s) {
            Link& l = peers[s];
            if (!l.Up()) {
                continue;
            }
            bool ok = !FD_ISSET(l.s, &rd) || l.Fill();
            u8 seat = 0, kind = 0;
            std::string data;
            int got = 0;
            while (ok && (got = l.Next(seat, kind, data)) == 1) {
                if (kind == kMail && !data.empty() && data.size() <= 12) {
                    std::lock_guard g(st.lock);
                    if (std::find(st.mailCodes.begin(), st.mailCodes.end(), data) == st.mailCodes.end()) {
                        st.mailCodes.push_back(data);
                        if (st.mailCodes.size() > 16) {
                            st.mailCodes.erase(st.mailCodes.begin());
                        }
                    }
                    continue;
                }
                if (kind != kPos && kind != kPose && kind != kSoul && kind != kTrade && kind != kModel && kind != kModelAsk &&
                    kind != kPmdKo && kind != kGtiCount) {
                    continue;
                }
                std::string frame;
                AppendFrame(frame, u8(s), kind, data.data(), data.size());
                for (int o = 1; o < kSeats; ++o) {
                    if (o != s && peers[o].Up() && (kind != kPose || peers[o].tx.size() < kBehind)) {
                        peers[o].tx += frame;
                    }
                }
                Deliver(s, kind, data);
            }
            if (ok && got < 0) {
                ok = false;
            }
            if (!ok) {
                drop(s);
            }
        }
        for (int s = 1; s < kSeats; ++s) {
            if (peers[s].Up() && !peers[s].Flush()) {
                drop(s);
            }
        }
    }
    for (Pending& p : pending) {
        CloseSocket(p.s);
    }
    for (Link& l : peers) {
        l.Shut();
    }
    CloseSocket(control);
    ForgetAll();
}

void RunJoin() {
    Socket s = Dial();
    if (s == kNoSocket) {
        return;
    }
    std::string room;
    {
        std::lock_guard g(st.lock);
        room = st.code;
    }
    SendLine(s, "PMRELAY1 JOIN " + room + " " + std::to_string(kWireVersion) + " " + SafeName(st.name) + "\n");
    std::string line;
    if (!ReadLine(s, line, 20000) || line.rfind("OK", 0) != 0) {
        if (line.rfind("ERR NOROOM", 0) == 0) {
            CoopNotice::roomMissing();   // a first try with an unknown code: the banner says so
        }
        CloseSocket(s);
        return;
    }
    CoopNotice::linked();
    SetNonBlocking(s);
    Link host;
    host.s = s;
    {
        std::lock_guard g(st.lock);
        st.linkUp = true;
        st.soulResend = true;
        st.modelWhole = true;
    }
    auto lastPos = std::chrono::steady_clock::now() - std::chrono::seconds(2);
    std::string pose, mailSent;
    while (true) {
        {
            std::string mail;
            {
                std::lock_guard g(st.lock);
                mail = st.mailCode;
            }
            if (!mail.empty() && mail != mailSent) {
                AppendFrame(host.tx, 0, kMail, mail.data(), mail.size());
                mailSent = mail;
            }
        }
        host.tx += Collect(0xFF, lastPos, pose);
        if (host.tx.size() < 64 * 1024) {
            host.tx += pose;
        }
        fd_set rd, wr;
        FD_ZERO(&rd);
        FD_ZERO(&wr);
        FD_SET(host.s, &rd);
        if (!host.tx.empty()) {
            FD_SET(host.s, &wr);
        }
        timeval tv{0, 2000};
        select(int(host.s) + 1, &rd, &wr, nullptr, &tv);
        if (FD_ISSET(host.s, &rd) && !host.Fill()) {
            break;
        }
        u8 seat = 0, kind = 0;
        std::string data;
        int got = 0;
        while ((got = host.Next(seat, kind, data)) == 1) {
            if (kind == kWelcome && data.size() == 1) {
                std::lock_guard g(st.lock);
                st.seat = u8(data[0]);
            } else if (kind == kRescue && data.size() > 33 && data[data.size() - 33] == ':') {
                std::lock_guard g(st.lock);
                st.rescueOrigin = data.substr(0, data.size() - 33);
                st.rescueSecret = data.substr(data.size() - 32);
            } else {
                Deliver(seat, kind, data);
            }
        }
        if (got < 0 || !host.Flush()) {
            break;
        }
    }
    host.Shut();
    ForgetAll();
}

// A room code as the relay makes them: letters and digits.
bool RoomCodeOk(const std::string& c) {
    if (c.empty() || c.size() > 12) {
        return false;
    }
    for (char ch : c) {
        if (!isalnum(static_cast<unsigned char>(ch))) {
            return false;
        }
    }
    return true;
}

// The host, with a new room code: to every joiner's mailbox, each in its own short thread (a mailbox
// gone with its joiner costs its own wait, not the room's).  A busy relay is tried again.
void PostCode(const std::string& code) {
    std::vector<std::string> boxes;
    {
        std::lock_guard g(st.lock);
        boxes = st.mailCodes;
    }
    for (const std::string& box : boxes) {
        std::thread([box, code]() {
            for (int attempt = 0; attempt < 8; ++attempt) {
                if (attempt) {
                    std::this_thread::sleep_for(std::chrono::seconds(6));
                }
                Socket s = Dial();
                if (s == kNoSocket) {
                    continue;
                }
                std::string line;
                SendLine(s, "PMRELAY1 JOIN " + box + " " + std::to_string(kWireVersion) + " " + SafeName(st.name) + "\n");
                bool told = false;
                if (ReadLine(s, line, 20000) && line.rfind("OK", 0) == 0) {
                    SendLine(s, "PMCOOP NEWCODE " + code + "\n");
                    ReadLine(s, line, 3000);            // the mailbox closes once it has read it
                    told = true;
                }
                CloseSocket(s);
                if (told || line.rfind("ERR NOROOM", 0) == 0) {
                    return;
                }
            }
        }).detach();
    }
}

// A joiner's mailbox: a room of its own on the relay, for the host's new code after the host lost
// the relay.  Kept up as long as the game runs, made again when the relay drops it.
void MailboxThread() {
    while (true) {
        Socket control = Dial();
        std::string line;
        if (control != kNoSocket &&
            SendLine(control, "PMRELAY1 HOST " + std::to_string(kWireVersion) + " " + SafeName(st.name) + "\n") &&
            ReadLine(control, line, 20000) && line.rfind("OK ", 0) == 0 && RoomCodeOk(line.substr(3))) {
            const std::string box = line.substr(3);
            {
                std::lock_guard g(st.lock);
                st.mailCode = box;
            }
            auto lastControl = std::chrono::steady_clock::now();
            while (std::chrono::steady_clock::now() - lastControl < std::chrono::seconds(120)) {
                if (!Readable(control, 1000)) {
                    continue;
                }
                if (!ReadLine(control, line, 5000)) {
                    break;
                }
                lastControl = std::chrono::steady_clock::now();
                if (line.rfind("PING", 0) == 0) {
                    SendLine(control, "PONG\n");
                } else if (line.rfind("JOIN ", 0) == 0) {
                    Socket s = Dial();
                    if (s == kNoSocket) {
                        continue;
                    }
                    std::string got;
                    if (SendLine(s, "PMRELAY1 ACCEPT " + box + " " + line.substr(5) + "\n") && ReadLine(s, got, 20000) &&
                        got.rfind("OK", 0) == 0 && ReadLine(s, got, 10000) && got.rfind("PMCOOP NEWCODE ", 0) == 0) {
                        const std::string code = got.substr(15);
                        if (RoomCodeOk(code)) {
                            std::lock_guard g(st.lock);
                            st.code = code;
                        }
                    }
                    CloseSocket(s);
                }
            }
        }
        if (control != kNoSocket) {
            CloseSocket(control);
        }
        {
            std::lock_guard g(st.lock);
            st.mailCode.clear();
        }
        std::this_thread::sleep_for(std::chrono::seconds(6));
    }
}

void NetworkThread() {
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#else
    signal(SIGPIPE, SIG_IGN);
#endif
    while (true) {
        if (st.mode == "host") {
            RunHost();
        } else {
            RunJoin();
            // No room found: the host may be back under a new code that only the project's server knows.
            std::string origin, secret, have;
            {
                std::lock_guard g(st.lock);
                origin = st.rescueOrigin;
                secret = st.rescueSecret;
                have = st.code;
            }
            if (!secret.empty()) {
                const std::string fresh = CoopRescue::get(origin, secret);
                if (!fresh.empty() && fresh != have) {
                    std::lock_guard g(st.lock);
                    st.code = fresh;
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::seconds(CoopNotice::retrySeconds(6))); // the relay's floor is 5 s
    }
}

// ---------------------------------------------------------------------------
// Drawing, in software on an image the renderer lays over the top screen
// ---------------------------------------------------------------------------

constexpr u32 Rgba(u32 r, u32 g, u32 b, u32 a = 255) {
    return r | (g << 8) | (b << 16) | (a << 24);
}

// The partner: a small character looking like the game's hero.
//   . none, k outline, s skin, h hair, c cap, t top, w shorts, l legs, r shoes
const char* const kFront[] = {
    "....kkkkkk....", "...kccccccK...", "..kccccccccK..", "..kcwwwwwwcK..", ".kkkkkkkkkkkk.",
    "..khhsssshhk..", "..khskssksHk..", "..ksssssssSk..", "...ksssssSk...", "....kssssk....",
    "...kttttttk...", "..kstttttttsk.", "..kstttttttsk.", "..kstttttttsk.", "..ks.kttttk.sk",
    "..k..kttttk..k", "....kwwwwwwk..", "....kwwwwwwk..", "....kwwkwwwk..", "....kwwkwwwk..",
    "....kllkkllk..", "....kllkkllk..", "....kllkkllk..", "....krrkkrrk..", "....krrkkrrk..",
    "....kkkkkkkk..",
};
const char* const kBack[] = {
    "....kkkkkk....", "...kccccccK...", "..kccccccccK..", "..kccccccccK..", ".kkkkkkkkkkkk.",
    "..khhhhhhhhk..", "..khhhhhhhhk..", "..khhhhhhhhk..", "...khhhhhhk...", "....kssssk....",
    "...kttttttk...", "..kstttttttsk.", "..kstttttttsk.", "..kstttttttsk.", "..ks.kttttk.sk",
    "..k..kttttk..k", "....kwwwwwwk..", "....kwwwwwwk..", "....kwwkwwwk..", "....kwwkwwwk..",
    "....kllkkllk..", "....kllkkllk..", "....kllkkllk..", "....krrkkrrk..", "....krrkkrrk..",
    "....kkkkkkkk..",
};
const char* const kSide[] = {
    "....kkkkkk....", "...kccccccK...", "..kccccccccK..", "..kccccccwwK..", "..kkkkkkkkkkkk",
    "..khhhsssssk..", "..khhhsskssk..", "..khhhssssSk..", "...khhsssSk...", "....kssssk....",
    "....kttttk....", "...ktttttk....", "...ktttstk....", "...ktttstk....", "...ktttstk....",
    "...ktttttk....", "...kwwwwwk....", "...kwwwwwk....", "...kwwwwwk....", "...kwwwwwk....",
    "....kllllk....", "....kllllk....", "....kllllk....", "....krrrrrk...", "....krrrrrk...",
    "....kkkkkkk...",
};
constexpr int kSpriteWidth = 14;
constexpr int kSpriteHeight = 26;

u32 SpriteColor(char c) {
    switch (c) {
    case 'k':
    case 'K':
        return Rgba(32, 28, 34);
    case 's':
    case 'S':
        return Rgba(244, 196, 160);
    case 'H':
    case 'h':
        return Rgba(120, 76, 44);
    case 'c':
        return Rgba(206, 58, 52);
    case 't':
        return Rgba(64, 132, 214);
    case 'w':
        return Rgba(240, 240, 240);
    case 'l':
        return Rgba(48, 48, 60);
    case 'r':
        return Rgba(214, 62, 52);
    default:
        return 0;
    }
}

void Plot(int x, int y, u32 c) {
    if (x >= 0 && x < kOverlayWidth && y >= 0 && y < kOverlayHeight) {
        st.pixels[y * kOverlayWidth + x] = c;
    }
}

const char kChars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-.!?%+/:";
const u16 kGlyphs[] = {
    0x2BED, 0x6BAE, 0x3923, 0x6B6E, 0x79A7, 0x79A4, 0x396B, 0x5BED, 0x7497, 0x126A, 0x5BAD,
    0x4927, 0x5FED, 0x6B6D, 0x2B6A, 0x6BA4, 0x2B51, 0x6BAD, 0x388E, 0x7492, 0x5B6F, 0x5B6A,
    0x5BFD, 0x5AAD, 0x5A92, 0x72A7, 0x7B6F, 0x2C97, 0x62A7, 0x628E, 0x5BC9, 0x798E, 0x39EF,
    0x7292, 0x7BEF, 0x7BCE, 0x01C0, 0x0002, 0x2482, 0x6282, 0x52A5, 0x05D0, 0x12A4, 0x0410,
};

void DrawText(int x, int y, const std::string& text, u32 color) {
    for (int pass = 0; pass < 2; pass++) {
        for (size_t i = 0; i < text.size(); i++) {
            const char up = char(toupper(static_cast<unsigned char>(text[i])));
            const char* hit = up ? strchr(kChars, up) : nullptr;
            if (!hit) {
                continue;
            }
            const u16 bits = kGlyphs[hit - kChars];
            const int gx = x + int(i) * 4;
            for (int row = 0; row < 5; row++) {
                for (int col = 0; col < 3; col++) {
                    if (!((bits >> (14 - (row * 3 + col))) & 1)) {
                        continue;
                    }
                    if (pass == 1) {
                        Plot(gx + col, y + row, color);
                    } else {
                        for (int dy = -1; dy <= 1; dy++) {
                            for (int dx = -1; dx <= 1; dx++) {
                                Plot(gx + col + dx, y + row + dy, Rgba(0, 0, 0));
                            }
                        }
                    }
                }
            }
        }
    }
}

// Where a world point falls on the 400 x 240 screen.
bool Project(float x, float y, float z, float& sx, float& sy, float& w) {
    const float vx = st.view[0][0] * x + st.view[0][1] * y + st.view[0][2] * z + st.view[0][3];
    const float vy = st.view[1][0] * x + st.view[1][1] * y + st.view[1][2] * z + st.view[1][3];
    const float vz = st.view[2][0] * x + st.view[2][1] * y + st.view[2][2] * z + st.view[2][3];
    const float cx = st.proj[0][0] * vx + st.proj[0][1] * vy + st.proj[0][2] * vz + st.proj[0][3];
    const float cy = st.proj[1][0] * vx + st.proj[1][1] * vy + st.proj[1][2] * vz + st.proj[1][3];
    w = st.proj[3][0] * vx + st.proj[3][1] * vy + st.proj[3][2] * vz + st.proj[3][3];
    if (w < 1.0f) {
        return false;
    }
    // The 3DS's screen lies on its side: the clip X axis runs along the short edge.
    sx = 200.0f - 200.0f * cy / w;
    sy = 120.0f - 120.0f * cx / w;
    return true;
}

void DrawPartner(const Partner& p) {
    float fx, fy, fw, hx, hy, hw;
    const float kHeight = 158.0f * gUnit; // the hero's height, in the world's units
    if (!Project(p.shownX, p.shownY, p.shownZ, fx, fy, fw) ||
        !Project(p.shownX, p.shownY + kHeight, p.shownZ, hx, hy, hw)) {
        return;
    }
    const float h = fy - hy;
    if (h < 4.0f || h > 480.0f) {
        return;
    }
    const float scale = h / float(kSpriteHeight);
    const int width = std::max(1, int(kSpriteWidth * scale));
    const int height = std::max(1, int(kSpriteHeight * scale));
    const int left = int(fx) - width / 2;
    const int top = int(fy) - height;
    const char* const* sprite = p.dir == 1 ? kBack : (p.dir == 0 ? kFront : kSide);
    const bool mirror = p.dir == 2;
    const bool step = (p.walk / 6) % 2 != 0;
    // A shadow on the ground.
    for (int y = -3; y <= 3; y++) {
        for (int x = -width / 2; x <= width / 2; x++) {
            const float e = float(x * x) / std::max(1.0f, float(width * width) / 4.0f) +
                            float(y * y) / 9.0f;
            if (e < 1.0f) {
                Plot(int(fx) + x, int(fy) + y, Rgba(0, 0, 0, 90));
            }
        }
    }
    for (int y = 0; y < height; y++) {
        const int sy = std::min(kSpriteHeight - 1, y * kSpriteHeight / height);
        for (int x = 0; x < width; x++) {
            int sx = std::min(kSpriteWidth - 1, x * kSpriteWidth / width);
            if (mirror) {
                sx = kSpriteWidth - 1 - sx;
            }
            char c = sprite[sy][sx];
            if (step && sy >= 20) { // the legs alternate while walking
                if (sx < 7) {
                    c = sy >= 25 ? '.' : sprite[sy + 1][sx];
                }
            }
            if (const u32 color = SpriteColor(c)) {
                Plot(left + x, top + y, color);
            }
        }
    }
    const int nameWidth = int(p.name.size()) * 4;
    DrawText(int(fx) - nameWidth / 2, top - 8, p.name, Rgba(255, 255, 255));
}

// Close enough to be seen: the same zone, or a neighbouring one a few steps away.
bool SameArea(const Partner& p, u32 zone, float x, float z) {
    if (p.zone == zone) {
        return true;
    }
    if (gGen7->worldBones) {
        return false;   // 6th generation: a town is one map, another floor or house another
    }
    // Two houses can share coordinates (their floor is at about 5): only outdoors, where the
    // whole island has one set of coordinates, does being close mean being together.
    const bool outdoors = std::fabs(p.y - 5.0f) > 1.0f && std::fabs(st.ownY - 5.0f) > 1.0f;
    return outdoors && std::fabs(p.x - x) < 1200.0f && std::fabs(p.z - z) < 1200.0f;
}

// What the mod sees, one line each time it changes: enough to tell what fails on a real game.
void WriteLog(bool posOk, bool field, u32 zone, float x, float y, float z) {
    if (st.frame % 30 != 0) {
        return;
    }
    if (!st.logFile) {
        const char* path = getenv("POKECOOP_3DS_LOG");
        if (!path) {
            return;
        }
        st.logFile = fopen(path, "w");
        if (!st.logFile) {
            return;
        }
    }
    st.heroMovedShown = st.heroMoved;
    st.heroMoved = 0;
    bool linkUp;
    {
        std::lock_guard g(st.lock);
        linkUp = st.linkUp;
    }
    int known = 0, nearby = 0;
    std::string where;
    for (int s = 0; s < kSeats; s++) {
        const Partner& p = st.partners[s];
        if (!p.known) {
            continue;
        }
        known++;
        nearby += SameArea(p, zone, x, z) ? 1 : 0;
        char one[80];
        snprintf(one, sizeof(one), " p%d=%u:%.0f,%.0f,%.0f", s, p.zone, p.x, p.y, p.z);
        where += one;
    }
    char state[200];
    snprintf(state, sizeof(state), "pos=%d adr=%08x camera=%d verifiee=%d terrain=%d lien=%d potes=%d proches=%d zone=%u heros=%d pose=%d",
             posOk, st.posHeader, st.cameraAge <= 3, st.cameraVerified, field, linkUp, known, nearby, zone,
             st.heroMovedShown > 0, st.poseParts > 0);
    st.poseParts = 0;
    if (state == st.lastLog || st.logLines > 5000) {
        return;
    }
    st.lastLog = state;
    st.logLines++;
    fprintf(st.logFile, "%u %s moi=%.0f,%.0f,%.0f%s\n", st.frame, state, x, y, z, where.c_str());
    fflush(st.logFile);
}

float Lerp(float from, float to, float t) {
    return from + (to - from) * t;
}

void CheckEnvironment() {
    st.checked = true;
    // USUM_GHOST=dx,dz[;dx,dz...]: fake players next to the player, each one a little later than the last.
    if (const char* g = getenv("USUM_GHOST")) {
        std::string list(g);
        size_t at = 0;
        while (at <= list.size() && st.ghosts.size() < size_t(kSeats - 1)) {
            const size_t end = std::min(list.find(';', at), list.size());
            float dx = 0, dz = 0;
            if (sscanf(list.substr(at, end - at).c_str(), "%f,%f", &dx, &dz) == 2) {
                st.ghosts.emplace_back(dx, dz);
            }
            at = end + 1;
        }
    }
    // The real model (prototype).  USUM_GHOST_MODEL=<file>: the ghosts wear that model (written by
    // another instance with USUM_MODEL_DUMP=<file>); USUM_MODEL_RATE=<bytes a second> to send it.
    if (const char* v = getenv("USUM_MODEL_DUMP")) {
        st.dumpPath = v;
    }
    if (const char* v = getenv("USUM_MODEL_RATE")) {
        st.modelRate = std::max<size_t>(size_t(atol(v)), 1024);
    }
    if (const char* v = getenv("USUM_GHOST_MODEL")) {
        if (FILE* f = fopen(v, "rb")) {
            std::vector<u8> packed;
            u8 buffer[65536];
            size_t n;
            while ((n = fread(buffer, 1, sizeof(buffer), f)) > 0) {
                packed.insert(packed.end(), buffer, buffer + n);
            }
            fclose(f);
            auto r = std::make_shared<Remote>();
            if (UsumModel::Deserialize(Common::Compression::DecompressDataZSTD(packed), r->model)) {
                r->id = u32(UsumModel::Hash(packed.data(), packed.size()));
                r->Index();
                st.fileRemote = r;
            }
        }
    }
    const char* mode = getenv("POKECOOP_3DS_MODE");
    if (mode && (!strcmp(mode, "host") || !strcmp(mode, "join"))) {
        st.mode = mode;
        if (const char* v = getenv("POKECOOP_3DS_CODE")) {
            st.code = v;
        }
        if (const char* v = getenv("POKECOOP_3DS_CODEFILE")) {
            st.codeFile = v;
        }
        if (const char* v = getenv("POKECOOP_3DS_NAME")) {
            st.name = v;
        }
        st.online = true;
        std::thread(NetworkThread).detach();
        if (st.mode != "host") {
            std::thread(MailboxThread).detach();
        }
    }
    if (const char* mods = getenv("POKECOOP_MODS")) {
        // The casino: the roulette (Select) and the blackjack (Start).
        st.roulette = strstr(mods, "roulette") != nullptr || strstr(mods, "blackjack") != nullptr;
        st.nuzlocke = strstr(mods, "soullink") != nullptr || strstr(mods, "plafond") != nullptr;
    }
    // The money asked for in the launcher: given by the casino.
    if (const char* gift = getenv("POKECOOP_MONEY_ADD"); gift && *gift) {
        st.roulette = true;
    }
    if (!st.ghosts.empty() || st.online || st.roulette || st.nuzlocke) {
        st.pixels.assign(kOverlayWidth * kOverlayHeight, 0);
    }
}

// ---------------------------------------------------------------------------
// The partner's pose
// ---------------------------------------------------------------------------

// Affine 3x4 matrices: a 3x3 part and a translation.
void Multiply(const float a[3][4], const float b[3][4], float out[3][4]) {
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 4; j++) {
            out[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j] + (j == 3 ? a[i][3] : 0.0f);
        }
    }
}

bool Invert(const float m[3][4], float out[3][4]) {
    const float a = m[0][0], b = m[0][1], c = m[0][2], d = m[1][0], e = m[1][1], f = m[1][2], g = m[2][0],
                h = m[2][1], i = m[2][2];
    const float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (std::fabs(det) < 1e-6f) {
        return false;
    }
    const float k = 1.0f / det;
    const float r[3][3] = {{(e * i - f * h) * k, (c * h - b * i) * k, (b * f - c * e) * k},
                           {(f * g - d * i) * k, (a * i - c * g) * k, (c * d - a * f) * k},
                           {(d * h - e * g) * k, (b * g - a * h) * k, (a * e - b * d) * k}};
    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 3; col++) {
            out[row][col] = r[row][col];
        }
        out[row][3] = -(r[row][0] * m[0][3] + r[row][1] * m[1][3] + r[row][2] * m[2][3]);
    }
    return true;
}

void PutU32(std::vector<u8>& v, u32 x) {
    for (int i = 0; i < 4; i++) {
        v.push_back(u8(x >> (8 * i)));
    }
}

void PutFloat(std::vector<u8>& v, float f) {
    u32 x;
    memcpy(&x, &f, 4);
    PutU32(v, x);
}

void PutShort(std::vector<u8>& v, float f, float scale) {
    const long q = std::lround(std::clamp(f * scale, -32767.0f, 32767.0f));
    const u16 x = u16(s16(q));
    v.push_back(u8(x));
    v.push_back(u8(x >> 8));
}

// This frame's parts of the player's hero, relative to its body's root, for the partner.
// The parts share the skeleton: each bone is sent once, the parts name theirs by number.
// Payload: u32 frame, float root[12] (the root in the world), u8 bones, then each bone 12 int16
// (9 rotation, 3 translation), u8 parts, then each part: u32 vertices, u32 slots, and for each
// slot the number of its bone (u8).
using Quantized = std::array<s16, 12>;

bool EncodePose(const std::vector<PoseDraw>& parts, std::vector<u8>& out) {
    const PoseDraw* body = nullptr;
    for (const PoseDraw& d : parts) {
        if (d.root && (d.mask & 1)) {
            body = &d;
            break;
        }
    }
    float rootInverse[3][4], viewInverse[3][4], world[3][4];
    if (!body || !Invert(body->bones[0], rootInverse) || !Invert(st.boneView, viewInverse)) {
        return false;
    }
    // The root in the world, the player's place included: the pose and the place travel together.
    Multiply(viewInverse, body->bones[0], world);
    std::vector<Quantized> bones;
    std::vector<std::vector<u8>> slots;
    const size_t count = std::min<size_t>(parts.size(), kMaxPoseDraws);
    for (size_t k = 0; k < count; k++) {
        const PoseDraw& d = parts[k];
        std::vector<u8> used;
        for (int b = 0; b < kBones; b++) {
            if (!(d.mask & (1u << b))) {
                continue;
            }
            float local[3][4];
            Multiply(rootInverse, d.bones[b], local);
            Quantized q;
            for (int row = 0; row < 3; row++) {
                for (int col = 0; col < 3; col++) {
                    q[row * 3 + col] = s16(std::lround(std::clamp(local[row][col] * kRotScale, -32767.0f, 32767.0f)));
                }
                q[9 + row] = s16(std::lround(std::clamp(local[row][3] * kMoveScale, -32767.0f, 32767.0f)));
            }
            size_t index = 0;
            while (index < bones.size() && bones[index] != q) {
                index++;
            }
            if (index == bones.size()) {
                if (bones.size() == 255) {
                    return false;
                }
                bones.push_back(q);
            }
            used.push_back(u8(index));
        }
        slots.push_back(used);
    }
    out.clear();
    PutU32(out, NowMs());
    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 4; col++) {
            PutFloat(out, world[row][col]);
        }
    }
    out.push_back(u8(bones.size()));
    for (const Quantized& q : bones) {
        for (s16 v : q) {
            out.push_back(u8(u16(v)));
            out.push_back(u8(u16(v) >> 8));
        }
    }
    out.push_back(u8(count));
    for (size_t k = 0; k < count; k++) {
        PutU32(out, parts[k].vertices);
        PutU32(out, parts[k].mask);
        out.insert(out.end(), slots[k].begin(), slots[k].end());
    }
    return out.size() < 65000;
}

bool DecodePose(const std::vector<u8>& in, PoseSample& sample) {
    size_t at = 0;
    const auto u32At = [&in, &at]() {
        u32 x = 0;
        for (int i = 0; i < 4; i++) {
            x |= u32(in[at++]) << (8 * i);
        }
        return x;
    };
    if (in.size() < 54) {
        return false;
    }
    sample.stamp = u32At();                    // the sender's clock
    float root[3][4];
    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 4; col++) {
            const u32 x = u32At();
            memcpy(&root[row][col], &x, 4);
        }
    }
    const int boneCount = in[at++];
    if (at + size_t(boneCount) * 24 + 1 > in.size()) {
        return false;
    }
    std::vector<std::array<float, 12>> bones(boneCount);
    for (auto& b : bones) {
        for (int i = 0; i < 12; i++) {
            const s16 v = s16(u16(in[at]) | (u16(in[at + 1]) << 8));
            at += 2;
            b[i] = float(v) / (i < 9 ? kRotScale : kMoveScale);
        }
    }
    const int count = in[at++];
    std::vector<PoseDraw> parts(count);
    for (PoseDraw& d : parts) {
        if (at + 8 > in.size()) {
            return false;
        }
        d.vertices = u32At();
        d.mask = u32At();
        for (int b = 0; b < kBones; b++) {
            if (!(d.mask & (1u << b))) {
                continue;
            }
            if (at >= in.size() || in[at] >= bones.size()) {
                return false;
            }
            const auto& q = bones[in[at++]];
            for (int row = 0; row < 3; row++) {
                for (int col = 0; col < 3; col++) {
                    d.bones[b][row][col] = q[row * 3 + col];
                }
                d.bones[b][row][3] = q[9 + row];
            }
        }
    }
    sample.parts.swap(parts);
    memcpy(sample.root, root, sizeof(root));
    st.poseBytes = int(in.size());
    return true;
}

void ApplyPose(Partner& p, const PoseSample& s) {
    p.pose = s.parts;
    memcpy(p.root, s.root, sizeof(s.root));
}

s32 Since(u32 later, u32 earlier) {
    return s32(later - earlier);
}

// A pose received: kept in order of the sender's clock, with how far behind it arrived.
void ReceivePose(Partner& p, const std::vector<u8>& in) {
    PoseSample s;
    if (!DecodePose(in, s)) {
        return;
    }
    s.arrival = NowMs();
    auto& h = p.poseHistory;
    if (!h.empty() && Since(s.stamp, h.back().stamp) <= 0) {
        return;                                // late or repeated: a newer one is already here
    }
    // The fastest journey of the last seconds: the network's own delay, without its hiccups.
    auto& delays = p.poseDelays;
    delays.push_back(Since(s.arrival, s.stamp));
    while (delays.size() > 90) {
        delays.pop_front();
    }
    p.poseDelay = *std::min_element(delays.begin(), delays.end());
    h.push_back(std::move(s));
    while (h.size() > 12) {
        h.pop_front();
    }
    p.poseFrame = st.frame;
}

bool SameShape(const PoseSample& a, const PoseSample& b) {
    if (a.parts.size() != b.parts.size()) {
        return false;
    }
    for (size_t k = 0; k < a.parts.size(); k++) {
        if (a.parts[k].vertices != b.parts[k].vertices || a.parts[k].mask != b.parts[k].mask) {
            return false;
        }
    }
    return true;
}

float RootGap(const PoseSample& a, const PoseSample& b) {
    return std::fabs(a.root[0][3] - b.root[0][3]) + std::fabs(a.root[2][3] - b.root[2][3]);
}

// The partner as they were a little in the past: poses arrive in bursts, so the one shown is
// played a few hundredths of a second behind the newest, between the two poses around that
// moment.  Without a pose recent enough, the newest one slides on at the partner's speed.
constexpr s32 kPlayoutMs = 45;
constexpr s32 kExtrapolateMs = 100;

void ShowPose(Partner& p) {
    const auto& h = p.poseHistory;
    if (h.empty()) {
        return;
    }
    const u32 target = NowMs() - u32(p.poseDelay) - u32(kPlayoutMs);
    size_t next = 0;
    while (next < h.size() && Since(h[next].stamp, target) <= 0) {
        next++;
    }
    if (next == 0) {
        ApplyPose(p, h.front());
        return;
    }
    const PoseSample& a = h[next - 1];
    if (next == h.size()) {
        ApplyPose(p, a);
        if (h.size() >= 2) {
            const PoseSample& before = h[h.size() - 2];
            const s32 span = Since(a.stamp, before.stamp);
            const s32 ahead = std::min(Since(target, a.stamp), kExtrapolateMs);
            if (span > 0 && span < 200 && RootGap(a, before) < 400.0f * gUnit) {
                for (int row = 0; row < 3; row++) {
                    p.root[row][3] += (a.root[row][3] - before.root[row][3]) * float(ahead) / float(span);
                }
            }
        }
        return;
    }
    const PoseSample& b = h[next];
    const float t = float(Since(target, a.stamp)) / float(std::max(1, Since(b.stamp, a.stamp)));
    if (RootGap(a, b) > 400.0f * gUnit) {
        ApplyPose(p, t < 0.5f ? a : b);        // a door: no slide across the map
        return;
    }
    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 4; col++) {
            p.root[row][col] = Lerp(a.root[row][col], b.root[row][col], t);
        }
    }
    if (!SameShape(a, b)) {
        p.pose = t < 0.5f ? a.parts : b.parts;
        return;
    }
    p.pose = a.parts;
    for (size_t k = 0; k < a.parts.size(); k++) {
        PoseDraw& d = p.pose[k];
        const PoseDraw& e = b.parts[k];
        for (int bone = 0; bone < kBones; bone++) {
            if (!(d.mask & (1u << bone))) {
                continue;
            }
            for (int row = 0; row < 3; row++) {
                for (int col = 0; col < 4; col++) {
                    d.bones[bone][row][col] = Lerp(d.bones[bone][row][col], e.bones[bone][row][col], t);
                }
            }
        }
    }
}

} // namespace

bool WantsDraws() {
    return st.usum;
}

void OnDraw(const Pica::Uniforms& u) {
    // The field's projection: rows 86-89, the last one being (0, 0, -1, 0).  The vertex
    // shader puts the model-view in c10-c12 (bone 0 of a skinned model, with the other
    // bones in c13, c16...), and the projection in c86-c89.
    const auto& last = u.f[89];
    if (std::fabs(last.z.ToFloat32() + 1.0f) > 0.001f || std::fabs(last.w.ToFloat32()) > 0.001f ||
        std::fabs(last.x.ToFloat32()) > 0.001f || std::fabs(last.y.ToFloat32()) > 0.001f) {
        return;
    }
    // The view: a rotation with a translation.  A draw without one (2D) has an empty row.  The
    // 6th generation keeps the camera itself in c90-c92 (its field shader has c94 = 0.125,
    // 1/256, 0.5, 0.25).
    const int vr = gGen7->worldBones ? 90 : 10;
    if (gGen7->worldBones && (std::fabs(u.f[94].x.ToFloat32() - 0.125f) > 0.001f || std::fabs(u.f[94].z.ToFloat32() - 0.5f) > 0.001f)) {
        return;
    }
    const auto& r0 = u.f[vr];
    const float n = r0.x.ToFloat32() * r0.x.ToFloat32() + r0.y.ToFloat32() * r0.y.ToFloat32() +
                    r0.z.ToFloat32() * r0.z.ToFloat32();
    if (std::fabs(n - 1.0f) > 0.02f) {
        return;
    }
    // The interface's draws have an identity here: no camera in them.
    if (std::fabs(u.f[vr].w.ToFloat32()) + std::fabs(u.f[vr + 1].w.ToFloat32()) + std::fabs(u.f[vr + 2].w.ToFloat32()) < 1.0f) {
        return;
    }
    // The scenery is drawn with the camera itself; a character's bone 0 is seen in a few
    // draws only.  The most frequent matrix of the frame wins (counted in FrameUpdate).
    using Candidate = State::Candidate;
    const auto rowDot = [](const auto& v) {
        return v.x.ToFloat32() * st.ownX + v.y.ToFloat32() * st.ownY + v.z.ToFloat32() * st.ownZ +
               v.w.ToFloat32();
    };
    const float depth = -rowDot(u.f[vr + 2]);
    if (depth < 20.0f * gUnit || depth > 6000.0f * gUnit || std::fabs(rowDot(u.f[vr])) > depth ||
        std::fabs(rowDot(u.f[vr + 1])) > depth) {
        return;
    }
    const float tx = u.f[vr].w.ToFloat32(), ty = u.f[vr + 1].w.ToFloat32(), tz = u.f[vr + 2].w.ToFloat32();
    for (Candidate& c : st.candidates) {
        if (c.count && std::fabs(c.view[0][3] - tx) < 0.01f && std::fabs(c.view[1][3] - ty) < 0.01f &&
            std::fabs(c.view[2][3] - tz) < 0.01f) {
            c.count++;
            return;
        }
    }
    for (Candidate& c : st.candidates) {
        if (c.count) {
            continue;
        }
        c.count = 1;
        for (int row = 0; row < 3; row++) {
            const auto& v = u.f[vr + row];
            c.view[row][0] = v.x.ToFloat32();
            c.view[row][1] = v.y.ToFloat32();
            c.view[row][2] = v.z.ToFloat32();
            c.view[row][3] = v.w.ToFloat32();
        }
        for (int row = 0; row < 4; row++) {
            const auto& v = u.f[86 + row];
            c.proj[row][0] = v.x.ToFloat32();
            c.proj[row][1] = v.y.ToFloat32();
            c.proj[row][2] = v.z.ToFloat32();
            c.proj[row][3] = v.w.ToFloat32();
        }
        return;
    }
}

// The bubble over each other player's head and over this player's (CoopTrade::Session::emoteOf),
// copied once a frame by TradeFrame, where the session is (further down): 0 for none.
int gEmotes[kSeats] = {};
int gMyEmote = 0;

// A bubble whose tail ends at (x, bottom), over the game's picture; with no room above (a head
// at the top of the screen), beside: `aside` pixels to the right, at the top.
void DrawEmote(int x, int bottom, int id, int aside) {
    constexpr int kTall = 17;   // the bubble and its tail
    if (bottom < kTall) {
        x += aside;
        bottom = kTall;
    }
    CoopTrade::Session::drawEmote(kOverlayWidth, kOverlayHeight, [](int px, int py, u8 r, u8 g, u8 b) { Plot(px, py, Rgba(r, g, b)); },
                                  x, bottom, id);
}

// ---------------------------------------------------------------------------
// The real model (prototype): sent once, copied into emulated memory, drawn by pica_core.cpp.
// ---------------------------------------------------------------------------

namespace {

constexpr u32 kPoolMagic = 0x504D4855;   // "UHMP", at the start of each copy

size_t AlignUp(size_t v, size_t a) {
    return (v + a - 1) / a * a;
}

// Their data into FCRAM the game never sees: a block of the kernel's BASE region (or SYSTEM),
// taken from the top like the kernel's own allocations.
bool Install(Core::System& system, const std::shared_ptr<Remote>& remote) {
    Remote& r = *remote;
    size_t total = 16;
    for (const auto& b : r.model.blocks) {
        total = AlignUp(total, 128) + b.size();
    }
    total = AlignUp(total, 0x1000);
    std::optional<u32> offset;
    for (const auto which : {Kernel::MemoryRegion::BASE, Kernel::MemoryRegion::SYSTEM}) {
        auto region = system.Kernel().GetMemoryRegion(which);
        offset = region->RLinearAllocate(u32(total));
        if (offset) {
            r.region = int(which);
            char line[200];
            snprintf(line, sizeof(line), "en memoire : region %d base=%08x taille=%08x utilise=%08x -> %08x (+%zu octets)",
                     int(which), region->base, region->size, region->used, *offset, total);
            st.modelNote = line;
            break;
        }
    }
    if (!offset) {
        r.failed = true;
        st.modelNote = "pas de place pour le modele";
        return false;
    }
    r.pool = *offset;
    r.poolSize = u32(total);
    u8* dst = system.Memory().GetFCRAMPointer(r.pool);
    const u32 head[4] = {kPoolMagic, r.id, u32(total), 0};
    memcpy(dst, head, sizeof(head));
    r.model.where.assign(r.model.blocks.size(), 0);
    size_t at = 16;
    for (size_t k = 0; k < r.model.blocks.size(); k++) {
        at = AlignUp(at, 128);
        memcpy(dst + at, r.model.blocks[k].data(), r.model.blocks[k].size());
        r.model.where[k] = Memory::FCRAM_PADDR + r.pool + u32(at);
        at += r.model.blocks[k].size();
    }
    if (auto* rasterizer = system.GPU().Renderer().Rasterizer()) {
        rasterizer->InvalidateRegion(Memory::FCRAM_PADDR + r.pool, u32(total));
    }
    r.installed = true;
    st.pools.push_back({remote, r.pool, r.poolSize, r.id, r.region});
    return true;
}

// Still there?  A savestate loaded since puts back the memory of its own moment.
bool PoolThere(u32 offset, u32 id) {
    // The system's own memory, asked each time: loading a savestate makes it anew.
    const u8* p = Core::System::GetInstance().Memory().GetFCRAMPointer(offset);
    u32 head[2];
    memcpy(head, p, sizeof(head));
    return head[0] == kPoolMagic && head[1] == id;
}

bool StillInstalled(const Remote& r) {
    return r.installed && PoolThere(r.pool, r.id);
}

// The copies no model needs any more go back to the kernel: replaced, or their player gone.  One
// whose mark is gone (a savestate from before it) is only forgotten: the kernel no longer has it.
void FreePools(Core::System& system) {
    for (size_t k = 0; k < st.pools.size();) {
        Pool& p = st.pools[k];
        const auto owner = p.owner.lock();
        const bool there = PoolThere(p.offset, p.id);
        if (owner && owner->installed && there && owner->pool == p.offset) {
            ++k;
            continue;
        }
        if (there) {
            u8* head = system.Memory().GetFCRAMPointer(p.offset);
            memset(head, 0, 16);
            system.Kernel().GetMemoryRegion(Kernel::MemoryRegion(p.region))->Free(p.offset, p.size);
        }
        st.pools.erase(st.pools.begin() + long(k));
    }
}

std::string Describe(const UsumModel::Model& m) {
    size_t index = 0, vertex = 0, texture = 0, other = 0;
    std::vector<int> kind(m.blocks.size(), 0);   // 1 index, 2 vertex, 3 texture, 4 tables and program
    for (const auto& p : m.parts) {
        if (p.index >= 0) kind[p.index] = 1;
        for (s32 b : p.loaders) if (b >= 0) kind[b] = 2;
        for (s32 b : p.textures) if (b >= 0) kind[b] = 3;
        if (p.lut >= 0) kind[p.lut] = 4;
        if (p.program >= 0) kind[p.program] = 4;
    }
    for (size_t k = 0; k < m.blocks.size(); k++) {
        const size_t n = m.blocks[k].size();
        (kind[k] == 1 ? index : kind[k] == 2 ? vertex : kind[k] == 3 ? texture : other) += n;
    }
    char line[240];
    snprintf(line, sizeof(line), "parties=%zu blocs=%zu indices=%zu sommets=%zu textures=%zu tables+programme=%zu",
             m.parts.size(), m.blocks.size(), index, vertex, texture, other);
    return line;
}

void ModelLog(const char* line) {
    if (const char* lab = getenv("AZAHAR_LAB")) {
        if (FILE* f = fopen((std::string(lab) + "/model.txt").c_str(), "a")) {
            fprintf(f, "%u %s\n", st.frame, line);
            fclose(f);
        }
    }
}

// The parts recorded in another room and not drawn again there: gone (an outfit, a ride or the
// surf changes the parts; the same part loaded again keeps its number, see AddHeroPart).
void ForgetUnseenParts(u32 zone, bool heroDrawn) {
    if (zone != st.modelZone) {
        st.modelZone = zone;
        st.zoneChanged = st.frame;
    }
    // Two seconds after a change of zone, and anything not drawn for ten while the hero is drawn.
    const bool settle = st.zoneChanged && st.frame - st.zoneChanged == 120;
    if (!settle && !(heroDrawn && st.frame % 60 == 0)) {
        return;
    }
    UsumModel::Model& m = st.localModel;
    bool removed = false;
    for (size_t k = 0; k < m.parts.size();) {
        const bool stale = settle ? st.partSeen[k] < st.zoneChanged : st.frame - st.partSeen[k] > 600;
        if (stale) {
            const u32 id = m.parts[k].id;
            for (auto it = st.signatureToId.begin(); it != st.signatureToId.end();) {
                it = it->second == id ? st.signatureToId.erase(it) : std::next(it);
            }
            m.parts.erase(m.parts.begin() + long(k));
            st.partSeen.erase(st.partSeen.begin() + long(k));
            removed = true;
        } else {
            ++k;
        }
    }
    if (removed) {
        m = UsumModel::Compact(m);
        st.localVersion++;
        st.localChanged = st.frame;
    }
}

// This player's model, once steady: kept for the lab's ghosts, sent to the others (only the
// blocks they do not have, unless someone joined or asked), written out for the lab.
void PublishModel() {
    bool whole = false;
    {
        std::lock_guard g(st.lock);
        whole = st.modelWhole;
    }
    if (st.localModel.parts.empty() || st.lastPose.empty() || st.frame - st.localChanged < 60 ||
        (st.localVersion == st.publishedVersion && !whole)) {
        return;
    }
    UsumModel::Model copy = UsumModel::Compact(st.localModel);
    copy.restPose = st.lastPose;
    const auto pack = [](const UsumModel::Model& m, const std::set<u64>* known) {
        return Common::Compression::CompressDataZSTD(UsumModel::Serialize(m, known), 19);
    };
    if (st.localVersion != st.publishedVersion) {
        st.publishedVersion = st.localVersion;
        std::vector<u8> full = pack(copy, nullptr);
        auto self = std::make_shared<Remote>();
        self->model = copy;
        self->id = u32(UsumModel::Hash(full.data(), full.size()));
        self->Index();
        st.selfRemote = self;
        char line[400];
        snprintf(line, sizeof(line), "modele local v%u : %s brut=%zu compresse=%zu", st.localVersion, Describe(copy).c_str(),
                 UsumModel::Serialize(copy).size(), full.size());
        st.modelNote = line;
        ModelLog(line);
        if (!st.dumpPath.empty()) {
            if (FILE* f = fopen(st.dumpPath.c_str(), "wb")) {
                fwrite(full.data(), 1, full.size(), f);
                fclose(f);
            }
        }
    }
    if (!st.online) {
        return;
    }
    std::lock_guard g(st.lock);
    // A message cut short by this one: the others may lack its blocks, everything goes again.
    if (st.modelWhole || st.modelSent < st.modelOut.size()) {
        st.blocksSent.clear();
        st.modelWhole = false;
    }
    std::vector<u8> packed = pack(copy, &st.blocksSent);
    for (u64 h : copy.hashes) {
        st.blocksSent.insert(h);
    }
    char line[200];
    snprintf(line, sizeof(line), "envoi v%u : %zu octets (%s)", st.localVersion, packed.size(),
             packed.size() > 20000 ? "entier" : "seulement le nouveau");
    ModelLog(line);
    st.modelOut = std::move(packed);
    st.modelOutId = u32(UsumModel::Hash(st.modelOut.data(), st.modelOut.size())) ^ st.localVersion;
    st.modelSent = 0;
}

} // namespace

void CoopFrame(Core::System& system) {
    st.frame++;
    st.hasPixels = false;

    auto process = system.Kernel().GetCurrentProcess();
    if (!st.usum) {
        u64 title = 0;
        if (system.GetAppLoader().ReadProgramId(title) == Loader::ResultStatus::Success) {
            if (const Gen7Game* g = GameOf(title)) {
                gGen7 = g;
                gTitle = title;
                st.usum = true;
                st.posHeader = g->posHeader;
                // The real model, in the 7th generation and the 6th (X and Y, Omega Ruby and Alpha
                // Sapphire: tested on 2026-12-01, boy and girl, indoors and out).  USUM_REAL_MODEL=0 for
                // the old way.
                const char* real = getenv("USUM_REAL_MODEL");
                st.realModel = real ? strcmp(real, "0") != 0 : true;
            } else if (gGtiOn && IsPmdTitle(title)) {
                gGen7 = &kGtiGame;
                gTitle = title;
                st.usum = true;
                const char* real = getenv("USUM_REAL_MODEL");
                st.realModel = real && strcmp(real, "0") != 0;
            }
        }
    }
    // The game draws at 30 images per second, this runs at 60.
    {
        // Scenery drawn in pieces has matrices of its own, more frequent than the camera's when
        // outdoors.  The camera is the one that puts the player where the hero's root really is:
        // the hero's bones are in this list too.
        State::Candidate* best = nullptr;
        bool verified = false;
        for (State::Candidate& c : st.candidates) {
            if (!c.count) {
                continue;
            }
            float p[3];
            for (int row = 0; row < 3; row++) {
                p[row] = c.view[row][0] * st.ownX + c.view[row][1] * st.ownY + c.view[row][2] * st.ownZ + c.view[row][3];
            }
            bool seen = false;
            for (const State::Candidate& r : st.candidates) {
                if (!r.count || &r == &c) {
                    continue;
                }
                if (std::fabs(r.view[0][3] - p[0]) < 40.0f && std::fabs(r.view[2][3] - p[2]) < 40.0f &&
                    r.view[1][3] > p[1] - 60.0f && r.view[1][3] < p[1] + 220.0f) {
                    seen = true;
                    break;
                }
            }
            if (seen && (!verified || c.count > best->count)) {
                best = &c;
                verified = true;
            } else if (!verified && c.count >= 3 && (!best || c.count > best->count)) {
                best = &c;
            }
        }
        st.cameraVerified = verified;
        if (best) {
            memcpy(st.view, best->view, sizeof(st.view));
            memcpy(st.proj, best->proj, sizeof(st.proj));
            if (gGen7->worldBones) {
                const float identity[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
                memcpy(st.boneView, identity, sizeof(st.boneView));
            } else {
                memcpy(st.boneView, st.view, sizeof(st.boneView));
            }
            st.cameraAge = 0;
        } else if (st.cameraAge < 1000) {
            st.cameraAge++;
        }
        for (State::Candidate& c : st.candidates) {
            c.count = 0;
        }
    }
    const bool camera = st.cameraAge <= 3;
    st.cameraThisFrame = false;
    if (!st.usum || !process) {
        st.field = false;
        return;
    }
    auto& memory = system.Memory();
    // USUM (measured in the lab on 2026-11-12): the word at +4 of the object at 0x30008D04 (its
    // vtable 0x007B335C) is 0 while the player has the hero, 0x11 in a dialogue or a cutscene, 4 in
    // the X menu, 0x1E through a map change.  Sun and Moon: the same at 0x30008C5C (2026-11-16).
    const u32 kFieldControl = gGen7->battle.control, kFieldControlVtable = gGen7->battle.controlVtable;
    st.gameBusy = memory.IsValidVirtualAddress(*process, kFieldControl + 4) &&
                  memory.Read32(kFieldControl) == kFieldControlVtable && memory.Read32(kFieldControl + 4) != 0;
    // Omega Ruby: a word that is 1 while the X menu or one of its screens is open (0x66F9CC,
    // measured in the lab on 2026-11-16).
    if (gGen7->busyWord && memory.IsValidVirtualAddress(*process, gGen7->busyWord)) {
        st.gameBusy = memory.Read32(gGen7->busyWord) != 0;
    }
    if (gGen7->sceneWord && memory.IsValidVirtualAddress(*process, gGen7->sceneWord) && memory.Read32(gGen7->sceneWord) != 0) {
        st.gameBusy = true;   // a scene: no menu of ours, no REJOINDRE
    }
    // Outdoors the game rebuilds the player object a little further in the same heap, and an
    // old copy could stay behind: looked for again regularly, the first one found being the live one.
    // The 6th generation keeps the place at a fixed address (zero in a cutscene).
    const bool gtiMode = gGtiOn && IsPmdTitle(gTitle);
    PmdGti::HeroPlace gtiPlace;
    if (gtiMode) {
        // La case du heros (ou sa place glissante pendant un pas) ; montree aux autres seulement si
        // le dessin du heros y tombe (une carte fixe en relief a d'autres coordonnees).
        // Dans un donjon la case du heros, au village et dans les maisons sa place au sol.
        const bool known = gTitle == PmdSmd::kTitle
                               ? (PmdSmd::HeroPosition(memory, *process, gtiPlace) || PmdSmd::GroundPosition(memory, *process, gtiPlace))
                               : (PmdGti::HeroPosition(memory, *process, gtiPlace) || PmdGti::GroundPosition(memory, *process, gtiPlace));
        gGtiPartner = known && gtiPlace.partner;
        gGtiPartnerX = gtiPlace.partnerX;
        gGtiPartnerZ = gtiPlace.partnerZ;
        if (known) {
            st.ownX = gtiPlace.x;
            st.ownY = gtiPlace.y;
            st.ownZ = gtiPlace.z;
            st.ownZone = gtiPlace.zone;
        }
        st.posOk = known && st.frame - gGtiSeen < 60;
    } else if (gGen7->fixedPos) {
        st.posHeader = gGen7->fixedPos - 0xC;
        st.posOk = memory.IsValidVirtualAddress(*process, gGen7->fixedPos + 8) &&
                   (memory.Read32(gGen7->fixedPos) | memory.Read32(gGen7->fixedPos + 4) | memory.Read32(gGen7->fixedPos + 8)) != 0;
    } else
        st.posOk = memory.IsValidVirtualAddress(*process, st.posHeader) && memory.Read32(st.posHeader) == gGen7->posVtable;
    if (!gtiMode && !gGen7->fixedPos && (!st.posOk || st.frame % 30 == 0)) {
        const u32 end = st.posOk ? 0x30003000 : 0x30100000;
        for (u32 a = 0x30000000; a < end; a += 4) {
            if (a % 0x1000 == 0 && !memory.IsValidVirtualAddress(*process, a)) {
                a += 0xFFC;
                continue;
            }
            if (memory.Read32(a) == gGen7->posVtable) {
                st.posHeader = a;
                st.posOk = true;
                break;
            }
        }
    }
    if (!st.posOk) {
        st.field = false;
        WriteLog(false, false, 0, 0, 0, 0);
        return; // not on the field yet
    }
    const u32 posAddress = st.posHeader + 0xC;
    const auto readFloat = [&memory](u32 address) {
        const u32 v = memory.Read32(address);
        float f;
        memcpy(&f, &v, sizeof(f));
        return f;
    };
    const float x = gtiMode ? gtiPlace.x : readFloat(posAddress);
    const float y = gtiMode ? gtiPlace.y : readFloat(posAddress + 4);
    const float z = gtiMode ? gtiPlace.z : readFloat(posAddress + 8);
    // The 6th generation's map number is 16 bits (X and Y: 0x640B2C, Vaniville 221 everywhere in
    // the town, the bedroom 195; Omega Ruby: 0x8187BD4, Littleroot 6, the lab 227; 2026-11-16).
    u32 zone = gtiMode ? gtiPlace.zone
                       : (gGen7->worldBones ? memory.Read16(gGen7->zone) : memory.Read32(gGen7->zone)) | (gGen7->world << 24);
    // X and Y: the game's zone (GameData+0x124, Vaniville 0, the house 2, Aquacorde 8), what a map
    // change needs.  The matrix (0x640B2C) is no help for floors: it changes after a battle without
    // a step (197 then 205 in the same living room, 2026-11-16).
    if (gGen7->realZone && memory.IsValidVirtualAddress(*process, gGen7->realZone)) {
        zone = memory.Read16(gGen7->realZone) | (gGen7->world << 24);
    }
    st.ownX = x;
    st.ownY = y;
    st.ownZ = z;
    st.ownZone = zone;

    // The hero's parts drawn since the last call: the pose to send.
    std::vector<u8> pose;
    const bool havePose = !st.capture.empty() && camera && EncodePose(st.capture, pose);
    if (havePose) {
        st.lastPose = pose;
    }
    if (st.realModel) {
        ForgetUnseenParts(zone, !st.capture.empty());
        PublishModel();
        FreePools(system);
    }
    if (!st.capture.empty()) {
        st.ownShapes.clear();
        for (const PoseDraw& d : st.capture) {
            st.ownShapes.push_back(d.vertices & 0xFFFFFF);
        }
    }
    st.capture.clear();
    st.heroDrawThisFrame = 0;
    st.currentPart = -1;
    for (Partner& p : st.partners) {
        p.partsUsed = 0;
    }
    if (havePose && !st.ghosts.empty()) {
        // Test lab: each fake player takes the player's pose of a moment ago (half a second for
        // the first, a quarter more for each next one), a few steps away.
        st.ghostPoses.push_back(pose);
        while (st.ghostPoses.size() > 16 + 8 * st.ghosts.size()) {
            st.ghostPoses.pop_front();
        }
        for (size_t k = 0; k < st.ghosts.size(); k++) {
            const size_t delay = 15 + 8 * k;
            PoseSample s;
            if (st.ghostPoses.size() > delay && DecodePose(st.ghostPoses[st.ghostPoses.size() - 1 - delay], s)) {
                Partner& g = st.partners[k + 1];
                // The real model: this player's own, or one read from a file with its own (still) pose.
                g.remote = st.fileRemote ? st.fileRemote : st.selfRemote;
                PoseSample rest;
                if (st.fileRemote && DecodePose(st.fileRemote->model.restPose, rest)) {
                    memcpy(rest.root, s.root, sizeof(rest.root));
                    ApplyPose(g, rest);
                } else {
                    ApplyPose(g, s);
                }
                g.poseFrame = st.frame;
                g.root[0][3] += st.ghosts[k].first;
                g.root[2][3] += st.ghosts[k].second;
            }
        }
    }

    std::string roomCode;
    bool linkUp = false;
    {
        std::lock_guard g(st.lock);
        if (st.frame % 3 == 0 && (st.out.x != x || st.out.y != y || st.out.z != z || st.out.zone != zone ||
                                  std::fabs(st.out.yaw - st.ownYaw) > 0.01f)) {
            st.out.magic[0] = 'U';
            st.out.magic[1] = '3';
            st.out.x = x;
            st.out.y = y;
            st.out.z = z;
            st.out.zone = zone;
            st.out.yaw = st.ownYaw;
            const size_t n = std::min<size_t>(st.name.size(), sizeof(st.out.name));
            st.out.name_len = u8(n);
            memcpy(st.out.name, st.name.data(), n);
            st.outDirty = true;
        }
        roomCode = st.roomCode;
        linkUp = st.linkUp;
        if (havePose && st.online) {
            st.poseOut.swap(pose);
            st.poseDirty = true;
        }
        for (int s = 0; s < kSeats; s++) {
            Inbox& in = st.inbox[s];
            Partner& p = st.partners[s];
            if (in.left) {
                in.left = false;
                p = Partner();
            }
            if (in.poseFresh) {
                in.poseFresh = false;
                ReceivePose(p, in.pose);
            }
            if (in.modelFresh) {
                in.modelFresh = false;
                auto r = std::make_shared<Remote>();
                bool missing = false;
                const auto cached = [&in](u64 h) -> const std::vector<u8>* {
                    const auto it = in.blocks.find(h);
                    return it == in.blocks.end() ? nullptr : &it->second;
                };
                if (UsumModel::Deserialize(Common::Compression::DecompressDataZSTD(in.modelDone), r->model, cached, &missing)) {
                    for (size_t k = 0; k < r->model.blocks.size(); k++) {
                        in.blocks.emplace(r->model.hashes[k], r->model.blocks[k]);
                    }
                    r->id = in.modelDoneId;
                    r->Index();
                    p.remote = r;               // the old one's memory is freed by FreePools
                    char line[300];
                    snprintf(line, sizeof(line), "modele recu du siege %d : %s compresse=%zu", s, Describe(r->model).c_str(), in.modelDone.size());
                    st.modelNote = line;
                    ModelLog(line);
                } else if (missing) {
                    st.modelAsk = true;         // blocks sent before we came: the whole model again
                    ModelLog("modele incomplet : demande du modele entier");
                }
                in.modelDone.clear();
            }
            if (!in.wireFresh) {
                continue;
            }
            in.wireFresh = false;
            const Wire& w = in.wire;
            if (w.magic[0] != 'U' || w.magic[1] != '3') {
                continue;
            }
            const float dx = w.x - p.x, dz = w.z - p.z;
            if (!p.known || std::fabs(dx) > 400.0f * gUnit || std::fabs(dz) > 400.0f * gUnit || w.zone != p.zone) {
                p.shownX = w.x; // a door: no slide across the map
                p.shownY = w.y;
                p.shownZ = w.z;
            }
            p.known = true;
            p.seenMs = NowMs();
            if (w.zone != st.ownZone) {
                for (auto& k : st.heroMeshes) {
                    k.frame = 0;                // another place: the models change
                }
            }
            p.zone = w.zone;
            p.x = w.x;
            p.y = w.y;
            p.z = w.z;
            p.yaw = w.yaw;
            p.name.assign(w.name, std::min<size_t>(w.name_len, sizeof(w.name)));
            if (std::fabs(dx) + std::fabs(dz) > 0.5f) {
                if (std::fabs(dz) >= std::fabs(dx)) {
                    p.dir = dz > 0 ? 0 : 1;
                } else {
                    p.dir = dx > 0 ? 3 : 2;
                }
            }
        }
    }
    if (st.online) {
        static const char* const kRootLogs[kSeats] = {"root0", "root1", "root2", "root3", "root4", "root5", "root6", "root7"};
        for (int s = 0; s < kSeats; s++) {
            Partner& p = st.partners[s];
            // A position comes at least every second from a player still there (the lab's ghosts
            // are not on the network).
            const bool ghost = s >= 1 && size_t(s) <= st.ghosts.size();
            if (p.known && !ghost && (!linkUp || NowMs() - p.seenMs > 5000)) {
                p = Partner();
            }
            if (p.known && !p.poseHistory.empty()) {
                ShowPose(p);
                // Test lab: where each player is shown, each frame, to judge how evenly they move.
                NetLog(kRootLogs[s], u32(s32(p.root[0][3] * 10.0f)), u32(s32(p.root[2][3] * 10.0f)));
            }
        }
    }

    std::fill(st.pixels.begin(), st.pixels.end(), 0);
    bool anything = false;

    // On the field, the player stands on the screen; in a battle or a menu, the camera is elsewhere.
    float ox = 0, oy = 0, ow = 0;
    bool field = camera && Project(x, y, z, ox, oy, ow) && ox > -80 && ox < 480 && oy > -80 && oy < 320;
    // The 6th generation: the hero's place stays known in a battle, whose camera may look the same;
    // on the field only while the field's module is loaded (its slot: its own function or ours).
    if (field && gGen7->six) {
        const Gen6Battle& g6 = *gGen7->six;
        field = memory.IsValidVirtualAddress(*process, g6.fieldSlot) &&
                (memory.Read32(g6.fieldSlot) == g6.fieldOriginal || memory.Read32(g6.fieldSlot) == g6.fieldStub);
    }
    st.field = field;

    for (size_t k = 0; k < st.ghosts.size(); k++) {
        Partner& p = st.partners[k + 1];
        p.known = true;
        p.seenMs = NowMs();
        p.zone = zone;
        p.x = x + st.ghosts[k].first;
        p.y = y;
        p.z = z + st.ghosts[k].second;
        p.yaw = st.ownYaw + 3.14159f;
        p.name = "GHOST" + std::to_string(k + 1);
    }
    // Their models into memory (again after a savestate).
    for (Partner& p : st.partners) {
        if (st.realModel && p.remote && !p.remote->failed && !StillInstalled(*p.remote)) {
            p.remote->installed = false;
            Install(system, p.remote);
        }
    }
    int known = 0, line = 0;
    for (int s = 0; s < kSeats; s++) {
        Partner& p = st.partners[s];
        if (!p.known) {
            continue;
        }
        known++;
        const bool ghost = s >= 1 && size_t(s) <= st.ghosts.size();
        const float before = p.shownX + p.shownZ;
        p.shownX = ghost ? p.x : Lerp(p.shownX, p.x, 0.25f);
        p.shownY = ghost ? p.y : Lerp(p.shownY, p.y, 0.25f);
        p.shownZ = ghost ? p.z : Lerp(p.shownZ, p.z, 0.25f);
        if (std::fabs(p.shownX + p.shownZ - before) > 0.2f) {
            p.walk++;
        }
        if (!field) {
            continue;
        }
        if (SameArea(p, zone, x, z)) {
            // The real model is drawn by the game's own pipeline; here only the name, above it.
            float hx, hy, hw;
            // Above the body as it is drawn: the pose's own place when there is one.
            // Only when that place is where the network says the player stands: in Sun and Moon the
            // root is not in the world's units (no name at all there, seen in the lab).
            const bool posed = st.frame - p.poseFrame < 60 && !p.pose.empty() && std::fabs(p.root[0][3] - p.shownX) < 80.0f * gUnit &&
                               std::fabs(p.root[2][3] - p.shownZ) < 80.0f * gUnit && std::fabs(p.root[1][3] - p.shownY) < 200.0f * gUnit;
            const float nx = posed ? p.root[0][3] : p.shownX;
            // The height from the network (the ground): the root is the hips in Sun and Moon (y 123
            // above the ground, measured), the feet in Ultra Sun and Ultra Moon.
            const float ny = p.shownY;
            const float nz = posed ? p.root[2][3] : p.shownZ;
            p.nameX = p.nameY = -1;
            if (Project(nx, ny + 165.0f * gUnit, nz, hx, hy, hw)) {
                p.nameX = hx;
                p.nameY = hy;
                DrawText(int(hx) - int(p.name.size()) * 2, int(hy) - 8, p.name, Rgba(255, 255, 255));
                if (gEmotes[s]) {
                    DrawEmote(int(hx), int(hy) - 11, gEmotes[s], int(p.name.size()) * 2 + 10);
                }
                anything = true;
            }
        } else if (st.online && linkUp) {
            DrawText(4, 4 + 8 * line++, p.name + " : AUTRE ZONE", Rgba(200, 220, 255));
            anything = true;
        }
    }
    // This player's own bubble (SALUER in the menu), over the hero, as the others see it.
    if (field && gMyEmote) {
        float hx, hy, hw;
        if (Project(x, y + 165.0f * gUnit, z, hx, hy, hw)) {
            DrawEmote(int(hx), int(hy) - 3, gMyEmote, 10);
            anything = true;
        }
    }
    st.heroDrawn = false;
    if (st.online && field && !linkUp && !roomCode.empty()) {
        DrawText(4, 4, "SALON " + roomCode, Rgba(255, 220, 90));
        anything = true;
    }
    st.hasPixels = anything;
    WriteLog(true, field, zone, x, y, z);
    if (const char* lab = getenv("AZAHAR_LAB"); lab && st.frame % 30 == 0) {
        const std::string path = std::string(lab) + "/coop.txt";
        if (FILE* f = fopen(path.c_str(), "w")) {
            fprintf(f, "camera=%d field=%d known=%d link=%d zone=%u pos=%.1f,%.1f,%.1f own=%.1f,%.1f,%.1f any=%d mate=%d,%.2f,%.2f | view %.3f %.3f %.3f %.1f | proj %.3f %.3f %.3f %.3f",
                    camera, field, known, linkUp, zone, x, y, z, ox, oy, ow, anything, gGtiPartner ? 1 : 0, gGtiPartnerX, gGtiPartnerZ,
                    st.view[0][0], st.view[0][1], st.view[0][2], st.view[0][3], st.proj[0][0], st.proj[0][1], st.proj[1][0], st.proj[3][2]);
            for (int s = 0; s < kSeats; s++) {
                const Partner& p = st.partners[s];
                if (p.known) {
                    fprintf(f, " | p%d %s zone=%u %.0f,%.0f,%.0f pose=%d nom=%.0f,%.0f racine=%.0f,%.0f,%.0f", s, p.name.c_str(), p.zone, p.x,
                            p.y, p.z, st.frame - p.poseFrame < 60 && !p.pose.empty(), p.nameX, p.nameY, p.root[0][3], p.root[1][3],
                            p.root[2][3]);
                }
            }
            fclose(f);
        }
    }
}

namespace {

// Bones: a palette of 3 rows each from c13, as modelview matrices.  A draw uses only part of
// it; the rest still holds what the previous model left there.
#define kFirstBone (gGen7->firstBone)      // 10 (rows 10 to 81; 82 holds a constant), 25 in the 6th
#define kPaletteSize (gGen7->paletteBones)

bool IsBone(const Pica::Uniforms& u, int b) {
    const auto& r = u.f[kFirstBone + b * 3];
    const float n = r.x.ToFloat32() * r.x.ToFloat32() + r.y.ToFloat32() * r.y.ToFloat32() +
                    r.z.ToFloat32() * r.z.ToFloat32();
    return n > 0.2f && n < 4.0f;
}

} // namespace

bool IsHeroDraw(const Pica::Uniforms& u, u32 meshKey, u32 vertices) {
    st.drawIndex++;
    // Les Portes de l'Infini (VU au labo, 2F) : un corps (Pikachu 1.3, Tepig 1.2) a son os racine
    // anime, jamais aligne sur les axes ; les ombres et reperes sous chaque personnage ont une
    // racine exactement axiale a la case, et des quads de 4 sommets reprennent la palette du
    // dernier corps dessine.  Seul un corps dont la racine tombe sur la place du heros compte.
    const bool gtiMode = gGtiOn && IsPmdTitle(gTitle);
    bool gtiAtHero = true;
    bool gtiAtPartner = false;
    if (gtiMode) {
        const auto axial = [&u](int row, int axis) {
            const float v[3] = {u.f[row].x.ToFloat32(), u.f[row].y.ToFloat32(), u.f[row].z.ToFloat32()};
            return std::fabs(v[(axis + 1) % 3]) < 0.001f && std::fabs(v[(axis + 2) % 3]) < 0.001f;
        };
        const int fb = kFirstBone;
        const bool marker = axial(fb, 2) && axial(fb + 1, 1) && axial(fb + 2, 0);
        gtiAtHero = !marker && vertices > 4 && std::fabs(u.f[fb].w.ToFloat32() - st.ownX) < 0.1f &&
                    std::fabs(u.f[fb + 2].w.ToFloat32() - st.ownZ) < 0.1f;
        if (gtiAtHero) {
            gGtiSeen = st.frame;
        }
        // Le corps du partenaire, a sa case (pres de son centre : un pas en cours le deplace d'une
        // case au plus ; 0.75 garde a l'ecart un ennemi sur la case voisine en general).
        gtiAtPartner = !gtiAtHero && gGtiPartner && !marker && vertices > 4 &&
                       std::fabs(u.f[fb].w.ToFloat32() - gGtiPartnerX) < 0.75f &&
                       std::fabs(u.f[fb + 2].w.ToFloat32() - gGtiPartnerZ) < 0.75f;
    }
    if (st.cameraAge > 3) {
        return false;
    }
    // Only with someone to draw: the pose is read from the hero's draws, made for the others.
    bool someone = false;
    for (const Partner& p : st.partners) {
        someone = someone || (p.known && SameArea(p, st.ownZone, st.ownX, st.ownZ));
    }
    if (!someone) {
        return false;
    }
    // Rows 10-12 are not always the camera here: the bones are in view space anyway.
    // Where the player stands for this camera.
    const float px = st.boneView[0][0] * st.ownX + st.boneView[0][1] * st.ownY + st.boneView[0][2] * st.ownZ + st.boneView[0][3];
    const float py = st.boneView[1][0] * st.ownX + st.boneView[1][1] * st.ownY + st.boneView[1][2] * st.ownZ + st.boneView[1][3];
    const float pz = st.boneView[2][0] * st.ownX + st.boneView[2][1] * st.ownY + st.boneView[2][2] * st.ownZ + st.boneView[2][3];
    // Bone 0 (c10-c12) is the model's root: for the hero it stands on the player.  A draw
    // of the scenery keeps the hero's other bones in its palette, and this tells them apart.
    {
        const float bx = u.f[kFirstBone].w.ToFloat32(), by = u.f[kFirstBone + 1].w.ToFloat32(),
                    bz = u.f[kFirstBone + 2].w.ToFloat32();
        // The arms are drawn apart, their root a hand or a shoulder, up to a step away from the
        // body: those are taken when their mesh is known as the hero's, or when they follow the
        // body's draws (the parts of one model come one after the other).
        const float k = gUnit;
        const bool close = gtiAtHero && IsBone(u, 0) && std::fabs(bx - px) < 40.0f * k && std::fabs(bz - pz) < 40.0f * k &&
                           by > py - 60.0f * k && by < py + 220.0f * k;
        const bool around = gtiAtHero && IsBone(u, 0) && std::fabs(bx - px) < 130.0f * k && std::fabs(bz - pz) < 130.0f * k &&
                            by > py - 60.0f * k && by < py + 220.0f * k;
        bool known = false;
        for (const auto& k : st.heroMeshes) {
            if (k.key == meshKey && st.frame - k.frame < 600) {
                known = true;
            }
        }
        const bool follows = st.drawIndex - st.lastHeroDraw <= 2;
        st.rootDraw = close;
        if (close || (around && (known || follows)) || gtiAtPartner) {
            st.lastHeroDraw = st.drawIndex;
            if (!known) {
                auto& slot = st.heroMeshes[st.nextMesh++ % 64];
                slot.key = meshKey;
                slot.frame = st.frame;
            } else {
                for (auto& k : st.heroMeshes) {
                    if (k.key == meshKey) {
                        k.frame = st.frame;
                    }
                }
            }
        } else {
            if (UsumLab::CapturingDraws()) {
                char line[160];
                snprintf(line, sizeof(line), "root rejected bone=%d t=%.0f,%.0f,%.0f p=%.0f,%.0f,%.0f", IsBone(u, 0) ? 1 : 0, bx, by, bz, px, py, pz);
                UsumLab::Note(line);
            }
            return false;
        }
    }
    // The other slots of the palette may still hold the bones of whatever was drawn before
    // (the Pokemon that follows the player, for one): the root alone decides.
    // The root's rotation, back in the world: where the character looks.
    float r[3][3];
    for (int row = 0; row < 3; row++) {
        const auto& v = u.f[kFirstBone + row];
        r[row][0] = v.x.ToFloat32();
        r[row][1] = v.y.ToFloat32();
        r[row][2] = v.z.ToFloat32();
    }
    // forward = Vrot^T * (R0 * (0, 0, 1)), Vrot^T being the transpose of the view's rotation.
    // Only the body's root, which stands upright: a hand or a shoulder leans every which way.
    const float fv[3] = { r[0][2], r[1][2], r[2][2] };
    const float uv[3] = { r[0][1], r[1][1], r[2][1] };
    const float fx = st.boneView[0][0] * fv[0] + st.boneView[1][0] * fv[1] + st.boneView[2][0] * fv[2];
    const float fz = st.boneView[0][2] * fv[0] + st.boneView[1][2] * fv[1] + st.boneView[2][2] * fv[2];
    const float upY = st.boneView[0][1] * uv[0] + st.boneView[1][1] * uv[1] + st.boneView[2][1] * uv[2];
    if (st.rootDraw && upY > 0.95f && std::fabs(fx) + std::fabs(fz) > 0.2f) {
        st.ownYaw = std::atan2(fx, fz);
        st.yawKnown = true;
    }
    // Kept for the partner, who draws the same parts with these bones.
    st.currentVertices = vertices;
    st.heroDrawThisFrame = int(st.capture.size());
    if (st.capture.size() < size_t(kMaxPoseDraws)) {
        PoseDraw& d = st.capture.emplace_back();
        d.vertices = vertices;
        d.root = st.rootDraw;
        for (int b = 0; b < std::min(kBones, kPaletteSize); b++) {
            if (!IsBone(u, b)) {
                continue;
            }
            d.mask |= 1u << b;
            for (int row = 0; row < 3; row++) {
                const auto& v = u.f[kFirstBone + b * 3 + row];
                d.bones[b][row][0] = v.x.ToFloat32();
                d.bones[b][row][1] = v.y.ToFloat32();
                d.bones[b][row][2] = v.z.ToFloat32();
                d.bones[b][row][3] = v.w.ToFloat32();
            }
        }
    }
    return true;
}


bool RealModel() {
    return st.realModel;
}

int HeroPartId(u32 signature) {
    const auto it = st.signatureToId.find(signature);
    if (it == st.signatureToId.end()) {
        return -1;
    }
    for (size_t k = 0; k < st.localModel.parts.size(); k++) {
        if (st.localModel.parts[k].id == it->second) {
            st.partSeen[k] = st.frame;
            return int(it->second);
        }
    }
    return -1;
}

UsumModel::Model& LocalModel() {
    return st.localModel;
}

int AddHeroPart(UsumModel::Part&& part, u32 signature) {
    UsumModel::Model& m = st.localModel;
    if (part.loaders[0] < 0 && part.index < 0) {
        return -1;
    }
    part.content = UsumModel::ContentOf(m, part);
    // The same part as one recorded before (the hero loaded again elsewhere in memory): its number.
    for (size_t k = 0; k < m.parts.size(); k++) {
        if (m.parts[k].content == part.content) {
            st.signatureToId[signature] = m.parts[k].id;
            st.partSeen[k] = st.frame;
            return int(m.parts[k].id);
        }
    }
    if (m.parts.size() >= 64) {
        return -1;
    }
    // A number no part has now, so that a pose never names an older part by mistake.
    u32 id = st.nextId;
    for (int tries = 0; tries < 250; tries++) {
        id = id % 250 + 1;
        bool used = false;
        for (const auto& q : m.parts) {
            used = used || q.id == id;
        }
        if (!used) {
            break;
        }
    }
    st.nextId = id;
    part.id = id;
    m.parts.push_back(std::move(part));
    st.partSeen.push_back(st.frame);
    st.signatureToId[signature] = id;
    st.localVersion++;
    st.localChanged = st.frame;
    return int(id);
}

void TagHeroPart(int part) {
    st.currentPart = part;
    if (part <= 0 || part > 250 || st.capture.size() != size_t(st.heroDrawThisFrame + 1)) {
        return;
    }
    PoseDraw& d = st.capture.back();
    d.vertices = (d.vertices & 0xFFFFFF) | (u32(part) << 24);
}

// A draw of the frame's main picture: it writes depth (test on, depth written, the buffer's depth
// writable).  The 6th generation draws first, outdoors, other passes of its own around the hero
// (15 or 16 draws, no depth written) whose picture never reaches the screen as it is.
bool WritesDepth(const UsumModel::Part& part) {
    const u32 depth = part.regs[0x107];
    return (depth & 1) && (depth & 0x1000) && part.regs[0x115] != 0;
}

bool PartnerModelDraws(int partner, const Pica::Uniforms& u, std::vector<UsumModel::Draw>& draws) {
    (void)u;
    if (!st.realModel || partner < 0 || partner >= kSeats) {
        return false;
    }
    Partner& p = st.partners[partner];
    // Anything missing (their model, part of it, their pose): the old way, never nobody.
    if (!p.remote || !p.remote->installed || !p.known || !SameArea(p, st.ownZone, st.ownX, st.ownZ)) {
        return false;
    }
    if (p.modelFrame == st.frame) {
        return true;                     // already drawn whole at this frame's first part
    }
    if (!StillInstalled(*p.remote)) {
        p.remote->installed = false;     // FrameUpdate puts it back
        return false;
    }
    const bool posed = st.frame - p.poseFrame < 60 && !p.pose.empty();
    if (!posed) {
        return false;
    }
    const Remote& r = *p.remote;
    const UsumModel::Model& m = r.model;
    for (const PoseDraw& d : p.pose) {
        const int at = d.vertices >> 24 ? r.byId[d.vertices >> 24] : -1;
        if (at < 0 || (m.parts[at].vertices & 0xFFFFFF) != (d.vertices & 0xFFFFFF)) {
            return false;                // a part their model does not have yet
        }
    }
    // The 6th generation: their hero joins our main picture, at our first part that writes depth
    // (outdoors in X the hero's first draws belong to another pass: their parts drawn there were
    // never seen, 2026-12-01).  Before it, nothing drawn and not the old way either.
    size_t first = 0;
    if (gGen7->worldBones) {
        const UsumModel::Part* ours = nullptr;
        for (const UsumModel::Part& q : st.localModel.parts) {
            if (st.currentPart > 0 && q.id == u32(st.currentPart)) {
                ours = &q;
            }
        }
        if (!ours || !WritesDepth(*ours)) {
            return true;
        }
        // Their own draws before their first part that writes depth: that other pass, left out.
        while (first < p.pose.size() && !WritesDepth(m.parts[r.byId[p.pose[first].vertices >> 24]])) {
            first++;
        }
        if (first == p.pose.size()) {
            first = 0;
        }
    }
    p.modelFrame = st.frame;
    float rootView[3][4];
    Multiply(st.boneView, p.root, rootView);
    for (size_t k = first; k < p.pose.size(); k++) {
        const PoseDraw& d = p.pose[k];
        const UsumModel::Part& part = m.parts[r.byId[d.vertices >> 24]];
        // The 6th generation records with the hero draws that read the position alone (one vertex
        // input: no bones, no normal, not the body).  Their program keeps its own matrices in c0-c6,
        // c32-c35 and c64-c69, where the bones are written here: drawn again, they covered the whole
        // screen with stretched triangles (the girl's room dark and banded, X, 2026-12-01; their
        // model drawn 300 times then never: the room whole again).  The body's parts, each with its
        // own program, are the hero.
        if (gGen7->worldBones && (part.regs[0x2B9] & 0xF) == 0) {
            continue;
        }
        UsumModel::Draw& out = draws.emplace_back();
        out.model = &m;
        out.part = &part;
        out.mask = d.mask;
        out.firstBone = kFirstBone;
        // The camera stays ours: the projection, and the view where the bones are in the world.
        for (int row = 86; row <= 89; row++) {
            out.ours[row] = true;
        }
        if (gGen7->worldBones) {
            for (int row = 90; row <= 92; row++) {
                out.ours[row] = true;
            }
        }
        for (int b = 0; b < std::min(kBones, kPaletteSize); b++) {
            if (d.mask & (1u << b)) {
                Multiply(rootView, d.bones[b], out.bones[b]);
            }
        }
    }
    st.poseParts += int(draws.size());
    st.heroDrawn = true;
    st.heroMoved += int(draws.size());
    return true;
}

std::string ModelDebug() {
    std::string s = std::string(st.realModel ? "" : "(vrai modele coupe) ") + "local v" + std::to_string(st.localVersion) + " (" +
                    Describe(st.localModel) + ") | " + st.modelNote + " | blocs en memoire " + std::to_string(st.pools.size());
    for (int k = 0; k < kSeats; k++) {
        const Partner& p = st.partners[k];
        if (p.remote) {
            s += " | p" + std::to_string(k) + " modele=" + (p.remote->installed ? "installe" : p.remote->failed ? "echec" : "en attente") +
                 " parties=" + std::to_string(p.remote->model.parts.size()) + " vrai=" + std::to_string(st.frame - p.modelFrame < 5 ? 1 : 0);
        }
    }
    {
        std::lock_guard g(st.lock);
        s += " | envoi " + std::to_string(st.modelSent) + "/" + std::to_string(st.modelOut.size());
        for (int k = 0; k < kSeats; k++) {
            if (!st.inbox[k].modelBuf.empty()) {
                size_t have = 0;
                for (u8 b : st.inbox[k].modelHave) have += b;
                s += " | recu s" + std::to_string(k) + " " + std::to_string(have * 4096) + "/" + std::to_string(st.inbox[k].modelBuf.size());
            }
        }
    }
    return s;
}

bool MoveToPartner(int partner, Pica::Uniforms& u) {
    if (partner < 0 || partner >= kSeats) {
        return false;
    }
    Partner& p = st.partners[partner];
    if (!p.known || !SameArea(p, st.ownZone, st.ownX, st.ownZ)) {
        return false;
    }
    using F = decltype(u.f[0].w);
    // The player's own pose for this part, when the two heroes are drawn alike: walking when
    // they walk, still when they stand, whatever the local player does.  The game draws more
    // parts standing than walking: a part is found by its shape (vertex count), not its rank.
    bool posed = st.frame - p.poseFrame < 60 && !p.pose.empty();
    // Their pose fits our hero only when the two are alike (most of their parts have the vertex
    // count of one of ours): a boy and a girl are not, then our hero stands at their place, whole,
    // until their real model is here (never nobody).  Without the real model too: X, a boy and a
    // girl outdoors, only small parts alike, those alone drawn: nobody to see (VU au labo, 2026-11-21).
    if (posed && st.realModel) {
        // Avec le vrai modèle (7G par défaut) : la règle d'origine, inchangée (prouvée le 2026-11-18).
        size_t alike = 0;
        for (const PoseDraw& d : p.pose) {
            for (const UsumModel::Part& q : st.localModel.parts) {
                if ((q.vertices & 0xFFFFFF) == (d.vertices & 0xFFFFFF)) {
                    alike++;
                    break;
                }
            }
        }
        posed = alike * 2 >= p.pose.size();
    } else if (posed) {
        // Sans le vrai modèle (6G par défaut) : comparé aux formes de notre héros sur sa dernière image
        // complète, compté en sommets : un garçon et une fille en X n'ont en commun que de petites pièces
        // (54, 60, 240 sommets), pas le corps, et seules elles étaient dessinées.
        size_t alike = 0, total = 0;
        for (const PoseDraw& d : p.pose) {
            bool found = false;
            for (u32 shape : st.ownShapes) {
                found = found || shape == (d.vertices & 0xFFFFFF);
            }
            alike += found ? (d.vertices & 0xFFFFFF) : 0;
            total += d.vertices & 0xFFFFFF;
        }
        posed = alike * 4 >= total * 3;
    }
    int part = -1;
    if (posed) {
        const int rank = st.heroDrawThisFrame;
        const auto free = [&](int k) {
            return k >= 0 && k < int(p.pose.size()) && !(p.partsUsed & (1u << k)) &&
                   (p.pose[k].vertices & 0xFFFFFF) == (st.currentVertices & 0xFFFFFF);
        };
        if (free(rank)) {
            part = rank;
        } else {
            for (int k = 0; k < int(p.pose.size()) && part < 0; k++) {
                if (free(k)) {
                    part = k;
                }
            }
        }
        if (const char* lab = getenv("AZAHAR_LAB")) {
            static FILE* dbg = nullptr;
            static int lines = 0;
            if (!dbg) {
                dbg = fopen((std::string(lab) + "/pose.txt").c_str(), "w");
            }
            if (dbg && lines < 20000) {
                lines++;
                std::string theirs;
                for (const PoseDraw& d : p.pose) {
                    theirs += std::to_string(d.vertices) + ":" + std::to_string(d.mask) + " ";
                }
                fprintf(dbg, "%u p%d rank=%d mine=%u:%u -> %d age=%u bytes=%d [%s]\n", st.frame, partner, st.heroDrawThisFrame,
                        st.currentVertices, st.capture.empty() ? 0u : st.capture.back().mask, part, st.frame - p.poseFrame,
                        st.poseBytes, theirs.c_str());
                fflush(dbg);
            }
        }
        if (part < 0) {
            return false;   // a part this player does not show now: better none than the local player's
        }
        p.partsUsed |= 1u << part;
    }
    if (posed) {
        const PoseDraw& d = p.pose[part];
        float rootView[3][4];
        Multiply(st.boneView, p.root, rootView);
        for (int b = 0; b < kBones; b++) {
            if (!(d.mask & (1u << b))) {
                continue;
            }
            float m[3][4];
            Multiply(rootView, d.bones[b], m);
            for (int row = 0; row < 3; row++) {
                auto& v = u.f[kFirstBone + b * 3 + row];
                v.x = F::FromFloat32(m[row][0]);
                v.y = F::FromFloat32(m[row][1]);
                v.z = F::FromFloat32(m[row][2]);
                v.w = F::FromFloat32(m[row][3]);
            }
        }
        st.poseParts++;
        st.heroDrawn = true;
        st.heroMoved++;
        return true;
    }
    // The partner's place, relative to the player, in view space.
    const float dx = p.shownX - st.ownX, dy = p.shownY - st.ownY, dz = p.shownZ - st.ownZ;
    const float vx = st.boneView[0][0] * dx + st.boneView[0][1] * dy + st.boneView[0][2] * dz;
    const float vy = st.boneView[1][0] * dx + st.boneView[1][1] * dy + st.boneView[1][2] * dz;
    const float vz = st.boneView[2][0] * dx + st.boneView[2][1] * dy + st.boneView[2][2] * dz;
    // The player, in view space: the bones turn around them.
    const float px = st.boneView[0][0] * st.ownX + st.boneView[0][1] * st.ownY + st.boneView[0][2] * st.ownZ + st.boneView[0][3];
    const float py = st.boneView[1][0] * st.ownX + st.boneView[1][1] * st.ownY + st.boneView[1][2] * st.ownZ + st.boneView[1][3];
    const float pz = st.boneView[2][0] * st.ownX + st.boneView[2][1] * st.ownY + st.boneView[2][2] * st.ownZ + st.boneView[2][3];
    // A turn about the vertical axis, by the difference of the two characters' headings,
    // taken into view space: Rv = V * Ry * V^T.
    const float delta = st.yawKnown ? p.yaw - st.ownYaw : 0.0f;
    const float c = std::cos(delta), sn = std::sin(delta);
    const float ry[3][3] = { { c, 0, sn }, { 0, 1, 0 }, { -sn, 0, c } };
    float vr[3][3], rv[3][3];
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            vr[i][j] = 0;
            for (int k = 0; k < 3; k++) {
                vr[i][j] += st.boneView[i][k] * ry[k][j];
            }
        }
    }
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            rv[i][j] = 0;
            for (int k = 0; k < 3; k++) {
                rv[i][j] += vr[i][k] * st.boneView[j][k];
            }
        }
    }
    for (int b = 0; b < kPaletteSize; b++) {
        if (!IsBone(u, b)) {
            continue;
        }
        float m[3][4];
        for (int row = 0; row < 3; row++) {
            const auto& v = u.f[kFirstBone + b * 3 + row];
            m[row][0] = v.x.ToFloat32();
            m[row][1] = v.y.ToFloat32();
            m[row][2] = v.z.ToFloat32();
            m[row][3] = v.w.ToFloat32();
        }
        const float t[3] = { m[0][3] - px, m[1][3] - py, m[2][3] - pz };
        const float pv[3] = { px + vx, py + vy, pz + vz };
        for (int row = 0; row < 3; row++) {
            auto& v = u.f[kFirstBone + b * 3 + row];
            v.x = F::FromFloat32(rv[row][0] * m[0][0] + rv[row][1] * m[1][0] + rv[row][2] * m[2][0]);
            v.y = F::FromFloat32(rv[row][0] * m[0][1] + rv[row][1] * m[1][1] + rv[row][2] * m[2][1]);
            v.z = F::FromFloat32(rv[row][0] * m[0][2] + rv[row][1] * m[1][2] + rv[row][2] * m[2][2]);
            v.w = F::FromFloat32(rv[row][0] * t[0] + rv[row][1] * t[1] + rv[row][2] * t[2] + pv[row]);
        }
    }
    st.heroDrawn = true;
    st.heroMoved++;
    return true;
}

// ---------------------------------------------------------------------------
// The roulette mod: hold Select for half a second, bet the game's money.  The rules and the
// drawing are shared with the other emulators (CoopRoulette.h); here are the keys, from the
// HID update, and where Ultra Sun and Ultra Moon keep the money.
// ---------------------------------------------------------------------------

namespace {

// The save lives in memory as one object per block of the save file, each a virtual table
// followed by the block (PKHeX's SaveBlockAccessor7USUM).  The Misc block (0x1FC bytes, money
// at +4) comes right after UnionPokemon (0x30C) and before FieldMenu (0x4C), ConfigSave (4)
// and GameTime: that run of virtual tables, a fixed distance apart, marks it.
// (gGen7: UnionPokemon's object before Misc's, then FieldMenu, ConfigSave and GameTime in USUM.)
constexpr u32 kMoneyInMisc = 8;        // after the virtual table, at +4 in the block
constexpr u32 kMoneyMax = 9999999;

// Two virtual tables of the save's blocks: both code addresses, close to each other (in Ultra
// Moon they all lie within 0x400 of one another).
bool SameModule(u32 a, u32 b) {
    const auto code = [](u32 v) { return v >= 0x00100000 && v < 0x01000000 && v % 4 == 0; };
    return code(a) && code(b) && (a > b ? a - b : b - a) < 0x2000;
}

// The player's party holds a Pokemon: a game is loaded (on the title screen it is empty, and
// the money there is not the save's).  Below, with the party's array.
bool UsumPartyLoaded(Core::System& system);

// The battle on the spot (below, with the trade's state): whether it can start, start it against
// another player's party, and how it went.
bool UsumBattleCan();
bool UsumBattleStart(const std::vector<CoopTrade::Mon>& theirs, const std::string& name);
int UsumBattleOutcome();
// The real one against one (UsumDuel, below): the link's words between the two games.
void UsumDuelRole(int id);
bool UsumDuelOut(std::vector<u8>& out);
void UsumDuelIn(const std::vector<u8>& data);
void UsumDuelGone();
void UsumDuelNew();

class UsumMoney : public CoopRoulette::Money {
public:
    Core::System* system = nullptr;
    bool usum = false;
    u32 misc = 0;        // Misc's object, once found
    u32 vtable = 0;
    int wait = 0;        // frames before the next search, after a failed one

    bool read(uint32_t& value) override {
        if (!locate()) {
            return false;
        }
        value = system->Memory().Read32(misc + kMoneyInMisc);
        return true;
    }

    bool write(uint32_t value) override {
        if (!locate()) {
            return false;
        }
        system->Memory().Write32(misc + kMoneyInMisc, std::min<u32>(value, kMoneyMax));
        return true;
    }

    uint32_t maximum() const override {
        return kMoneyMax;
    }

    // No play time in memory that runs: the computer's seconds, while a game is loaded.
    bool timed() const override {
        return true;
    }
    bool clock(uint32_t& seconds) override {
        if (!system || !usum || !UsumPartyLoaded(*system)) {
            return false;
        }
        seconds = u32(std::chrono::duration_cast<std::chrono::seconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count());
        return true;
    }

    const char* missing() const override {
        return usum ? "ARGENT INTROUVABLE ICI" : "JEU NON PRIS EN CHARGE";
    }

    void tick() {
        if (wait > 0) {
            wait--;
        }
    }

    // Misc's object (virtual table, then the block), 0 when it cannot be found now.
    u32 Located() {
        return locate() ? misc : 0;
    }

private:
    static bool IsCode(u32 v) {
        return v >= 0x00100000 && v < 0x01000000 && v % 4 == 0;
    }

    bool Fits(Memory::MemorySystem& memory, const Kernel::Process& process, u32 a) const {
        if (!gGen7->miscBefore || a < gGen7->miscBefore || !memory.IsValidVirtualAddress(process, a - gGen7->miscBefore) ||
            !memory.IsValidVirtualAddress(process, a + gGen7->miscNext[2])) {
            return false;
        }
        // The blocks' virtual tables sit together in the game's code: text in UTF-16 also looks
        // like a run of code addresses (seen in Ultra Moon, before the real Misc existed).
        const u32 own = memory.Read32(a);
        if (!IsCode(own) || !SameModule(own, memory.Read32(a - gGen7->miscBefore))) {
            return false;
        }
        for (u32 next : gGen7->miscNext) {
            if (!SameModule(own, memory.Read32(a + next))) {
                return false;
            }
        }
        return memory.Read32(a + kMoneyInMisc) <= kMoneyMax;
    }

    bool locate() {
        if (!system || !usum) {
            return false;
        }
        auto process = system->Kernel().GetCurrentProcess();
        if (!process) {
            return false;
        }
        auto& memory = system->Memory();
        if (gGen7->moneyAt) {
            // The 6th generation: the money has a fixed place (no search).  Not while no game is
            // loaded (the title screen's money is not the save's).
            if (!memory.IsValidVirtualAddress(*process, gGen7->moneyAt) || !memory.IsValidVirtualAddress(*process, gGen7->moneyAt + 7) ||
                !UsumPartyLoaded(*system) || memory.Read32(gGen7->moneyAt) > kMoneyMax) {
                misc = 0;
                return false;
            }
            misc = gGen7->moneyAt - kMoneyInMisc;
            return true;
        }
        if (misc && Fits(memory, *process, misc) && memory.Read32(misc) == vtable) {
            return true;
        }
        misc = 0;
        if (wait > 0) {
            return false;
        }
        wait = 60;
        // The game's heap: the save is allocated early, near 0x33010000 in Ultra Moon.
        const u32 ranges[2][2] = {{0x32F00000, 0x33300000}, {0x30000000, 0x38000000}};
        for (const auto& r : ranges) {
            for (u32 page = r[0]; page < r[1]; page += Memory::CITRA_PAGE_SIZE) {
                const u8* p = memory.GetPointer(page);
                if (!p) {
                    continue;
                }
                for (u32 o = 0; o < Memory::CITRA_PAGE_SIZE; o += 4) {
                    u32 v;
                    memcpy(&v, p + o, 4);
                    if (IsCode(v) && Fits(memory, *process, page + o)) {
                        misc = page + o;
                        vtable = v;
                        return true;
                    }
                }
            }
        }
        return false;
    }
};

struct RouletteState {
    CoopBlackjack::Casino roulette;
    bool configured = false;
    UsumMoney money;
    u32 realKeys = 0;    // from the HID update, in PadState bits
    bool titleKnown = false;
    bool drawn = false;
};
RouletteState rt;

// PadState: bits 0-11 as CoopRoulette's keys (A, B, Select, Start, Right, Left, Up, Down, R,
// L, X, Y); the circle pad's directions in 28-31, used as the arrows too.
u32 RouletteKeys(u32 pad) {
    u32 keys = pad & 0x3FF;
    if (pad & (1u << 28)) keys |= CoopRoulette::KeyRight;
    if (pad & (1u << 29)) keys |= CoopRoulette::KeyLeft;
    if (pad & (1u << 30)) keys |= CoopRoulette::KeyUp;
    if (pad & (1u << 31)) keys |= CoopRoulette::KeyDown;
    return keys;
}

// Whether the game is Ultra Sun or Ultra Moon, read once: where Misc can be looked for.
void KnowTitle(Core::System& system) {
    if (!rt.titleKnown) {
        u64 title = 0;
        if (system.GetAppLoader().ReadProgramId(title) == Loader::ResultStatus::Success) {
            rt.titleKnown = true;
            if (const Gen7Game* g = GameOf(title)) {
                gGen7 = g;
                gTitle = title;
                rt.money.usum = true;
            }
        }
    }
}

void RouletteFrame(Core::System& system, bool coopShown) {
    if (!rt.configured) {
        rt.roulette.configure();
        rt.configured = true;
    }
    KnowTitle(system);
    rt.money.system = &system;
    rt.money.tick();
    rt.roulette.filter(RouletteKeys(rt.realKeys), rt.money);
    rt.drawn = rt.roulette.showing() && !st.pixels.empty();
    if (!rt.drawn) {
        return;
    }
    if (!coopShown) {
        std::fill(st.pixels.begin(), st.pixels.end(), 0);
    }
    rt.roulette.draw(kOverlayWidth, kOverlayHeight, [](int x, int y, u8 r, u8 g, u8 b) {
        st.pixels[y * kOverlayWidth + x] = Rgba(r, g, b);
    });
    st.hasPixels = true;
}

} // namespace

// ---------------------------------------------------------------------------
// The Soul Link and level cap mods (POKECOOP_MODS=soullink, plafond).  The rules, the saved
// state and the banners are shared with the other emulators (CoopNuzlocke.h); here is where
// Ultra Sun and Ultra Moon keep the party and the island challenge's progress.
// ---------------------------------------------------------------------------

namespace {

// The live party (measured in Ultra Moon, 2026-11-05): an array of six pointers, then the count
// (u8 at +0x18).  Each pointer is a Pokemon object: its virtual table, at +4 the address of its
// stored PK7 (0xE8 bytes, encrypted, 0x40 further in the object), at +8 the address of its party
// stats (0x1C bytes, encrypted from the encryption constant as PKHeX does for 0xE8-0x103).  An
// empty slot holds a blank encrypted PK7.  The save block PokePartySave is only filled from it
// when the game saves.  In Ultra Moon the array was at 0x33F7F9B8, the first PK7 at 0x33F7FA44.
constexpr u32 kPartyCountInArray = 0x18;
constexpr u32 kDataInObject = 4;
constexpr u32 kStatsInObject = 8;
constexpr u32 kDataOffset = 0x40;
constexpr u32 kStatsSize = UsumPk7::kPartySize - UsumPk7::kStoredSize;
// Other arrays of the same kind exist (the opponents' parties, one right after it, seen empty
// while the game was writing the starter into the player's): only the measured address is
// trusted, never a search, so another party is never taken for the player's.
// The party's array: gGen7->partyKnown.
// Misc+0x08 (PKHeX Misc7.Stamps): the trainer passport's stamps from bit 4; stamps 1 to 4 are
// the trial completions of Melemele, Akala, Ula'ula and Poni, each given with the grand trial.
constexpr u32 kStampsInMisc = 4 + 0x08;

class UsumGame : public CoopNuzlocke::Game {
public:
    // The player's party is in memory and holds a Pokemon.
    static bool Loaded(Core::System& system) {
        auto process = system.Kernel().GetCurrentProcess();
        return process && Fits(system.Memory(), *process, gGen7->partyKnown) &&
               system.Memory().Read8(gGen7->partyKnown + kPartyCountInArray) > 0;
    }

    Core::System* system = nullptr;
    u32 misc = 0;              // Misc's object this frame (0: not found)
    u32 partyAt = 0;           // the party's array of six pointers, once found
    int count = 0;
    struct Slot {
        u32 data = 0;                       // where its stored PK7 is
        u32 stats = 0;                      // where its party stats are
        u8 raw[UsumPk7::kPartySize];
        u8 plain[UsumPk7::kPartySize];
        UsumPk7::Form form = UsumPk7::Form::None;
        u8 previous[UsumPk7::kPartySize];   // the raw bytes of the frame before
        bool previousKnown = false;
    };
    Slot slots[6];
    int writes = 0, refused = 0;

    bool party(CoopNuzlocke::Mon (&out)[6], int& n) override {
        n = 0;
        if (!locate()) {
            forget();
            return false;
        }
        auto& memory = system->Memory();
        count = memory.Read8(partyAt + kPartyCountInArray);
        for (int i = 0; i < count; i++) {
            Slot& s = slots[i];
            const u32 object = memory.Read32(partyAt + 4 * i);
            const u32 data = memory.Read32(object + kDataInObject);
            const u32 stats = memory.Read32(object + kStatsInObject);
            const bool hadRaw = s.form != UsumPk7::Form::None && s.data == data && s.stats == stats;
            if (hadRaw) {
                memcpy(s.previous, s.raw, sizeof(s.raw));
            }
            s.data = data;
            s.stats = stats;
            ReadPokemon(memory, data, stats, s.raw);
            s.form = UsumPk7::Decode(s.raw, s.plain);
            s.previousKnown = hadRaw;
            if (s.form == UsumPk7::Form::None || !UsumPk7::Plausible(s.plain)) {
                s.form = UsumPk7::Form::None;
                s.previousKnown = false;
                return false;   // one slot unreadable: nothing is decided this frame
            }
            CoopNuzlocke::Mon& m = out[i];
            const u8* d = s.plain;
            m.id = u64(UsumPk7::Pid(d)) | (u64(UsumPk7::EncryptionConstant(d)) << 32);
            m.species = UsumPk7::Species(d);
            m.location = UsumPk7::MetLocation(d);
            m.egg = UsumPk7::IsEgg(d);
            m.level = UsumPk7::Level(d);
            m.hp = UsumPk7::Hp(d);
            m.maxHp = UsumPk7::MaxHp(d);
            m.exp = UsumPk7::Exp(d);
            m.growth = 0xFF;
        }
        n = count;
        return true;
    }

    bool setHp(int slot, uint16_t hp) override {
        return write(slot, [hp](u8* d) {
            if (hp > UsumPk7::MaxHp(d)) {
                return false;
            }
            UsumPk7::SetHp(d, hp);
            return true;
        }, [hp](const u8* d) { return UsumPk7::Hp(d) == hp; });
    }

    bool setExp(int slot, uint32_t exp) override {
        return write(slot, [exp](u8* d) {
            if (exp > UsumPk7::kMaxExp) {
                return false;
            }
            UsumPk7::SetExp(d, exp);
            return true;
        }, [exp](const u8* d) { return UsumPk7::Exp(d) == exp; });
    }

    int badges() override {
        if (!misc) {
            return -1;
        }
        if (gGen7->moneyAt) {
            const u32 bits = system->Memory().Read8(gGen7->moneyAt + 4);
            int n = 0;
            for (int b = 0; b < 8; b++) {
                n += (bits >> b) & 1;
            }
            return n;
        }
        const u32 raw = system->Memory().Read32(misc + kStampsInMisc);
        int n = 0;
        for (int stamp = 1; stamp <= 4; stamp++) {
            n += (raw >> (4 + stamp)) & 1;
        }
        return n;
    }

    // A whole Pokemon from another game (a trade) in place of the one in that slot, as read by
    // the last party(): raw is encrypted, the way the games keep it.  Written only over a
    // Pokemon the game holds encrypted and that has not changed since, then read back.
    bool replace(int slot, const u8* raw) {
        if (slot < 0 || slot >= count || !partyAt || !system) {
            return false;
        }
        Slot& s = slots[slot];
        auto& memory = system->Memory();
        u8 now[UsumPk7::kPartySize];
        ReadPokemon(memory, s.data, s.stats, now);
        u8 plain[UsumPk7::kPartySize];
        if (s.form != UsumPk7::Form::Encrypted || memcmp(now, s.raw, sizeof(now)) != 0 ||
            UsumPk7::Decode(raw, plain) != UsumPk7::Form::Encrypted || !UsumPk7::Plausible(plain)) {
            refused++;
            return false;
        }
        memory.WriteBlock(s.data, raw, UsumPk7::kStoredSize);
        memory.WriteBlock(s.stats, raw + UsumPk7::kStoredSize, kStatsSize);
        u8 readBack[UsumPk7::kPartySize];
        ReadPokemon(memory, s.data, s.stats, readBack);
        if (memcmp(readBack, raw, sizeof(readBack)) != 0) {
            memory.WriteBlock(s.data, now, UsumPk7::kStoredSize);      // should never happen: the one that was there
            memory.WriteBlock(s.stats, now + UsumPk7::kStoredSize, kStatsSize);
            refused++;
            return false;
        }
        memcpy(s.raw, raw, sizeof(s.raw));
        memcpy(s.previous, raw, sizeof(s.previous));
        memcpy(s.plain, plain, sizeof(s.plain));
        s.previousKnown = false;
        writes++;
        return true;
    }

private:
    // The stored PK7 and the party stats, side by side as one 0x104-byte PK7.
    static void ReadPokemon(Memory::MemorySystem& memory, u32 data, u32 stats, u8* raw) {
        memory.ReadBlock(data, raw, UsumPk7::kStoredSize);
        memory.ReadBlock(stats, raw + UsumPk7::kStoredSize, kStatsSize);
    }

    void forget() {
        for (Slot& s : slots) {
            s.form = UsumPk7::Form::None;
            s.previousKnown = false;
        }
    }

    // The party's array at a: six Pokemon objects of the same class, each pointing at its PK7
    // inside itself, a count of 0 to 6, and every Pokemon of the count decoding to sane values.
    static bool Fits(Memory::MemorySystem& memory, const Kernel::Process& process, u32 a) {
        if (!memory.IsValidVirtualAddress(process, a) || !memory.IsValidVirtualAddress(process, a + kPartyCountInArray)) {
            return false;
        }
        u32 vtable = 0;
        for (int i = 0; i < 6; i++) {
            const u32 object = memory.Read32(a + 4 * i);
            if (object % 4 || !memory.IsValidVirtualAddress(process, object) ||
                !memory.IsValidVirtualAddress(process, object + kDataOffset + UsumPk7::kStoredSize - 1)) {
                return false;
            }
            const u32 own = memory.Read32(object);
            const u32 stats = memory.Read32(object + kStatsInObject);
            if (memory.Read32(object + kDataInObject) != object + kDataOffset || (i ? own != vtable : !SameModule(own, own)) ||
                stats % 4 || !memory.IsValidVirtualAddress(process, stats) ||
                !memory.IsValidVirtualAddress(process, stats + kStatsSize - 1)) {
                return false;
            }
            vtable = own;
        }
        const int n = memory.Read8(a + kPartyCountInArray);
        if (n > 6) {
            return false;
        }
        for (int i = 0; i < 6; i++) {
            u8 raw[UsumPk7::kPartySize], plain[UsumPk7::kPartySize];
            const u32 object = memory.Read32(a + 4 * i);
            ReadPokemon(memory, object + kDataOffset, memory.Read32(object + kStatsInObject), raw);
            const UsumPk7::Form form = UsumPk7::Decode(raw, plain);
            // In the count: a Pokemon.  Beyond: a Pokemon or the blank one (encryption constant 0).
            if (i < n ? form == UsumPk7::Form::None || !UsumPk7::Plausible(plain)
                      : form == UsumPk7::Form::None && UsumPk7::Rd32(raw) != 0) {
                return false;
            }
        }
        return true;
    }

    bool locate() {
        partyAt = 0;
        if (!system) {
            return false;
        }
        auto process = system->Kernel().GetCurrentProcess();
        if (!process || !Fits(system->Memory(), *process, gGen7->partyKnown)) {
            return false;
        }
        partyAt = gGen7->partyKnown;
        return true;
    }

    // Decrypt, change, encrypt, write, read back.  Never written: data the game holds in clear
    // (it is working on it), data that moved since the frame before, or a change refused.
    template <typename Change, typename Check>
    bool write(int slot, Change change, Check check) {
        if (slot < 0 || slot >= count || !partyAt || !system) {
            return false;
        }
        Slot& s = slots[slot];
        auto& memory = system->Memory();
        u8 now[UsumPk7::kPartySize];
        ReadPokemon(memory, s.data, s.stats, now);
        if (s.form != UsumPk7::Form::Encrypted || !s.previousKnown || memcmp(now, s.raw, sizeof(now)) != 0 ||
            memcmp(s.previous, s.raw, sizeof(now)) != 0) {
            refused++;
            return false;
        }
        u8 plain[UsumPk7::kPartySize];
        if (UsumPk7::Decode(now, plain) != UsumPk7::Form::Encrypted || !change(plain)) {
            refused++;
            return false;
        }
        u8 encrypted[UsumPk7::kPartySize];
        memcpy(encrypted, plain, sizeof(plain));
        UsumPk7::Encrypt(encrypted);
        u8 verify[UsumPk7::kPartySize];
        if (UsumPk7::Decode(encrypted, verify) != UsumPk7::Form::Encrypted || !UsumPk7::Plausible(verify) || !check(verify) ||
            UsumPk7::EncryptionConstant(verify) != UsumPk7::EncryptionConstant(s.plain) ||
            UsumPk7::Species(verify) != UsumPk7::Species(s.plain)) {
            refused++;
            return false;
        }
        // Only the part that changed: the stored PK7 (EXP) or the party stats (HP).
        if (memcmp(encrypted, now, UsumPk7::kStoredSize) != 0) {
            memory.WriteBlock(s.data, encrypted, UsumPk7::kStoredSize);
        }
        if (memcmp(encrypted + UsumPk7::kStoredSize, now + UsumPk7::kStoredSize, kStatsSize) != 0) {
            memory.WriteBlock(s.stats, encrypted + UsumPk7::kStoredSize, kStatsSize);
        }
        u8 readBack[UsumPk7::kPartySize];
        ReadPokemon(memory, s.data, s.stats, readBack);
        if (memcmp(readBack, encrypted, sizeof(readBack)) != 0) {
            refused++;
            return false;
        }
        memcpy(s.raw, encrypted, sizeof(encrypted));
        memcpy(s.previous, encrypted, sizeof(encrypted));
        memcpy(s.plain, plain, sizeof(plain));
        writes++;
        return true;
    }
};

bool UsumPartyLoaded(Core::System& system) {
    return UsumGame::Loaded(system);
}

struct NuzlockeState {
    bool configured = false;
    CoopNuzlocke::Engine engine;
    UsumGame game;
    bool peerWasUp = false;
    std::vector<u8> waiting[kSeats];   // each seat's latest Soul Link message, until its name is known
};
NuzlockeState nz;

bool CoopBattleOn();

void NuzlockeFrame(Core::System& system, bool overlayShown) {
    if (!nz.configured) {
        nz.configured = true;
        nz.engine.configure();
    }
    // Where Misc is: the roulette's search, shared.
    KnowTitle(system);
    rt.money.system = &system;
    if (!st.roulette) {
        rt.money.tick();
    }
    nz.game.system = &system;
    nz.game.misc = rt.money.Located();
    // A battle between players counts for nothing (as on the GBA): the rules sleep, nothing is sent
    // or read, until the mod has given the teams back (Ultra Sun, 2026-12-01: a lost duel marked
    // both of J0's Pokemon dead without this).  The other players' messages wait in st.soulIn.
    if (CoopBattleOn()) {
        return;
    }
    nz.engine.frame(nz.game);

    // The other players: what they said, and ours when it is due.
    bool linkUp = false, resend = false;
    std::deque<std::pair<int, std::vector<u8>>> received;
    {
        std::lock_guard g(st.lock);
        linkUp = st.linkUp;
        resend = st.soulResend;
        st.soulResend = false;
        received.swap(st.soulIn);
    }
    if ((linkUp && !nz.peerWasUp) || resend) {
        nz.engine.peerJoined();
    }
    nz.peerWasUp = linkUp;
    // Each message is a player's whole state: the latest one waits for the player's name (their
    // first position), so their Pokemon are never filed under nobody.
    for (std::pair<int, std::vector<u8>>& m : received) {
        if (m.first >= 0 && m.first < kSeats) {
            nz.waiting[m.first].swap(m.second);
        }
    }
    for (int s = 0; s < kSeats; s++) {
        if (nz.waiting[s].empty()) {
            continue;
        }
        if (!linkUp) {
            nz.waiting[s].clear();
        } else if (st.partners[s].known && !st.partners[s].name.empty()) {
            nz.engine.receive(nz.waiting[s].data(), nz.waiting[s].size(), st.partners[s].name);
            nz.waiting[s].clear();
        }
    }
    std::vector<u8> out = nz.engine.outgoing();
    if (!out.empty() && linkUp) {
        std::lock_guard g(st.lock);
        st.soulOut.swap(out);
        st.soulDirty = true;
    }

    // The banner, over what the co-op or the roulette drew this frame (or alone).
    if (st.pixels.empty()) {
        return;
    }
    bool banner = false;
    nz.engine.draw(kOverlayWidth, kOverlayHeight, [&banner](int, int, u8, u8, u8) { banner = true; });
    if (!banner) {
        return;
    }
    if (!overlayShown) {
        std::fill(st.pixels.begin(), st.pixels.end(), 0);
    }
    nz.engine.draw(kOverlayWidth, kOverlayHeight, [](int x, int y, u8 r, u8 g, u8 b) {
        st.pixels[y * kOverlayWidth + x] = Rgba(r, g, b);
    });
    st.hasPixels = true;
}

// ---------------------------------------------------------------------------
// The menu between two players (CoopTrade.h): A on the field in front of another player opens
// it, to trade a Pokemon of the party or to be told how to battle.  The rules and the drawing
// are shared with the other emulators; here are the party (UsumGame) and who stands ahead.
// ---------------------------------------------------------------------------

// A PK7 nickname (UTF-16, 12 letters at 0x40) in UTF-8, for CoopTrade::caps.
std::string Pk7Nickname(const u8* d) {
    std::string out;
    for (int i = 0; i < 12; i++) {
        const u32 c = UsumPk7::Rd16(d + 0x40 + 2 * i);
        if (c == 0) {
            break;
        }
        if (c < 0x80) {
            out += char(c);
        } else if (c < 0x800) {
            out += char(0xC0 | (c >> 6));
            out += char(0x80 | (c & 0x3F));
        } else {
            out += char(0xE0 | (c >> 12));
            out += char(0x80 | ((c >> 6) & 0x3F));
            out += char(0x80 | (c & 0x3F));
        }
    }
    return out;
}

class UsumTrade : public CoopTrade::Game {
public:
    UsumGame mons;            // its own view of the party: the Nuzlocke mods may be off
    std::string evolvedName;  // the last received Pokemon's new species (a trade evolution)
    // The last received Pokemon, as it arrived (evolved or not), for the Pokedex: written there
    // by TradeFrame (UsumNews::Register), where the Pokedex is known.
    // Before a trade evolution too: the game registers the Pokemon received, then what it became.
    u8 received[UsumPk7::kPartySize], arrived[UsumPk7::kPartySize];
    bool toRegister = false, evolvedOnArrival = false;
    u32 personalAt = 0;       // the game's personal table (0x54 bytes a species) in memory, found once
    u8 entry[0x54];

    // The personal entry of a species (its form's), from the table the game keeps in memory:
    // found by Bulbasaur's and Ivysaur's entries, one after the other, in the linear heap.
    static const uint8_t* Personal(void* ctx, uint16_t species, uint8_t form) {
        UsumTrade* self = static_cast<UsumTrade*>(ctx);
        Core::System* system = self->mons.system;
        if (!system || species == 0 || species > UsumPk7::kMaxSpecies) {
            return nullptr;
        }
        auto process = system->Kernel().GetCurrentProcess();
        if (!process) {
            return nullptr;
        }
        auto& memory = system->Memory();
        static const u8 kBulbasaur[8] = {45, 49, 49, 45, 65, 65, 11, 3}, kIvysaur[6] = {60, 62, 63, 60, 80, 80};
        // Looked for again at the next trade evolution when not found (the game may not have
        // loaded it yet); once found, kept.
        if (!self->personalAt) {
            std::vector<u8> page(0x1000 + 0x60);
            for (u32 a = 0x30000000; a < 0x38000000 && !self->personalAt; a += 0x1000) {
                if (!memory.IsValidVirtualAddress(*process, a) || !memory.IsValidVirtualAddress(*process, a + 0x1000)) {
                    continue;
                }
                memory.ReadBlock(a, page.data(), page.size());
                for (u32 i = 0; i < 0x1000; i += 4) {
                    if (memcmp(&page[i], kBulbasaur, 8) == 0 && memcmp(&page[i + 0x54], kIvysaur, 6) == 0) {
                        self->personalAt = a + i - 0x54;
                        break;
                    }
                }
            }
        }
        if (!self->personalAt) {
            return nullptr;
        }
        u32 at = self->personalAt + u32(species) * 0x54;
        if (!memory.IsValidVirtualAddress(*process, at) || !memory.IsValidVirtualAddress(*process, at + 0x53)) {
            return nullptr;
        }
        memory.ReadBlock(at, self->entry, sizeof(self->entry));
        if (form > 0) {
            const u16 forms = UsumPk7::Rd16(self->entry + 0x1C);
            if (forms == 0 || form >= self->entry[0x20]) {
                return nullptr;
            }
            at = self->personalAt + (u32(forms) + form - 1) * 0x54;
            if (!memory.IsValidVirtualAddress(*process, at + 0x53)) {
                return nullptr;
            }
            memory.ReadBlock(at, self->entry, sizeof(self->entry));
        }
        return self->entry[0] ? self->entry : nullptr;
    }

    bool panelOpen = false;   // the casino has the keys this frame
    bool menuGuess = false;   // X was pressed and the hero has not moved since: the game's menu may be open
    float stillX = 0, stillZ = 0;

    // The game's menu (X) keeps the field on the top screen: it is taken as open from X until
    // the hero walks again.
    void keys(u32 pressed) {
        if (pressed & (1u << 10)) {
            menuGuess = true;
            stillX = st.ownX;
            stillZ = st.ownZ;
        } else if (menuGuess && (std::fabs(st.ownX - stillX) > 2.0f || std::fabs(st.ownZ - stillZ) > 2.0f)) {
            menuGuess = false;
        }
    }

    bool free() override {
        return st.usum && st.posOk && st.field && !st.gameBusy && !panelOpen && !menuGuess;
    }
    int facing() override {
        if (!st.field || !st.yawKnown) {
            return -1;
        }
        // About one step ahead (a square is 100 units), within a quarter turn of the way the hero looks.
        const float fx = std::sin(st.ownYaw), fz = std::cos(st.ownYaw);
        int best = -1;
        float bestGap = 1e9f;
        for (int s = 0; s < kSeats; s++) {
            const Partner& p = st.partners[s];
            if (!p.known || p.name.empty() || !SameArea(p, st.ownZone, st.ownX, st.ownZ) || std::fabs(p.y - st.ownY) > 80.0f * gUnit) {
                continue;
            }
            const float dx = p.x - st.ownX, dz = p.z - st.ownZ;
            const float gap = std::sqrt(dx * dx + dz * dz);
            const float ahead = (dx * fx + dz * fz) / std::max(gap, 1.0f);
            if (gap < 175.0f * gUnit && (gap < 45.0f * gUnit || ahead > 0.7f) && gap < bestGap) {
                best = s;
                bestGap = gap;
            }
        }
        return best;
    }
    std::string peerName(int seat) override {
        if (seat < 0 || seat >= kSeats || !st.partners[seat].known) {
            return std::string();
        }
        return st.partners[seat].name.empty() ? std::string("JOUEUR") : st.partners[seat].name;
    }
    bool party(std::vector<CoopTrade::Mon>& out) override {
        out.clear();
        CoopNuzlocke::Mon list[6];
        int n = 0;
        if (!mons.party(list, n) || n < 1) {
            return false;
        }
        for (int i = 0; i < n; i++) {
            const UsumGame::Slot& s = mons.slots[i];
            if (s.form != UsumPk7::Form::Encrypted) {
                return false;       // the game is working on it: asked again later
            }
            CoopTrade::Mon m;
            m.name = Pk7Nickname(s.plain);
            m.level = UsumPk7::Level(s.plain);
            m.egg = UsumPk7::IsEgg(s.plain);
            m.fit = !m.egg && UsumPk7::Hp(s.plain) > 0;
            m.data.assign(s.raw, s.raw + UsumPk7::kPartySize);
            out.push_back(std::move(m));
        }
        return true;
    }
    bool valid(const std::vector<uint8_t>& data) override {
        if (data.size() != UsumPk7::kPartySize) {
            return false;
        }
        u8 plain[UsumPk7::kPartySize];
        return UsumPk7::Decode(data.data(), plain) == UsumPk7::Form::Encrypted && UsumPk7::Plausible(plain);
    }
    bool give(int slot, const std::vector<uint8_t>& data) override {
        evolvedName.clear();
        if (!valid(data)) {
            return false;
        }
        std::vector<CoopTrade::Mon> now;
        if (!party(now) || slot >= int(now.size())) {
            return false;
        }
        // A trade evolution happens on arrival, as after the game's own trades.
        std::vector<uint8_t> in = data;
        u8 plain[UsumPk7::kPartySize], mine[UsumPk7::kPartySize];
        const char16_t* name = nullptr;
        // The 6th generation's personal table is not the 7th's: no evolution on arrival there yet.
        if (!gGen7->worldBones && UsumPk7::Decode(data.data(), plain) == UsumPk7::Form::Encrypted &&
            UsumPk7::Decode(now[size_t(slot)].data.data(), mine) == UsumPk7::Form::Encrypted &&
            UsumPk7::TradeEvolve(plain, UsumPk7::Species(mine), &UsumTrade::Personal, this, &name) && UsumPk7::Plausible(plain)) {
            UsumPk7::Encrypt(plain);
            in.assign(plain, plain + UsumPk7::kPartySize);
            for (const char16_t* c = name; c && *c; c++) {
                const u32 u = u32(*c);
                if (u < 0x80) {
                    evolvedName += char(u);
                } else {
                    evolvedName += char(0xC0 | (u >> 6));
                    evolvedName += char(0x80 | (u & 0x3F));
                }
            }
        }
        if (!mons.replace(slot, in.data())) {
            evolvedName.clear();
            return false;
        }
        toRegister = UsumPk7::Decode(in.data(), received) == UsumPk7::Form::Encrypted;
        evolvedOnArrival = !evolvedName.empty() && UsumPk7::Decode(data.data(), arrived) == UsumPk7::Form::Encrypted;
        return true;
    }
    std::string evolved() override {
        return evolvedName;
    }
    // COMBATTRE: a trainer battle led by the game against the other player's party, on the spot.
    bool canBattle() override { return free() && UsumBattleCan(); }
    bool startBattle(const std::vector<CoopTrade::Mon>& theirs, const std::string& name) override {
        return free() && UsumBattleStart(theirs, name);
    }
    int battleOutcome() override { return UsumBattleOutcome(); }
    void battleLinkRole(int id) override { UsumDuelRole(id); }
    bool battleLinkOut(std::vector<uint8_t>& out) override { return UsumDuelOut(out); }
    void battleLinkIn(const std::vector<uint8_t>& data) override { UsumDuelIn(data); }
    void battlePeerGone() override { UsumDuelGone(); }
    void battleLinkNew() override { UsumDuelNew(); }
    // The 7th generation's games hold the same records (PK7); the 6th's (PK6) only between them.
    uint32_t family() const override { return gGen7->worldBones ? 0x00060001 : 0x00070001; }
    // The bubbles are drawn over the names (CoopFrame).
    bool canEmote() override { return true; }
};

// What this player's game tells the others (CoopTrade::Session::news): a Pokemon caught, one
// evolved, an egg hatched, a grand trial passed.  Twice a second the Pokedex's "caught" flags,
// the party (by encryption constant) and the passport's stamps are read and compared with the
// last time.
//
// The Pokedex is the save's ZukanData block (PKHeX Zukan7): its object lies a few blocks before
// Misc's (0x1504 bytes in Ultra Moon), the block starting with 0x2F120F17, the caught flags at
// +0x88 (bit n - 1 for national number n).
constexpr u32 kZukanMagic = 0x2F120F17;
constexpr u32 kCaughtInZukan = 0x88;
constexpr u32 kCaughtSize = 0x68;
constexpr u32 kSeenInZukan = kCaughtInZukan + kCaughtSize;   // 4 regions (gender, shiny), then 4 "shown"
constexpr u32 kSeenSize = 0x8C;
constexpr u32 kLanguagesInZukan = 0x550;                     // 9 bits a species
constexpr u32 kZukanSize = 0xF78;

constexpr u16 kShedinja = 292;   // appears beside a Nincada that became Ninjask: never news of its own

// Evolutions to a smaller national number: the babies of generations 2 to 4, grown up.
bool EvolvesDown(u16 from, u16 to) {
    static const u16 kPairs[][2] = {
        {172, 25}, {173, 35}, {174, 39}, {236, 106}, {236, 107}, {238, 124}, {239, 125}, {240, 126}, {298, 183},
        {360, 202}, {406, 315}, {433, 358}, {438, 185}, {439, 122}, {440, 113}, {446, 143}, {458, 226},
    };
    for (const auto& p : kPairs) {
        if (p[0] == from && p[1] == to) {
            return true;
        }
    }
    return false;
}

class UsumNews {
public:
    u32 zukan = 0;           // the Pokedex block (after its object's virtual table), once found
    bool ready = false;
    int waiting() const { return int(caught.size()); }
    // A Pokemon received from another player, in the Pokedex as the games do after a trade
    // (PKHeX Zukan.SetDex): caught, seen as its gender and shininess, shown if nothing of the
    // species is, its language.  Forms count as the species' base form.  Not told as a capture.
    void Register(Memory::MemorySystem& memory, const Kernel::Process& process, const u8* d) {
        const u16 species = UsumPk7::Species(d);
        if (!zukan || species < 1 || species > UsumPk7::kMaxSpecies || UsumPk7::IsEgg(d) ||
            !memory.IsValidVirtualAddress(process, zukan + kZukanSize - 1) || memory.Read32(zukan) != kZukanMagic) {
            return;
        }
        const auto set = [&](u32 ofs, u32 bit) {
            const u32 at = zukan + ofs + bit / 8;
            memory.Write8(at, u8(memory.Read8(at) | (1u << (bit % 8))));
        };
        const auto get = [&](u32 ofs, u32 bit) { return (memory.Read8(zukan + ofs + bit / 8) >> (bit % 8)) & 1; };
        const u32 bit = species - 1u;
        const u32 region = ((d[0x1D] >> 1) & 1) | (UsumPk7::IsShiny(d) && species != 351 ? 2u : 0u);   // gender (genderless: male), shiny
        set(kCaughtInZukan, bit);
        set(kSeenInZukan + region * kSeenSize, bit);
        bool shown = false;
        for (u32 r = 0; r < 4; r++) {
            shown = shown || get(kSeenInZukan + (r + 4) * kSeenSize, bit);
        }
        if (!shown) {
            set(kSeenInZukan + (region + 4) * kSeenSize, bit);
        }
        const int lang = d[0xE3];   // 1 to 10, 6 unused: flags 0 to 8
        if (lang >= 1 && lang <= 10 && lang != 6) {
            set(kLanguagesInZukan, bit * 9 + u32(lang >= 7 ? lang - 2 : lang - 1));
        }
        quiet.push_back(species);
    }

    // Out of a room: what changes meanwhile is not told when back in one.
    void pause() {
        ready = false;
        caught.clear();
        quiet.clear();
    }

    void tick(CoopTrade::Session& session, UsumTrade& game) {
        if (++frames < 30) {
            return;
        }
        frames = 0;
        Core::System* system = game.mons.system;
        auto process = system ? system->Kernel().GetCurrentProcess() : nullptr;
        // (the party first: Misc is not looked for over the whole memory on the title screen)
        const u32 misc = process && UsumPartyLoaded(*system) ? rt.money.Located() : 0;
        if (!misc) {
            // Two seconds of it: the title screen, a save being loaded, start again after.  Less:
            // the game writing the party (a Pokemon joining it), asked again next time.
            if (++misses >= 4) {
                pause();
            }
            return;
        }
        misses = 0;
        auto& memory = system->Memory();
        if (!zukan || zukanMisc != misc || !memory.IsValidVirtualAddress(*process, zukan) || memory.Read32(zukan) != kZukanMagic) {
            zukan = Find(memory, *process, misc);
            zukanMisc = misc;
            if (!zukan) {
                pause();
                return;
            }
        }
        game.mons.misc = misc;
        const int stamps = game.mons.badges();
        CoopNuzlocke::Mon list[6];
        int count = 0;
        if (stamps < 0 || !game.mons.party(list, count)) {
            return;                 // the game is working on a Pokemon: asked again next time
        }
        u8 owned[kCaughtSize];
        memory.ReadBlock(zukan + kCaughtInZukan, owned, sizeof(owned));
        std::map<u32, std::pair<u16, bool>> party;   // encryption constant: species, egg
        for (int i = 0; i < count; i++) {
            const u8* d = game.mons.slots[i].plain;
            party[UsumPk7::EncryptionConstant(d)] = {UsumPk7::Species(d), UsumPk7::IsEgg(d)};
        }
        if (ready) {
            std::vector<u16> fresh;   // national numbers newly caught
            bool lost = false;        // a flag gone: a save state put back, not something that happened
            for (int n = 1; n <= UsumPk7::kMaxSpecies; n++) {
                const u8 bit = u8(1u << ((n - 1) % 8));
                const bool now = owned[(n - 1) / 8] & bit, before = last.owned[(n - 1) / 8] & bit;
                if (now && !before) {
                    fresh.push_back(u16(n));
                }
                lost = lost || (before && !now);
            }
            // More than three at once: another save, not news.
            if (!lost && fresh.size() <= 3 && stamps >= last.stamps) {
                announce(session, game, count, fresh);
                if (stamps > last.stamps) {
                    session.news(game, CoopTrade::Session::Trial, u8(stamps), std::string());
                }
            } else {
                caught.clear();
            }
        }
        quiet.clear();
        memcpy(last.owned, owned, sizeof(owned));
        last.party.swap(party);
        last.stamps = stamps;
        ready = true;
    }

private:
    int frames = 0;
    int misses = 0;          // checks in a row without the party
    u32 zukanMisc = 0;
    struct {
        u8 owned[kCaughtSize] = {};
        std::map<u32, std::pair<u16, bool>> party;
        int stamps = -1;
    } last;
    // A species just caught, told once its Pokemon is seen in the party (the game marks the
    // Pokedex first, the nickname screen comes in between), or after 10 s (it went to the PC).
    std::vector<std::pair<u16, int>> caught;   // national number, checks waited
    std::vector<u16> quiet;                    // put in the Pokedex by the mod itself (a trade)

    static u32 Find(Memory::MemorySystem& memory, const Kernel::Process& process, u32 misc) {
        const u32 vtable = memory.Read32(misc);
        for (u32 back = 8; back <= 0x4000; back += 4) {
            const u32 a = misc - back;
            if (!memory.IsValidVirtualAddress(process, a - 4) || !memory.IsValidVirtualAddress(process, a + kCaughtInZukan + kCaughtSize)) {
                return 0;
            }
            if (memory.Read32(a) == kZukanMagic && SameModule(memory.Read32(a - 4), vtable)) {
                return a;
            }
        }
        return 0;
    }

    void announce(CoopTrade::Session& session, UsumTrade& game, int count, std::vector<u16>& fresh) {
        for (int i = 0; i < count; i++) {
            const u8* d = game.mons.slots[i].plain;
            const auto was = last.party.find(UsumPk7::EncryptionConstant(d));
            if (was == last.party.end() || UsumPk7::IsEgg(d)) {
                continue;
            }
            const u16 now = UsumPk7::Species(d), before = was->second.first;
            if (was->second.second) {
                session.news(game, CoopTrade::Session::Hatched, 0, UsumNames::Species(now));
            } else if (before != now && ((now > before && !EvolvesDown(now, before)) || EvolvesDown(before, now))) {
                // (one that went back to an earlier form, Pikachu to Pichu too, is a save state
                // put back, not news)
                if (now != kShedinja) {
                    session.news(game, CoopTrade::Session::Evolved, 0, UsumNames::Species(before), UsumNames::Species(now));
                }
            } else {
                continue;
            }
            // Told: its species is not a capture, whether the Pokedex marked it this time or
            // before (it may come a check earlier than the party, the screen between).
            fresh.erase(std::remove(fresh.begin(), fresh.end(), now), fresh.end());
            caught.erase(std::remove_if(caught.begin(), caught.end(), [now](const std::pair<u16, int>& c) { return c.first == now; }),
                         caught.end());
        }
        for (u16 n : fresh) {
            // Not a capture: put there by the mod (a trade), a Pokemon already in the party (an
            // evolution or a hatching told a check ago), Shedinja (it comes with Ninjask).
            bool had = std::find(quiet.begin(), quiet.end(), n) != quiet.end() || n == kShedinja;
            for (int i = 0; i < count && !had; i++) {
                const u8* d = game.mons.slots[i].plain;
                had = UsumPk7::Species(d) == n && last.party.count(UsumPk7::EncryptionConstant(d));
            }
            if (!had) {
                caught.push_back({n, 0});
            }
        }
        for (auto c = caught.begin(); c != caught.end();) {
            bool seen = false, shiny = false, egg = false;
            for (int i = 0; i < count; i++) {
                const u8* d = game.mons.slots[i].plain;
                if (UsumPk7::Species(d) != c->first) {
                    continue;
                }
                egg = egg || UsumPk7::IsEgg(d);
                if (!UsumPk7::IsEgg(d) && !last.party.count(UsumPk7::EncryptionConstant(d))) {
                    seen = true;
                    shiny = UsumPk7::IsShiny(d);
                }
            }
            // Waited for on the map only (the Pokedex page and the nickname come before the
            // party), and not while an egg of it is there (a hatching about to be told).
            if (!seen && (egg || !st.field || ++c->second < 20)) {
                ++c;
                continue;
            }
            session.news(game, CoopTrade::Session::Caught, shiny ? 1 : 0, UsumNames::Species(c->first));
            c = caught.erase(c);
        }
    }
};

struct TradeState {
    CoopTrade::Session session;
    UsumTrade game;
    UsumNews news;
    u32 lastKeys = 0;
    bool drawn = false;
    // A in front of another player is not held back on Ultra-Sun and Ultra-Moon: the game gets it
    // first (a person of the game on that spot answers), and the menu opens only if nothing did
    // (CoopTrade::Session::step), the dialogue seen by gameBusy.  Sun and Moon have no gameBusy
    // yet: there A is still kept from the game, or a dialogue would start under the menu.
    bool aOpens = false;
    bool holdingA = false;
    u32 lastPad = 0;
};
TradeState td;

// ---------------------------------------------------------------------------------------------
// The battle on the spot (Ultra Moon EUR, measured in the lab on 2026-11-12).
// Two ARM stubs in dead code at the end of .text (0x5B9A00, zero in the game):
//  1. In slot 27 of the field's per-tick table (0x7B33C8, original 0x71AFB4, 30 times a second):
//     when the mod's flag is up, it takes it down and calls the game's
//     EventBattleCall::CallTrainer(GameManager, TrainerBattleParam, flags) (0x3982C8), keeps the
//     event, and copies the mailbox's PK7 (0xE8 bytes, then 0x1C of stats) into the enemy party's
//     slot objects [event+0xB0], with its count: in that same tick, before the battle copies the
//     parties.  The field's module is loaded again after each battle: the slot is set again.
//     Its way out asks for the fade in when the mod's flag says so: started off a script, the
//     battle's fade to black is never undone (the field is drawn behind it): FadeManager (0x35FE70)
//     ->RequestIn(both screens, type 0, 20 frames) (0x35FA8C) brings the picture back.
//     Last, REJOINDRE: when the mod's jump flag is up, EventMapJumpCore::Call (0x391994: the
//     GameManager, the zone, the x y z floats, mode 2 an explicit place, 0) starts the game's own
//     map change, as a door does (loading, fade, music); measured in the lab on 2026-11-12.
//  2. In slot 4 of EventBattleCall's vtable (0x649DDC, original 0x398FD0): at the event's state 8
//     it logs the outcome (event+0x400 low byte: 1 won, 0 lost).
// TrainerBattleParam: type 0, trainer 1, +8 = 2 (with flags 0x800): no money lost and no trip to
// the Pokemon Center after a defeat.  The party and the money are put back by the mod once the
// player is free again (the experience won, the HP and PP spent).  The trainer shown is the other
// player: their name and their hero's class (UsumBattle::renameFoe and the class hook, 2026-11-30).
// The mailbox (up to 6 PK7) is in the zero padding at the end of the data (0x6D4000),
// cleared again after.
// ---------------------------------------------------------------------------------------------
constexpr u32 kBattleStub1[] = {
    0xE92D5FFF, 0xE59F1124, 0xE5910000, 0xE3500000, 0x0A000023, 0xE3A00000, 
    0xE5810000, 0xE59F0110, 0xE12FFF30, 0xE59F110C, 0xE59F210C, 0xE5922000, 
    0xE59F3108, 0xE12FFF33, 0xE1A04000, 0xE59F1104, 0xE5814000, 0xE59450B0, 
    0xE59F60F4, 0xE5967000, 0xE2866004, 0xE3570000, 0x0A000011, 0xE5C57018, 
    0xE3A08000, 0xE7959108, 0xE599A004, 0xE599B008, 0xE3A0203A, 0xE4963004, 
    0xE48A3004, 0xE2522001, 0x1AFFFFFB, 0xE3A02007, 0xE4963004, 0xE48B3004, 
    0xE2522001, 0x1AFFFFFB, 0xE2888001, 0xE1580007, 0x3AFFFFEF, 0xE59F10A0, 
    0xE5910000, 0xE3500000, 0x0A000008, 0xE3A00000, 0xE5810000, 0xE59F008C, 
    0xE12FFF30, 0xE3A01004, 0xE3A02000, 0xE3A03014, 0xE59FC07C, 0xE12FFF3C, 
    0xE59F1078, 0xE5910000, 0xE3500000, 0x0A00000E, 0xE3A00000, 0xE5810000, 
    0xE1A05001, 0xE59F0038, 0xE12FFF30, 0xE5951004, 0xE2852010, 0xE5953008, 
    0xE3A04000, 0xE24DD008, 0xE58D4000, 0xE59FC040, 0xE12FFF3C, 0xE28DD008, 
    0xE585000C, 0xE8BD5FFF, 0xE51FF004, 0x0071AFB4, 0x005B9C00, 0x001048B4, 
    0x005B9C40, 0x005B9C04, 0x003982C8, 0x006D4000, 0x005B9C0C, 0x005B9C30, 
    0x0035FE70, 0x0035FA8C, 0x005B9C60, 0x00391994
};
constexpr u32 kBattleStub2[] = {
    0xE92D5FFF, 0xE5901018, 0xE3510008, 0x1A000018, 0xE59F4068, 0xE59053FC, 
    0xE5845000, 0xE5905400, 0xE5845004, 0xE59054C4, 0xE5845008, 0xE59054AC, 
    0xE584500C, 0xE5905010, 0xE5845010, 0xE5905414, 0xE5845014, 0xE5905018, 
    0xE5845018, 0xE59F2030, 0xE5922000, 0xE3A03000, 0xE3120001, 0x158033FC, 
    0xE3120002, 0x158034C4, 0xE3120004, 0x13A03001, 0x15C03400, 0xE8BD5FFF, 
    0xE51FF004, 0x00398FD0, 0x005B9C10, 0x005B9C08
};

// The 6th generation's stubs (Gen6Battle, Omega Ruby's literals; layout() puts in the running
// game's GameManager, CallTrainer and functions).  Field stub at 0x579620, event stub at 0x579780,
// both in the zero bytes at the end of .text (0x579610-0x57A000), the mailbox at 0x579800:
// +0 jump flag, +4 battle flag, +8 the event, +0xC fade flag, +0x18 outcome, +0x1C "no white
// out" byte, +0x24 the event's state, +0x28 the money kept, +0x2C keep the money, +0x40 the jump's
// cells, +0x80 the battle's parameter, +0xB0 the number of Pokemon, +0x100 their PK6 (0x104 each).
constexpr u32 kSixFieldStub[] = {
    0xE92D5FFF, 0xE59F40F8, 0xE5940010, 0xE2800001, 0xE5840010, 0xE5940000,
    0xE3500000, 0x0A000004, 0xE3A00000, 0xE5840000, 0xE2841040, 0xE59F30D4,
    0xE12FFF33, 0xE5940004, 0xE3500000, 0x0A000025, 0xE3A00000, 0xE5840004,
    0xE59F30BC, 0xE12FFF33, 0xE590000C, 0xE2841080, 0xE59F30B0, 0xE12FFF33,
    0xE5840008, 0xE1A0B000, 0xE59F10A4, 0xE5911000, 0xE5841028, 0xE594101C,
    0xE5CB102B, 0xE59B5080, 0xE59460B0, 0xE3560000, 0x0A000012, 0xE5C56018,
    0xE2847C01, 0xE3A08000, 0xE7959108, 0xE289A040, 0xE3A0203A, 0xE4973004,
    0xE48A3004, 0xE2522001, 0x1AFFFFFB, 0xE599A008, 0xE3A02007, 0xE4973004,
    0xE48A3004, 0xE2522001, 0x1AFFFFFB, 0xE2888001, 0xE1580006, 0x3AFFFFEF,
    0xE594000C, 0xE3500000, 0x0A000005, 0xE3A00000, 0xE584000C, 0xE3A00002,
    0xE3A01014, 0xE59F301C, 0xE12FFF33, 0xE8BD5FFF, 0xE59FF014, 0x00579800,
    0x00747AA4, 0x003FE5C8, 0x003D9DE0, 0x08C6DDD0, 0x0037128C, 0x0070F6DC,
};
constexpr u32 kSixEventStub[] = {
    0xE92D401F, 0xE59F4054, 0xE5901018, 0xE5841024, 0xE3A02001, 0xE1A02112,
    0xE5943014, 0xE1833002, 0xE5843014, 0xE5D0214C, 0xE5842018, 0xE3510005,
    0x3A000005, 0xE594202C, 0xE3520000, 0x0A000002, 0xE5942028, 0xE59F3018,
    0xE5832000, 0xE5942020, 0xE2822001, 0xE5842020, 0xE8BD401F, 0xE59FF004,
    0x00579800, 0x08C6DDD0, 0x003DAF34,
};

// X and Y's field stub (Gen6Battle kind 1): its words at 0x5A5E00: +0 battle flag, +4 jump flag,
// +8 fade flag, +0xC the event, +0x10 a counter, +0x20 the battle's parameter, +0x40 the jump
// (zone, x y z floats, direction, 2 flags), +0x60 the map change's event.
constexpr u32 kXyFieldStub[] = {
    0xE92D5FFF, 0xE59F412C, 0xE5940010, 0xE2800001, 0xE5840010, 0xE5940000,
    0xE3500000, 0x0A000021, 0xE3A00000, 0xE5840000, 0xE59FC10C, 0xE12FFF3C,
    0xE590000C, 0xE2841020, 0xE59FC100, 0xE12FFF3C, 0xE584000C, 0xE3500000,
    0x0A000016, 0xE590507C, 0xE59F60EC, 0xE4967004, 0xE3570000, 0x0A000011,
    0xE5C57018, 0xE3A08000, 0xE7959108, 0xE599A004, 0xE599B008, 0xE3A0203A,
    0xE4963004, 0xE48A3004, 0xE2522001, 0x1AFFFFFB, 0xE3A02007, 0xE4963004,
    0xE48B3004, 0xE2522001, 0x1AFFFFFB, 0xE2888001, 0xE1580007, 0x3AFFFFEF,
    0xE5940008, 0xE3500000, 0x0A000005, 0xE3A00000, 0xE5840008, 0xE5940014,
    0xE5941018, 0xE59FC07C, 0xE12FFF3C, 0xE5940004, 0xE3500000, 0x0A000014,
    0xE3A00000, 0xE5840004, 0xE59FC054, 0xE12FFF3C, 0xE590000C, 0xE24DD010,
    0xE3A01000, 0xE58D1000, 0xE5941054, 0xE58D1004, 0xE5941058, 0xE58D1008,
    0xE3A01001, 0xE58D100C, 0xE5941040, 0xE2842044, 0xE5943050, 0xE59FC028,
    0xE12FFF3C, 0xE28DD010, 0xE5840060, 0xE8BD5FFF, 0xE51FF004, 0x006C9048,
    0x005A5E00, 0x003DCFC8, 0x003BC1E0, 0x00660920, 0x00358B34, 0x003B8CE8,
};

struct UsumBattle {
    // The running game's (layout()): Ultra Moon's values, or those of Sun and Moon.
    static constexpr u32 kUmStub1 = 0x5B9A00, kStubSize = 0x280;
    static constexpr u32 kMailSize = 4 + 6 * UsumPk7::kPartySize;
    u32 kFieldSlot = 0, kFieldOriginal = 0, kEventSlot = 0, kEventOriginal = 0;
    u32 kStub1 = 0, kStub2 = 0, kFlag = 0, kFlags = 0, kChange = 0, kEventOut = 0;
    u32 kLog = 0, kFade = 0, kParam = 0, kJump = 0, kZoneEnd = 0, kMail = 0;
    const Gen7Game* laid = nullptr;
    u32 stub1[sizeof(kBattleStub1) / 4], stub2[sizeof(kBattleStub2) / 4];
    // The 6th generation's (Gen6Battle): its own stubs and mailbox.
    // kSixEnd : la fin de la boîte (équipe adverse jusqu'à 0x579F18) ; 0x579F20-0x57A000 garde le stub de
    // graine du vrai 1 contre 1 (usum_duel6.h), jamais effacé ici.
    static constexpr u32 kSixField = 0x579620, kSixEvent = 0x579780, kSixMail = 0x579800, kSixEnd = 0x579F20;
    static constexpr u32 kSixParty = kSixMail + 0x100;
    u32 six1[sizeof(kSixFieldStub) / 4], six2[sizeof(kSixEventStub) / 4];
    bool six() const { return gGen7->six != nullptr; }
    static constexpr u32 kXyData = 0x5A5E00, kXyDataEnd = 0x5A5E90, kXyMons = 0x660920, kXyGem = 0x5AE748;
    u32 xy1[sizeof(kXyFieldStub) / 4];
    u32 xyGameData = 0, xyMoney = 0;
    bool xyMoneyKnown = false;
    bool xy() const { return gGen7->six && gGen7->six->kind == 1; }
    // X and Y's GameData ([[0x5AE748]+0xC]+0x1C), 0 when not there.
    u32 XyGameData(Memory::MemorySystem& memory, const Kernel::Process& process) const {
        if (!Readable(memory, process, kXyGem, 4)) return 0;
        const u32 gem = memory.Read32(kXyGem);
        if (!Readable(memory, process, gem + 0xC, 4)) return 0;
        const u32 gm = memory.Read32(gem + 0xC);
        if (!Readable(memory, process, gm + 0x1C, 4)) return 0;
        const u32 gd = memory.Read32(gm + 0x1C);
        return Readable(memory, process, gd, 0x200) ? gd : 0;
    }

    // Ultra Moon's stubs moved to the game's addresses: the literals naming a function, the
    // mailbox or the stubs' own words, the enemy party's field and the outcome's.
    void layout() {
        if (laid == gGen7) {
            return;
        }
        laid = gGen7;
        if (xy()) {
            const Gen6Battle* g6 = gGen7->six;
            kFieldSlot = g6->fieldSlot, kFieldOriginal = g6->fieldOriginal, kEventSlot = 0, kEventOriginal = 0;
            kStub1 = g6->fieldStub, kStub2 = 0, kFlag = kXyData, kJump = kXyData + 4, kMail = kXyMons, kZoneEnd = kXyDataEnd;
            kLog = kXyData, kFade = kXyData + 8;
            std::memcpy(xy1, kXyFieldStub, sizeof(xy1));
            return;
        }
        if (const Gen6Battle* g6 = gGen7->six) {
            kFieldSlot = g6->fieldSlot, kFieldOriginal = g6->fieldOriginal, kEventSlot = g6->eventSlot, kEventOriginal = g6->eventOriginal;
            kStub1 = kSixField, kStub2 = kSixEvent, kFlag = kSixMail + 4, kJump = kSixMail, kMail = kSixMail, kZoneEnd = kSixEnd;
            kLog = kSixMail, kFade = kSixMail + 0xC;
            const Gen6Battle& o = kOrBattle;
            auto move = [&](u32 w) {
                const std::pair<u32, u32> map[] = {{o.getManager, g6->getManager}, {o.callTrainer, g6->callTrainer},
                                                   {o.fieldOriginal, g6->fieldOriginal}, {o.eventOriginal, g6->eventOriginal}};
                for (const auto& [from, to] : map) {
                    if (w == from) return to;
                }
                return w;
            };
            for (size_t i = 0; i < sizeof(six1) / 4; i++) {
                six1[i] = move(kSixFieldStub[i]);
            }
            for (size_t i = 0; i < sizeof(six2) / 4; i++) {
                six2[i] = move(kSixEventStub[i]);
            }
            return;
        }
        const Gen7Game::Battle& g = gGen7->battle;
        const Gen7Game::Battle& um = kUsum.battle;
        kFieldSlot = g.fieldSlot, kFieldOriginal = g.fieldOriginal, kEventSlot = g.eventSlot, kEventOriginal = g.eventOriginal;
        kStub1 = g.stub, kStub2 = g.stub + 0x160, kFlag = g.stub + 0x200, kFlags = kFlag + 4, kChange = kFlag + 8;
        kEventOut = kFlag + 0xC, kLog = g.stub + 0x210, kFade = g.stub + 0x230, kParam = g.stub + 0x240;
        kJump = g.stub + 0x260, kZoneEnd = g.stub + kStubSize, kMail = g.mail;
        auto move = [&](u32 w) {
            if (w >= kUmStub1 && w < kUmStub1 + kStubSize) return w - kUmStub1 + g.stub;
            const std::pair<u32, u32> map[] = {{um.fieldOriginal, g.fieldOriginal}, {um.eventOriginal, g.eventOriginal},
                                               {um.mail, g.mail}, {um.callTrainer, g.callTrainer}, {um.fadeManager, g.fadeManager},
                                               {um.requestIn, g.requestIn}, {um.mapJump, g.mapJump}};
            for (const auto& [from, to] : map) {
                if (w == from) return to;
            }
            return w;
        };
        for (size_t i = 0; i < sizeof(stub1) / 4; i++) {
            stub1[i] = move(kBattleStub1[i]);
            if (stub1[i] == (0xE5945000u | um.foesInEvent)) {
                stub1[i] = 0xE5945000u | g.foesInEvent;   // ldr r5, [r4, #foes]
            }
        }
        for (size_t i = 0; i < sizeof(stub2) / 4; i++) {
            u32 w = move(kBattleStub2[i]);
            // ldr/str [r0, #imm] from 0x3FC on: the event's fields after the shift.
            if ((w & 0x0FAF0000u) == 0x05800000u) {   // ldr/str(b) rd, [r0, #+imm]
                const u32 imm = w & 0xFFF;
                if (imm >= 0x3FC && imm < 0x800) {
                    w = (w & ~0xFFFu) | (imm - g.eventShift);
                }
            }
            stub2[i] = w;
        }
    }

    enum Phase { Off, Starting, Fighting, Over };
    Phase phase = Off;
    bool stubs = false;          // the stubs are in memory, the event's slot set
    bool wanted = false;         // a battle was asked for in this game: the hook is kept
    int frames = 0, outcome = -1, result = 0;
    u32 money = 0;
    bool moneyKnown = false;
    struct Saved {
        u32 object = 0;
        u8 data[UsumPk7::kStoredSize];
        u8 stats[UsumPk7::kPartySize - UsumPk7::kStoredSize];
    };
    Saved saved[6];
    u8 count = 0;

    // ---- The other player as the trainer (7th generation, measured on Ultra Moon on 2026-11-30) ----
    // CallTrainer loads trainer 1 (Dorothee the Lass in Ultra Moon): her name, class and picture.
    // The class: hooks in the trainer's loads (below) write our class into the trdata entry just
    // read while our word says so: the game then gives that class's name in its own language, its
    // article and its picture: 5 Ace Trainer ("le Topdresseur") for a boy, 4 ("la Topdresseuse")
    // for a girl, the same numbers in Sun and Moon.  Classes 0 and 1 ("le Dresseur", "la
    // Dresseuse") are the heroes' but have no picture in a battle (seen in the lab: an empty
    // background).  Changed after the call, the picture and the article stay the Lass's (seen in
    // the lab).  The name: after the call, each copy of the trainer's name (StrBuf: vtable, text
    // pointer to +0x40, capacity u16, length u16; one in the battle's parameter, one the battle
    // reads) gets the other player's.
    // Two loads of the trainer's entry read its class: into the battle's parameter (the picture of
    // the announcement, the class's name and article) and with its party (the picture at the end of
    // the battle: without this second hook the Lass came back for her last words, seen in the lab).
    // Each hook is found by the words around it (the same in the four games, checked in each code),
    // and both stubs read the same class word.
    struct ClassHook {
        u32 words[7];                 // the game's words around the load
        u32 count, index;             // how many to compare, which one is the load
        u32 code[9];                  // our stub: the game's load, then the class when set
    };
    static constexpr ClassHook kClassHooks[2] = {
        // str r6, [r5] ; ldr r0, [r4, #0xC] ; mov r1, r7 ; str r0, [r5, #4] ; ldrh r0, [r4] (0x431B40
        // in Ultra Moon) ; and r2, r0, #0xFF ; mov r0, r5
        {{0xE5856000, 0xE594000C, 0xE1A01007, 0xE5850004, 0xE1D400B0, 0xE20020FF, 0xE1A00005}, 7, 4,
         {0xE1D400B0,      // ldrh r0, [r4]          the game's own word
          0xE59FC014,      // ldr r12, [pc, #0x14]   the class word (+0x20)
          0xE31C0801,      // tst r12, #0x10000      set?
          0x11A0080C,      // movne r0, r12, lsl #16
          0x11A00820,      // movne r0, r0, lsr #16  its class
          0x11C400B0,      // strhne r0, [r4]        into the entry: everything after reads it
          0xE12FFF1E, 0, 0}},
        // ldrh r1, [r6] (0x431928 in Ultra Moon) ; and r2, r1, #0xFF ; mov r1, r0 ; ldr r0, [sp, #0x10]
        {{0xE1D610B0, 0xE20120FF, 0xE1A01000, 0xE59D0010, 0, 0, 0}, 4, 0,
         {0xE1D610B0,      // ldrh r1, [r6]
          0xE59FC014, 0xE31C0801,
          0x11A0180C,      // movne r1, r12, lsl #16
          0x11A01821,      // movne r1, r1, lsr #16
          0x11C610B0,      // strhne r1, [r6]
          0xE12FFF1E, 0, 0}},
    };
    static constexpr u32 kClassStubSize = 0x30;
    u32 hookAt[2] = {}, hookStub = 0;
    u64 hookTitle = 0;
    std::u16string foeName;
    int foeClass = -1, renameLeft = 0;
    u32 foeTrainer = 1;          // the trainer the call loads (by the other player's sex in the 6th generation)

    static u32 BlTo(u32 at, u32 to) { return 0xEB000000u | (((to - (at + 8)) >> 2) & 0xFFFFFF); }
    u32 StubOf(int h) const { return hookStub + u32(h) * kClassStubSize; }

    // The class hooks, in place (7th generation only).  False when this game does not hold them.
    bool installClassHook(Core::System& system) {
        auto process = system.Kernel().GetCurrentProcess();
        if (!process || six() || !gGen7->battle.stub) {
            return false;
        }
        auto& memory = system.Memory();
        if (hookTitle != gTitle) {
            hookTitle = gTitle;
            hookStub = gGen7->battle.stub + 0x500;   // after the duel's words (stub + 0x280 + 0x244)
            for (int h = 0; h < 2; h++) {
                const ClassHook& k = kClassHooks[h];
                hookAt[h] = 0;
                int found = 0;
                for (u32 page = 0x00100000; page < gGen7->battle.stub && found < 2; page += Memory::CITRA_PAGE_SIZE) {
                    const u8* p = memory.GetPointer(page);
                    if (!p) {
                        continue;
                    }
                    for (u32 o = 0; o + 4 * k.count <= Memory::CITRA_PAGE_SIZE; o += 4) {
                        u32 w[7];
                        memcpy(w, p + o, 4 * k.count);
                        const u32 at = page + o + 4 * k.index;
                        bool same = w[k.index] == k.words[k.index] || w[k.index] == BlTo(at, StubOf(h));
                        for (u32 n = 0; n < k.count && same; n++) {
                            same = n == k.index || w[n] == k.words[n];
                        }
                        if (same) {
                            hookAt[h] = at;
                            found++;
                        }
                    }
                }
                if (found != 1) {
                    LOG_WARNING(Core, "coop battle: the trainer's class load {} found {} times, the class stays the game's", h, found);
                    hookAt[0] = hookAt[1] = 0;
                    return false;
                }
            }
        }
        if (!hookAt[0] || !hookAt[1] || !Readable(memory, *process, hookStub, 2 * kClassStubSize)) {
            return false;
        }
        bool placed = true;
        for (int h = 0; h < 2; h++) {
            placed = placed && memory.Read32(hookAt[h]) == BlTo(hookAt[h], StubOf(h)) && memory.Read32(StubOf(h)) == kClassHooks[h].code[0];
        }
        if (placed) {
            return true;
        }
        for (int h = 0; h < 2; h++) {
            const u32 word = memory.Read32(hookAt[h]);
            if (word != kClassHooks[h].words[kClassHooks[h].index] && word != BlTo(hookAt[h], StubOf(h))) {
                return false;
            }
        }
        for (u32 a = hookStub; a < hookStub + 2 * kClassStubSize; a += 4) {
            const u32 w = memory.Read32(a);
            const int h = int((a - hookStub) / kClassStubSize);
            const u32 i = (a - StubOf(h)) / 4;
            if (w != 0 && !(i < 9 && w == kClassHooks[h].code[i])) {
                LOG_WARNING(Core, "coop battle: dead code {:08X} holds {:08X}, the class stays the game's", a, w);
                return false;
            }
        }
        for (int h = 0; h < 2; h++) {
            memory.WriteBlock(*process, StubOf(h), kClassHooks[h].code, sizeof(kClassHooks[h].code));
        }
        system.GetCore(0).InvalidateCacheRange(hookStub, 2 * kClassStubSize);
        for (int h = 0; h < 2; h++) {
            memory.Write32(hookAt[h], BlTo(hookAt[h], StubOf(h)));
            system.GetCore(0).InvalidateCacheRange(hookAt[h], 4);
        }
        return true;
    }
    void classWord(Core::System& system, u32 value) {
        if (hookTitle != gTitle || six()) {
            return;
        }
        for (int h = 0; h < 2; h++) {
            if (hookAt[h] && system.Memory().Read32(hookAt[h]) == BlTo(hookAt[h], StubOf(h))) {
                system.Memory().Write32(StubOf(h) + 0x20, value);
            }
        }
    }

    // A StrBuf of the game: a vtable in the code, its text right after it (+0x40), length < capacity.
    static bool IsStrBuf(Memory::MemorySystem& memory, const Kernel::Process& process, u32 s) {
        if (!s || s % 4 || !Readable(memory, process, s, 0x42)) {
            return false;
        }
        const u32 vt = memory.Read32(s);
        const u16 cap = memory.Read16(s + 8), len = memory.Read16(s + 0xA);
        return vt >= 0x00100000 && vt < 0x01000000 && vt % 4 == 0 && memory.Read32(s + 4) == s + 0x40 && cap >= 2 && cap <= 64 &&
               len < cap && Readable(memory, process, s + 0x40, cap * 2u);
    }

    // The trainer's name, as the battle shows it, made the other player's.  True when done.
    // The trainer's data the call made (BSP_TRAINER_DATA: +0 the trainer's number, +0x20 the name,
    // +0x24 the class's name, two StrBufs of the same vtable; the same in X, measured on 2026-11-30)
    // is found in the game's heap by those words; then every copy of that name (same vtable, same
    // text: the battle keeps its own) gets the other player's.  In X and Y the name of trainer 10
    // was a text variable, shown empty ("You are challenged by Lass !").
    bool renameFoe(Core::System& system) {
        auto process = system.Kernel().GetCurrentProcess();
        if (foeName.empty()) {
            return true;
        }
        if (!process) {
            return false;
        }
        auto& memory = system.Memory();
        const u32 lo = six() ? 0x08000000 : 0x30000000, hi = six() ? 0x10000000 : 0x38000000;
        u32 name = 0;
        for (u32 page = lo; page < hi && !name; page += Memory::CITRA_PAGE_SIZE) {
            const u8* p = memory.GetPointer(page);
            if (!p) {
                continue;
            }
            for (u32 off = 0; off + 0x28 <= Memory::CITRA_PAGE_SIZE; off += 4) {
                u32 id, n, c;
                memcpy(&id, p + off, 4);
                if (id != foeTrainer) {
                    continue;
                }
                memcpy(&n, p + off + 0x20, 4);
                memcpy(&c, p + off + 0x24, 4);
                if (n < lo || n >= hi || c <= n || c - n > 0x400 || !IsStrBuf(memory, *process, n) || !IsStrBuf(memory, *process, c) ||
                    memory.Read32(n) != memory.Read32(c) || memory.Read16(n + 0xA) == 0) {
                    continue;
                }
                name = n;
                break;
            }
        }
        if (!name) {
            return false;
        }
        const u32 vtable = memory.Read32(name);
        const u16 len = memory.Read16(name + 0xA);
        std::vector<u16> old(len);
        for (u16 i = 0; i < len; i++) {
            old[i] = memory.Read16(name + 0x40 + 2 * i);
        }
        int renamed = 0;
        for (u32 page = lo; page < hi; page += Memory::CITRA_PAGE_SIZE) {
            const u8* p = memory.GetPointer(page);
            if (!p) {
                continue;
            }
            for (u32 off = 0; off + 8 <= Memory::CITRA_PAGE_SIZE; off += 4) {
                u32 w[2];
                memcpy(w, p + off, sizeof(w));
                const u32 s = page + off;
                if (w[0] != vtable || w[1] != s + 0x40 || !IsStrBuf(memory, *process, s) || memory.Read16(s + 0xA) != len) {
                    continue;
                }
                bool same = true;
                for (u16 i = 0; i < len && same; i++) {
                    same = memory.Read16(s + 0x40 + 2 * i) == old[i];
                }
                if (!same) {
                    continue;
                }
                const u16 cap = memory.Read16(s + 8);
                const u16 chars = u16(std::min<size_t>(foeName.size(), cap - 1));
                for (u16 i = 0; i < chars; i++) {
                    memory.Write16(s + 0x40 + 2 * i, u16(foeName[i]));
                }
                memory.Write16(s + 0x40 + 2 * chars, 0);
                memory.Write16(s + 0xA, chars);
                renamed++;
            }
        }
        LOG_INFO(Core, "coop battle: the trainer's name in {} places made the other player's", renamed);
        return renamed > 0;
    }
    static std::u16string Utf16(const std::string& s) {
        std::u16string out;
        for (size_t i = 0; i < s.size();) {
            const u8 c = u8(s[i]);
            u32 cp = c, more = 0;
            if (c >= 0xF0) cp = c & 7, more = 3;
            else if (c >= 0xE0) cp = c & 0xF, more = 2;
            else if (c >= 0xC0) cp = c & 0x1F, more = 1;
            i++;
            for (; more && i < s.size(); more--, i++) {
                cp = cp << 6 | (u8(s[i]) & 0x3F);
            }
            if (cp >= 0x20 && cp < 0xD800) {
                out.push_back(char16_t(cp));
            }
        }
        return out;
    }

    static bool Readable(Memory::MemorySystem& memory, const Kernel::Process& process, u32 a, u32 size) {
        return memory.IsValidVirtualAddress(process, a) && memory.IsValidVirtualAddress(process, a + size - 1);
    }

    // The game is Ultra Moon's code as measured: its two slots hold the original addresses (or
    // ours), the dead code is zero (or ours), the mailbox's padding is there.
    bool usable(Core::System& system) {
        auto process = system.Kernel().GetCurrentProcess();
        if (!process || !BattleKnown()) {
            return false;
        }
        layout();
        auto& memory = system.Memory();
        if (xy()) {
            if (!Readable(memory, *process, kStub1 - 0xC, kXyDataEnd - kStub1 + 0xC) || !Readable(memory, *process, kFieldSlot, 4) ||
                !Readable(memory, *process, kXyMons, 4 + 6 * UsumPk7::kPartySize)) {
                return false;
            }
            const u32 field = memory.Read32(kFieldSlot);
            if (field != kFieldOriginal && field != kStub1) {
                return false;
            }
            for (u32 a = kStub1 - 0xC; a < kXyData; a += 4) {
                const u32 w = memory.Read32(a);
                const bool mine = a >= kStub1 && a < kStub1 + sizeof(xy1) && w == xy1[(a - kStub1) / 4];
                if (w != 0 && !mine) {
                    return false;
                }
            }
            return true;
        }
        if (six()) {
            // The field's module may be another one (a battle's): only its own function or ours.
            if (!Readable(memory, *process, kSixField - 0x10, kSixEnd - kSixField + 0x10) || !Readable(memory, *process, kEventSlot, 4) ||
                !Readable(memory, *process, kFieldSlot, 4)) {
                return false;
            }
            const u32 event = memory.Read32(kEventSlot), field = memory.Read32(kFieldSlot);
            if ((event != kEventOriginal && event != kSixEvent) || (field != kFieldOriginal && field != kSixField)) {
                return false;
            }
            for (u32 a = kSixField - 0x10; a < kSixMail; a += 4) {
                const u32 w = memory.Read32(a);
                const bool mine = (a >= kSixField && a < kSixField + sizeof(six1) && w == six1[(a - kSixField) / 4]) ||
                                  (a >= kSixEvent && a < kSixEvent + sizeof(six2) && w == six2[(a - kSixEvent) / 4]);
                if (w != 0 && !mine) {
                    return false;   // something lives there
                }
            }
            return true;
        }
        if (!Readable(memory, *process, kStub1, kZoneEnd - kStub1) || !Readable(memory, *process, kEventSlot, 4) ||
            !Readable(memory, *process, kMail, kMailSize) || !Readable(memory, *process, kFieldSlot, 4)) {
            return false;
        }
        const u32 event = memory.Read32(kEventSlot), field = memory.Read32(kFieldSlot);
        if ((event != kEventOriginal && event != kStub2) || (field != kFieldOriginal && field != kStub1)) {
            return false;
        }
        for (u32 a = kStub1; a < kFlag; a += 4) {
            const u32 w = memory.Read32(a);
            const u32 i1 = (a - kStub1) / 4, i2 = (a - kStub2) / 4;
            const bool mine = (a < kStub1 + sizeof(stub1) && w == stub1[i1]) ||
                              (a >= kStub2 && a < kStub2 + sizeof(stub2) && w == stub2[i2]);
            if (w != 0 && !mine) {
                return false;   // something lives there
            }
        }
        return true;
    }

    // Only once a battle was asked for in this game (a game where nobody battles is never
    // touched): the stubs written once, then the field's slot set again each time its module is
    // loaded again (after each battle).  True when the field's slot is ours.
    bool install(Core::System& system) {
        auto process = system.Kernel().GetCurrentProcess();
        if (!process || !BattleKnown()) {
            stubs = false;
            return false;
        }
        layout();
        auto& memory = system.Memory();
        if (xy()) {
            if (stubs && (!Readable(memory, *process, kStub1, 4) || memory.Read32(kStub1) != xy1[0])) {
                stubs = false;
            }
            if (!stubs) {
                if (!usable(system)) {
                    return false;
                }
                memory.WriteBlock(*process, kStub1, xy1, sizeof(xy1));
                for (u32 a = kXyData; a < kXyDataEnd; a += 4) {
                    memory.Write32(a, 0);
                }
                system.GetCore(0).InvalidateCacheRange(kStub1, sizeof(xy1));
                stubs = true;
            }
            if (!Readable(memory, *process, kFieldSlot, 4)) {
                return false;
            }
            if (memory.Read32(kFieldSlot) == kFieldOriginal) {
                memory.Write32(kFieldSlot, kStub1);
            }
            return memory.Read32(kFieldSlot) == kStub1;
        }
        if (six()) {
            if (stubs && (!Readable(memory, *process, kSixField, 4) || memory.Read32(kSixField) != six1[0] ||
                          memory.Read32(kSixEvent) != six2[0] || memory.Read32(kEventSlot) != kSixEvent)) {
                stubs = false;   // a state loaded since
            }
            if (!stubs) {
                if (!usable(system)) {
                    return false;
                }
                memory.WriteBlock(*process, kSixField, six1, sizeof(six1));
                memory.WriteBlock(*process, kSixEvent, six2, sizeof(six2));
                for (u32 a = kSixMail; a < kSixEnd; a += 4) {
                    memory.Write32(a, 0);
                }
                system.GetCore(0).InvalidateCacheRange(kSixField, kSixMail - kSixField);
                memory.Write32(kEventSlot, kSixEvent);
                stubs = true;
            }
            // DllField loaded again (after a battle): its slot holds its own function again.
            if (!Readable(memory, *process, kFieldSlot, 4)) {
                return false;
            }
            if (memory.Read32(kFieldSlot) == kFieldOriginal) {
                memory.Write32(kFieldSlot, kSixField);
            }
            return memory.Read32(kFieldSlot) == kSixField;
        }
        if (stubs && (!Readable(memory, *process, kStub1, 4) || memory.Read32(kStub1) != stub1[0] ||
                      memory.Read32(kStub2) != stub2[0] || memory.Read32(kEventSlot) != kStub2)) {
            stubs = false;   // a state loaded since: the stubs are gone, never point at empty code
        }
        if (!stubs) {
            if (!usable(system)) {
                return false;
            }
            memory.WriteBlock(*process, kStub1, stub1, sizeof(stub1));
            memory.WriteBlock(*process, kStub2, stub2, sizeof(stub2));
            for (u32 a = kFlag; a < kZoneEnd; a += 4) {
                memory.Write32(a, 0);
            }
            system.GetCore(0).InvalidateCacheRange(kStub1, kZoneEnd - kStub1);
            memory.Write32(kEventSlot, kStub2);
            stubs = true;
        }
        if (!Readable(memory, *process, kFieldSlot, 4)) {
            return false;
        }
        if (memory.Read32(kFieldSlot) == kFieldOriginal) {
            memory.Write32(kFieldSlot, kStub1);
        }
        return memory.Read32(kFieldSlot) == kStub1;
    }

    bool ready(Core::System& system) {
        if (phase != Off || !(stubs || usable(system))) {
            return false;
        }
        return system.Memory().Read8(gGen7->partyKnown + kPartyCountInArray) > 0;
    }

    // name: the other player's (shown as the trainer's), sex: their hero's (0 a boy, 1 a girl, -1
    // not known: the boy's class all the same, never the Lass).
    bool start(Core::System& system, const std::vector<CoopTrade::Mon>& theirs, const std::string& name = {}, int sex = -1) {
        if (!ready(system) || !install(system)) {
            return false;
        }
        foeName = Utf16(name);
        foeClass = sex == 1 ? 4 : 5;   // Ace Trainer, a girl or a boy
        renameLeft = 0;
        // The 6th generation has a trainer with the hero of each sex (Pokemon Trainer Calem 130 and
        // Serena 575 in X and Y, single battles with no items; Brendan 1 and May 4 in Omega Ruby and
        // Alpha Sapphire, the same entry): the class, its name and its picture come with it.  The
        // 7th has none (classes 0 and 1 have no trainer): the hook above gives trainer 1 the class.
        foeTrainer = xy() ? (sex == 1 ? 575 : 130) : six() ? (sex == 1 ? 4 : 1) : 1;
        wanted = true;
        auto& memory = system.Memory();
        auto process = system.Kernel().GetCurrentProcess();
        // Theirs, healed (an egg or a fainted one stays out: a party with no one standing never starts).
        std::vector<std::vector<u8>> foes;
        for (const CoopTrade::Mon& m : theirs) {
            u8 plain[UsumPk7::kPartySize];
            if (foes.size() >= 6 || m.data.size() != UsumPk7::kPartySize ||
                UsumPk7::Decode(m.data.data(), plain) != UsumPk7::Form::Encrypted || !UsumPk7::Plausible(plain) || UsumPk7::IsEgg(plain)) {
                continue;
            }
            UsumPk7::SetHp(plain, UsumPk7::MaxHp(plain));
            UsumPk7::Wr32(plain + 0xE8, 0);   // no status
            UsumPk7::Encrypt(plain);
            foes.emplace_back(plain, plain + UsumPk7::kPartySize);
        }
        if (foes.empty()) {
            return false;
        }
        // Ours, as it is now.
        count = memory.Read8(gGen7->partyKnown + kPartyCountInArray);
        for (int i = 0; i < 6; i++) {
            Saved& s = saved[i];
            s.object = memory.Read32(gGen7->partyKnown + 4 * i);
            const u32 data = s.object ? memory.Read32(s.object + kDataInObject) : 0;
            const u32 stats = s.object ? memory.Read32(s.object + kStatsInObject) : 0;
            if (!Readable(memory, *process, data, sizeof(s.data)) || !Readable(memory, *process, stats, sizeof(s.stats))) {
                return false;
            }
            memory.ReadBlock(data, s.data, sizeof(s.data));
            memory.ReadBlock(stats, s.stats, sizeof(s.stats));
        }
        rt.money.system = &system;
        moneyKnown = rt.money.read(money);
        if (xy()) {
            xyGameData = XyGameData(memory, *process);
            if (!xyGameData) {
                return false;
            }
            const u32 save = memory.Read32(xyGameData);
            xyMoneyKnown = Readable(memory, *process, save + 0x3420, 4);
            xyMoney = xyMoneyKnown ? memory.Read32(save + 0x3420) : 0;
            memory.Write32(kXyMons, u32(foes.size()));
            for (size_t i = 0; i < foes.size(); i++) {
                memory.WriteBlock(*process, kXyMons + 4 + u32(i) * UsumPk7::kPartySize, foes[i].data(), UsumPk7::kPartySize);
            }
            for (u32 a = kXyData + 8; a < kXyData + 0x40; a += 4) {
                memory.Write32(a, 0);
            }
            memory.Write16(kXyData + 0x24, u16(foeTrainer));   // Calem or Serena (was trainer 10, a Lass)
            memory.Write32(kXyData + 0x28, 4);    // a defeat: no money lost, no Pokemon Center
            memory.Write8(xyGameData + 0x1CC, 0xEE);   // the outcome's witness
            memory.Write32(kXyData, 1);
            phase = Starting;
            frames = 0;
            result = 0;
            outcome = -1;
            return true;
        }
        if (six()) {
            // The 6th generation's mailbox: the parameter (trainer 1), no white out, the money kept
            // by the stubs, the PK6 and their number, then the flag.
            for (u32 a = kSixMail + 4; a < kSixParty; a += 4) {
                memory.Write32(a, 0);
            }
            memory.Write16(kSixMail + 0x80 + 4, u16(foeTrainer));   // Brendan or May
            memory.Write32(kSixMail + 0x1C, 1);
            memory.Write32(kSixMail + 0x2C, 1);
            for (size_t i = 0; i < foes.size(); i++) {
                memory.WriteBlock(*process, kSixParty + u32(i) * UsumPk7::kPartySize, foes[i].data(), UsumPk7::kPartySize);
            }
            memory.Write32(kSixMail + 0xB0, u32(foes.size()));
            memory.Write32(kSixMail + 0x24, 0xFF);
            memory.Write32(kSixMail + 4, 1);
            phase = Starting;
            frames = 0;
            result = 0;
            outcome = -1;
            return true;
        }
        // The mailbox, the parameter, then the flag the stub waits for.
        memory.Write32(kMail, u32(foes.size()));
        for (size_t i = 0; i < foes.size(); i++) {
            memory.WriteBlock(*process, kMail + 4 + u32(i) * UsumPk7::kPartySize, foes[i].data(), UsumPk7::kPartySize);
        }
        for (u32 a = kLog; a < kZoneEnd; a += 4) {
            memory.Write32(a, 0);
        }
        memory.Write32(kParam + 4, 1);       // trainer 1
        memory.Write32(kParam + 8, 2);       // no trip to the Pokemon Center, no money lost
        memory.Write32(kFlags, 0x800);
        memory.Write32(kChange, 0);
        memory.Write32(kEventOut, 0);
        if (installClassHook(system)) {
            // Kept for the whole battle (the battle reads its trainer again after the call: taken back
            // at once, the class stayed the Lass's in the lab), taken back once it is over.
            classWord(system, 0x10000u | u32(foeClass));
        }
        memory.Write32(kFlag, 1);
        phase = Starting;
        frames = 0;
        result = 0;
        outcome = -1;
        return true;
    }

    // REJOINDRE: the game's own map change to that zone and place, from the field's next tick.
    bool jump(Core::System& system, u32 zone, float x, float y, float z) {
        if (phase != Off || !install(system)) {
            return false;
        }
        wanted = true;
        auto& memory = system.Memory();
        if (xy()) {
            const float at[3] = {x, y, z};
            u32 bits[3];
            std::memcpy(bits, at, sizeof(bits));
            memory.Write32(kXyData + 0x40, zone & 0xFFFF);
            for (int i = 0; i < 3; i++) {
                memory.Write32(kXyData + 0x44 + 4 * i, bits[i]);
            }
            for (u32 a = kXyData + 0x50; a < kXyData + 0x64; a += 4) {
                memory.Write32(a, 0);
            }
            memory.Write32(kXyData + 4, 1);
            return true;
        }
        if (six()) {
            // _MapChangeCore's cells: [size, zone, x square, y, z square, direction, 4 flags].
            const u32 cells[10] = {0x28, zone, u32(std::max(0, int(std::floor(x / 18.0f)))), u32(std::max(0, int(std::lround(y)))),
                                   u32(std::max(0, int(std::floor(z / 18.0f)))), 0, 0, 0, 0, 0};
            for (int i = 0; i < 10; i++) {
                memory.Write32(kSixMail + 0x40 + 4 * i, cells[i]);
            }
            memory.Write32(kSixMail, 1);
            return true;
        }
        const float at[3] = {x, y, z};
        u32 bits[3];
        std::memcpy(bits, at, sizeof(bits));
        memory.Write32(kJump + 4, zone);
        memory.Write32(kJump + 8, 2);
        memory.Write32(kJump + 0xC, 0);
        for (int i = 0; i < 3; i++) {
            memory.Write32(kJump + 0x10 + 4 * i, bits[i]);
        }
        memory.Write32(kJump, 1);
        return true;
    }
    bool jumpPending(Core::System& system) {
        return stubs && system.Memory().Read32(kJump) != 0;
    }

    void clearMail(Core::System& system) {
        auto& memory = system.Memory();
        if (xy()) {
            memory.Write32(kXyMons, 0);
            return;
        }
        if (six()) {
            for (u32 a = kSixMail + 4; a < kSixEnd; a += 4) {
                memory.Write32(a, 0);   // the battle's words, the money no longer kept
            }
            return;
        }
        for (u32 a = kMail; a < kMail + kMailSize; a += 4) {
            memory.Write32(a, 0);
        }
    }

    void restore(Core::System& system) {
        auto& memory = system.Memory();
        auto process = system.Kernel().GetCurrentProcess();
        for (int i = 0; i < 6; i++) {
            const Saved& s = saved[i];
            const u32 object = memory.Read32(gGen7->partyKnown + 4 * i);
            const u32 data = object ? memory.Read32(object + kDataInObject) : 0;
            const u32 stats = object ? memory.Read32(object + kStatsInObject) : 0;
            if (object != s.object || !Readable(memory, *process, data, sizeof(s.data)) || !Readable(memory, *process, stats, sizeof(s.stats))) {
                continue;
            }
            memory.WriteBlock(*process, data, s.data, sizeof(s.data));
            memory.WriteBlock(*process, stats, s.stats, sizeof(s.stats));
        }
        memory.Write8(gGen7->partyKnown + kPartyCountInArray, count);
        if (moneyKnown) {
            rt.money.system = &system;
            rt.money.write(money);
        }
    }

    void tick(Core::System& system) {
        if (wanted) {
            install(system);
        }
        if (phase == Off || !stubs) {
            return;
        }
        auto& memory = system.Memory();
        frames++;
        if (phase == Starting) {
            if (memory.Read32(kFlag) == 0) {
                phase = Fighting;
                frames = 0;
                renameLeft = 30;
            } else if (frames > 150) {
                // The game never took it (no field tick: a menu, a scene): nothing happened.
                if (!six()) {
                    classWord(system, 0);
                }
                memory.Write32(kFlag, 0);
                clearMail(system);
                phase = Off;
                outcome = 0;
            }
            return;
        }
        if (phase == Fighting) {
            if (renameLeft > 0) {
                renameLeft = renameFoe(system) ? 0 : renameLeft - 1;
            }
            if (xy()) {
                const u8 b = memory.Read8(xyGameData + 0x1CC);
                if (b != 0xEE) {
                    // 1 gagné, 4 l'autre a fui (vrai 1 contre 1 abandonné en face, vu au labo) : gagné aussi.
                    result = b == 1 || b == 4 ? 1 : 2;
                    phase = Over;
                    frames = 0;
                }
                return;
            }
            if (six() ? memory.Read32(kSixMail + 0x24) == 8 : memory.Read32(kLog + 0x18) == 8) {
                // 1 won, 4 the other ran away (a real one against one given up there): won too.
                const u32 b = (six() ? memory.Read32(kSixMail + 0x18) : memory.Read32(kLog + 4)) & 0xFF;
                // ORAS aussi : 3 chez qui a fui, 4 en face (vu au labo le 2026-11-20).
                result = b == 1 || b == 4 ? 1 : 2;
                phase = Over;
                frames = 0;
            }
            return;
        }
        // Over: once the player walks the field again, everything put back.
        if (frames > 30 && !st.gameBusy && st.posOk && st.field) {
            if (!six()) {
                system.Memory().Write32(kFade, 1);   // the picture back, from the field's next tick
            }
            restore(system);
            if (!six()) {
                classWord(system, 0);   // trainers of the game load their own class again
            }
            if (xy() && xyMoneyKnown) {
                const u32 save = memory.Read32(xyGameData);
                memory.Write32(save + 0x3420, xyMoney);   // the prize of a victory undone too
            }
            clearMail(system);
            phase = Off;
            outcome = result;
        }
    }
};
UsumBattle ub;
#include "core/usum_duel6.h"

// Our hero's sex (0 a boy, 1 a girl, -1 not known): MyStatus (PKHeX MyStatus7: +4 the game, +5 the
// sex, +0x38 the name), a save block before Misc in memory (vtable then the block, +8 in Ultra Moon:
// Misc 0x33015208, MyStatus 0x33012810), found from Misc's object by those words.
int OwnHeroSex(Core::System& system) {
    static u32 known = 0;
    auto process = system.Kernel().GetCurrentProcess();
    if (!process) {
        return -1;
    }
    auto& memory = system.Memory();
    if (gGen7->six) {
        // The trainer card (MyStatus6: +4 the game 24 X, 25 Y, 26 Alpha Sapphire, 27 Omega Ruby, +5
        // the sex) at a fixed place: X and Y 0x08C79C2C, Omega Ruby and Alpha Sapphire 0x08C7D350.
        const u32 card = gGen7->six->kind == 1 ? 0x08C79C2C : 0x08C7D350;
        if (!memory.IsValidVirtualAddress(*process, card + 8)) {
            return -1;
        }
        const u8 game6 = memory.Read8(card + 4), sex6 = memory.Read8(card + 5);
        return game6 >= 24 && game6 <= 27 && sex6 <= 1 ? sex6 : -1;
    }
    const u8 game = gTitle == kUltraMoon ? 33 : gTitle == kUltraSun ? 32 : gTitle == kSun ? 30 : gTitle == kMoon ? 31 : 0;
    if (!game) {
        return -1;
    }
    rt.money.system = &system;
    const u32 misc = rt.money.Located();
    if (!misc) {
        return -1;
    }
    const u32 vtable = memory.Read32(misc);
    const auto fits = [&](u32 o) {
        if (!memory.IsValidVirtualAddress(*process, o) || !memory.IsValidVirtualAddress(*process, o + 8 + 0x38 + 26) ||
            !SameModule(memory.Read32(o), vtable) || memory.Read8(o + 8 + 4) != game || memory.Read8(o + 8 + 5) > 1) {
            return false;
        }
        const u16 first = memory.Read16(o + 8 + 0x38);
        return first >= 0x20 && first != 0xFFFF && memory.Read16(o + 8 + 0x38 + 24) == 0;
    };
    if (!known || !fits(known)) {
        known = 0;
        for (u32 o = misc - 4; o + 0x10000 > misc && o >= 0x30000000; o -= 4) {
            if (fits(o)) {
                known = o;
                break;
            }
        }
    }
    return known ? memory.Read8(known + 8 + 5) : -1;
}

// The real one against one (Ultra Moon, measured on 2026-11-16).  Each console plays COMBATTRE as
// above (its own party is the battle's client 0, the other's client 1), with the same seed, and
// answers for client 1 what the other player chose on their own console.  The battle's code (the
// module Battle.cro, loaded for each battle) gets three fixes so that both consoles tell the same
// battle: speed ties settled by whose Pokemon it is rather than by its place, no experience (it
// is drawn at another time on each side), and the "Set" style (the question to switch after a
// knock out is asked of one side only).  Obedience always.  Every word is checked before it is
// changed: a game that does not hold them gets the battle against the computer, as before.
// Where the real one against one's words go in each game: Ultra Moon's measured on 2026-11-16,
// Sun and Moon's (the same Battle.cro in both, the same fixed code where it matters) on 2026-11-17.
struct DuelAt {
    u32 rand, randLiteral, randBack;   // GetPublicRand, the literal it loads, where its start goes on
    u32 zone;                          // our dead code (0x244 bytes)
    u32 staticHeader;                  // the static module's header: the module list
    u32 calc;                          // BTL_CALC in Battle.cro's .data: +8 the MainModule's SFMT
    u32 style, clients;                // in the MainModule
    u32 tieCallA, tieWordA, tieCallB, tieWordB, randomFn, expCall, expWord, obey;   // in Battle.cro
    u32 bag, bagWord;   // the Bag's "back to the menu if no item" beq: a b, the Bag always gives nothing
    u32 run, runWord, runTo;   // FUITE: the trainer battle's "no running" beq, sent to the online battle's question
};
constexpr DuelAt kDuelUltra = {0x3FBFA8, 0x6A5518, 0x3FBFB0, 0x5B9C80, 0x8B2000, 0xC34, 0xA84, 0xA94,
                               0x160C8, 0xEB01BB28, 0x827D0, 0xEB000966, 0x84D70, 0x2E254, 0xEBFFF62E, 0x176FC, 0x2724, 0x0A00003F,
                               0x358C, 0x0A000075, 0x0A00007C};
// Ultra Sun: the same Battle.cro (same bytes), its fixed code 4 bytes earlier here.
constexpr DuelAt kDuelUltraSun = {0x3FBFA4, 0x6A5518, 0x3FBFAC, 0x5B9C80, 0x8B2000, 0xC34, 0xA84, 0xA94,
                                  0x160C8, 0xEB01BB28, 0x827D0, 0xEB000966, 0x84D70, 0x2E254, 0xEBFFF62E, 0x176FC, 0x2724, 0x0A00003F,
                                  0x358C, 0x0A000075, 0x0A00007C};
constexpr DuelAt kDuelSunMoon = {0x3E9F7C, 0x673BE0, 0x3E9F84, 0x595A80, 0x869000, 0xB04, 0xA80, 0xA90,
                                 0x15AC0, 0xEB01B44E, 0x80620, 0xEB000976, 0x82C00, 0x2CDBC, 0xEBFFF6FB, 0x170DC, 0x26A4, 0x0A00003F,
                                 0x34E8, 0x0A000064, 0x0A00006B};

struct UsumDuel {
    // The running game's: GetPublicRand's first two words, and ours in the dead code (zone).
    static constexpr u32 kRandWord0 = 0xE92D4010, kRandWord1 = 0xE59F4024;
    static constexpr u32 kObeyWord0 = 0xE92D41F0, kObeyWord1 = 0xE1A04000, kAnswer = 0x2C;
    u32 kRand = 0, kTieA = 0, kNoExp = 0, kRandStub = 0, kSeedFlag = 0, kSeed = 0, kSeedCount = 0, kGuest = 0, kTieB = 0, kZoneEnd = 0;
    const DuelAt* at = nullptr;
    // GetPublicRand's stub: when the flag is up and the caller is the battle's (mov r1, r0 ; str
    // r0, [r5, #0x9E0] after the call), the seed, counted; otherwise GetPublicRand's own start.
    u32 kRandCode[27] = {
        0xE59FC04C, 0xE59CC000, 0xE35C0000, 0x0A00000D, 0xE59EC000, 0xE59F003C, 0xE15C0000, 0x1A000009, 0xE59EC004,
        0xE59F0030, 0xE15C0000, 0x1A000005, 0xE59F0028, 0xE590C004, 0xE28CC001, 0xE580C004, 0xE5900000, 0xE12FFF1E,
        0xE92D4010, 0xE59F4010, 0xE59FF010, 0 /* flag */, 0xE1A01000, 0xE58509E0, 0 /* seed */, 0 /* literal */, 0 /* back */};
    // No experience: the call that computes it for the party gets its six results set to zero.
    static constexpr u32 kNoExpCode[6] = {0xE3A01000, 0xE3A02018, 0xE4801004, 0xE2522001, 0x1AFFFFFC, 0xE12FFF1E};
    // The ties: Random(2), then swapped (eor r0, #1) when the entry's Pokemon (id >= 6: client 1)
    // is on the guest's side (kGuest).  Word 1 is the bl to Random, word 2 how the entry is read.
    u32 kTieCode[13] = {0xE92D4010, 0, 0, 0xE5D44019, 0xE3540006, 0x33A04000, 0x23A04001,
                        0xE59FC00C, 0xE59CC000, 0xE154000C, 0x02200001, 0xE8BD8010, 0 /* guest */};
    static constexpr u32 kTieEntryA = 0xE5954000, kTieEntryB = 0xE7954108;   // ldr r4, [r5] ; ldr r4, [r5, r8, lsl #2]

    // 1: Ultra Sun and Ultra Moon's battle (the same Battle.cro), 2: Sun and Moon's.  0: the battle
    // against the computer.
    static int Engine() {
        if (gTitle == kUltraMoon || gTitle == kUltraSun) return 1;
        if (gTitle == kSun || gTitle == kMoon) return 2;
        if (Duel6::Layout()) return 3;   // the 6th generation: usum_duel6.h
        return 0;
    }
    // The running game's addresses (false: no real one against one here).
    bool layout() {
        const int e = Engine();
        at = e == 1 ? (gTitle == kUltraSun ? &kDuelUltraSun : &kDuelUltra) : e == 2 ? &kDuelSunMoon : nullptr;
        if (!at) {
            return false;
        }
        kRand = at->rand;
        kTieA = at->zone, kNoExp = kTieA + 0x40, kRandStub = kTieA + 0x80, kSeedFlag = kTieA + 0x180;
        kSeed = kSeedFlag + 4, kSeedCount = kSeedFlag + 8, kGuest = kSeedFlag + 0xC, kTieB = kTieA + 0x210, kZoneEnd = kTieB + 0x34;
        kRandCode[21] = kSeedFlag, kRandCode[24] = kSeed, kRandCode[25] = at->randLiteral, kRandCode[26] = at->randBack;
        kTieCode[12] = kGuest;
        return true;
    }

    int role = -1;                 // 0 the one who asked (and drew the seed), 1 the other
    bool helloSent = false, seedKnown = false, modeSent = false;
    u32 seed = 0;
    int peerEngine = -1, peerMode = -1, waited = 0;
    int peerSex = -1;                    // the other's hero (their hello's 8th byte; older ones send 7)
    std::deque<std::vector<u8>> out;
    std::map<u16, std::vector<u8>> in;   // the other player's choices, by the server's serial number
    // This battle's.
    bool active = false, patched = false, released = false;
    u32 header = 0, data = 0, mm = 0, c1 = 0, a0 = 0, a1 = 0;
    int lastSent = -1, frames = 0;
    u8 sequence = 0;                     // client 1's step before it was stopped

    static u32 Bl(u32 at, u32 to) { return 0xEB000000u | (((to - (at + 8)) >> 2) & 0xFFFFFF); }
    static bool Readable(Memory::MemorySystem& memory, const Kernel::Process& process, u32 a, u32 size) {
        return a && memory.IsValidVirtualAddress(process, a) && memory.IsValidVirtualAddress(process, a + size - 1);
    }

    void reset() {
        role = -1;
        helloSent = seedKnown = modeSent = false;
        seed = 0;
        peerEngine = peerMode = peerSex = -1;
        waited = 0;
        out.clear();
        in.clear();
        active = patched = released = false;
        lastSent = -1;
    }

    void setRole(int id) {
        if (active || id == role) {
            return;
        }
        role = id;
        helloSent = false;
        if (id == 0 && !seedKnown) {
            std::random_device rd;
            seed = rd() ^ u32(std::chrono::steady_clock::now().time_since_epoch().count()) * 2654435761u;
            seed = seed ? seed : 1;
            seedKnown = true;
        }
    }
    bool take(std::vector<u8>& block) {
        if (!helloSent && role >= 0) {
            const int sex = td.game.mons.system ? OwnHeroSex(*td.game.mons.system) : -1;
            block = {1, u8(Engine()), u8(role), u8(seed), u8(seed >> 8), u8(seed >> 16), u8(seed >> 24), u8(sex < 0 ? 0xFF : sex)};
            helloSent = true;
            return true;
        }
        if (out.empty()) {
            return d6.take(block);
        }
        block = std::move(out.front());
        out.pop_front();
        return true;
    }
    void put(const std::vector<u8>& block) {
        if (block.size() >= 7 && block[0] == 1) {
            peerEngine = block[1];
            peerSex = block.size() >= 8 && block[7] <= 1 ? block[7] : -1;
            if (block[2] == 0) {
                seed = u32(block[3]) | u32(block[4]) << 8 | u32(block[5]) << 16 | u32(block[6]) << 24;
                seedKnown = true;
            }
        } else if (block.size() == 4 + kAnswer && block[0] == 2) {
            in[u16(block[1] | block[2] << 8)] = block;
        } else if (block.size() >= 2 && block[0] == 4) {
            peerMode = block[1];
        } else {
            d6.put(block);
        }
    }

    // COMBATTRE may start: the other's first words are here (or never came: an older version, a
    // few seconds later).
    bool ready() {
        if (!Engine() || (peerEngine >= 0 && seedKnown)) {
            return true;
        }
        return ++waited > 240;
    }

    // Our words in the fixed code, GetPublicRand's start pointing to them.  Once per game.
    bool installFixed(Core::System& system) {
        if (!layout()) {
            return false;
        }
        auto process = system.Kernel().GetCurrentProcess();
        auto& memory = system.Memory();
        if (!process || !Readable(memory, *process, kRand, 8) || !Readable(memory, *process, kTieA, kZoneEnd - kTieA)) {
            return false;
        }
        const u32 w0 = memory.Read32(kRand), w1 = memory.Read32(kRand + 4);
        const bool hooked = w0 == 0xE51FF004 && w1 == kRandStub;   // ldr pc, [pc, #-4] ; .word stub
        if (hooked && memory.Read32(kRandStub) == kRandCode[0] && memory.Read32(kNoExp) == kNoExpCode[0]) {
            return true;
        }
        if (!hooked && (w0 != kRandWord0 || w1 != kRandWord1)) {
            return false;
        }
        // The dead code: zero, or ours.
        for (u32 a = kTieA; a < kZoneEnd; a += 4) {
            const u32 w = memory.Read32(a);
            const bool rand = a >= kRandStub && a < kRandStub + sizeof(kRandCode) && w == kRandCode[(a - kRandStub) / 4];
            const bool noexp = a >= kNoExp && a < kNoExp + sizeof(kNoExpCode) && w == kNoExpCode[(a - kNoExp) / 4];
            const bool tie = (a >= kTieA && a < kTieA + sizeof(kTieCode)) || (a >= kTieB && a < kTieB + sizeof(kTieCode)) ||
                             (a >= kSeedFlag && a < kGuest + 4);
            if (w && !rand && !noexp && !tie) {
                LOG_WARNING(Core, "coop duel: dead code {:08X} holds {:08X}, no real one against one", a, w);
                return false;
            }
        }
        memory.WriteBlock(*process, kRandStub, kRandCode, sizeof(kRandCode));
        memory.WriteBlock(*process, kNoExp, kNoExpCode, sizeof(kNoExpCode));
        memory.Write32(kSeedFlag, 0);
        system.GetCore(0).InvalidateCacheRange(kTieA, kZoneEnd - kTieA);
        memory.Write32(kRand + 4, kRandStub);
        memory.Write32(kRand, 0xE51FF004);
        system.GetCore(0).InvalidateCacheRange(kRand, 8);
        return true;
    }

    // ub.start just took COMBATTRE: the seed for the battle's call, and who is the guest.
    void begin(Core::System& system) {
        const bool duel = Engine() && peerEngine == Engine() && seedKnown && (Engine() == 3 ? d6.begin(system, seed, role) : installFixed(system));
        auto& memory = system.Memory();
        active = duel;
        patched = released = false;
        lastSent = -1;
        frames = 0;
        mm = c1 = a0 = a1 = header = data = 0;
        if (duel && Engine() != 3) {
            memory.Write32(kSeed, seed);
            memory.Write32(kSeedCount, 0);
            memory.Write32(kGuest, role == 0 ? 1 : 0);   // the guest's party: client 1 here, client 0 there
            memory.Write32(kSeedFlag, 1);
        }
        if (!modeSent && Engine()) {
            out.push_back({4, u8(duel ? 1 : 0)});
            modeSent = true;
        }
        LOG_INFO(Core, "coop duel: {} (role {}, seed {:08X}, other's engine {})", duel ? "real one against one" : "against the computer",
                 role, seed, peerEngine);
    }

    // Battle.cro in the list of loaded modules: its header and its .data.
    bool findBattle(Memory::MemorySystem& memory, const Kernel::Process& process) {
        if (!Readable(memory, process, at->staticHeader + 0x88, 4)) {
            return false;
        }
        u32 a = memory.Read32(at->staticHeader + 0x88);
        for (int n = 0; a && n < 64; n++) {
            if (!Readable(memory, process, a, 0x100)) {
                return false;
            }
            const u32 name = memory.Read32(a + 0xC0), size = memory.Read32(a + 0xC4);
            if ((size == 6 || size == 7) && Readable(memory, process, name, 6)) {
                char text[6];
                memory.ReadBlock(name, text, sizeof(text));
                const u32 segments = memory.Read32(a + 0xC8);
                if (std::memcmp(text, "Battle", 6) == 0 && (size == 6 || memory.Read8(name + 6) == 0) &&
                    Readable(memory, process, segments, 0x30)) {
                    header = a;
                    data = memory.Read32(segments + 24);   // segments: text, rodata, data, bss (address, size, type)
                    return Readable(memory, process, data + at->calc, 12);
                }
            }
            a = memory.Read32(a + 0x88);
        }
        return false;
    }

    // No real one against one in this battle (before client 1 is stopped): the other console told.
    void stop(Core::System& system) {
        system.Memory().Write32(kSeedFlag, 0);
        if (peerMode != 0) {
            out.push_back({4, 0});
        }
        active = false;
    }

    // Client 1 back to the computer: the other player left, or the two battles parted.
    void release(Core::System& system, const char* why) {
        if (released || !c1) {
            return;
        }
        released = true;
        out.push_back({4, 0});   // the other console stops too
        system.Memory().Write8(c1 + 0xA94, sequence);
        LOG_WARNING(Core, "coop duel: client 1 back to the computer ({})", why);
    }

    // Once the battle's MainModule exists: the fixes, then client 1 stopped.
    bool patch(Core::System& system) {
        auto process = system.Kernel().GetCurrentProcess();
        auto& memory = system.Memory();
        if (!process || memory.Read32(kSeedCount) == 0 || !findBattle(memory, *process)) {
            return false;
        }
        const u32 calc = memory.Read32(data + at->calc + 8);   // BTL_CALC's SFMT: the MainModule's, at +0x18
        if (calc < 0x18 || !Readable(memory, *process, calc - 0x18, 0xAA0)) {
            return false;
        }
        mm = calc - 0x18;
        const u32 c0 = memory.Read32(mm + at->clients);
        c1 = memory.Read32(mm + at->clients + 4);
        if (memory.Read32(mm + 0x9E0) != seed || !Readable(memory, *process, c0, 0x1630) || !Readable(memory, *process, c1, 0x1630)) {
            return false;
        }
        a0 = memory.Read32(c0 + 0x70);
        a1 = memory.Read32(c1 + 0x70);
        if (!Readable(memory, *process, a0, 0x2F04) || !Readable(memory, *process, a1, 0x2F04)) {
            return false;
        }
        memory.Write32(kSeedFlag, 0);
        struct Word { u32 at, from, to; };
        const Word words[] = {{header + at->tieCallA, at->tieWordA, Bl(header + at->tieCallA, kTieA)},
                              {header + at->tieCallB, at->tieWordB, Bl(header + at->tieCallB, kTieB)},
                              {header + at->expCall, at->expWord, Bl(header + at->expCall, kNoExp)},
                              {header + at->obey, kObeyWord0, 0xE3A00000},       // mov r0, #0: it obeys
                              {header + at->obey + 4, kObeyWord1, 0xE12FFF1E},   // bx lr
                              // The Bag: an item used on one console only would part the two battles.
                              {header + at->bag, at->bagWord, (at->bagWord & 0x0FFFFFFF) | 0xE0000000},
                              // FUITE: "Voulez-vous abandonner et quitter le combat ?" as online, then the run
                              // action (kind 4): result 3 here, 4 ("the other ran") on the other console.
                              {header + at->run, at->runWord, at->runTo}};
        for (const Word& w : words) {
            if (!w.from) {
                continue;   // not measured in this game
            }
            const u32 now = Readable(memory, *process, w.at, 4) ? memory.Read32(w.at) : 0;
            if (now != w.from && now != w.to) {
                LOG_WARNING(Core, "coop duel: Battle.cro {:08X} holds {:08X}, no real one against one", w.at, now);
                stop(system);
                return false;
            }
        }
        u32 tie[13];
        for (int k = 0; k < 2; k++) {
            const u32 at = k ? kTieB : kTieA;
            std::memcpy(tie, kTieCode, sizeof(tie));
            tie[1] = Bl(at + 4, header + this->at->randomFn);
            tie[2] = k ? kTieEntryB : kTieEntryA;
            memory.WriteBlock(*process, at, tie, sizeof(tie));
            system.GetCore(0).InvalidateCacheRange(at, sizeof(tie));
        }
        for (const Word& w : words) {
            if (!w.from) {
                continue;
            }
            memory.Write32(w.at, w.to);
            system.GetCore(0).InvalidateCacheRange(w.at, 4);
        }
        memory.Write8(mm + at->style, 1);   // the "Set" style
        sequence = memory.Read8(c1 + 0xA94);
        memory.Write8(c1 + 0xA94, 0x0B);   // client 1 does nothing more: we answer for it
        patched = true;
        LOG_INFO(Core, "coop duel: Battle.cro at {:08X}, MainModule {:08X}, client 1 stopped at step {}", header, mm, sequence);
        return true;
    }

    // An action seen from the other console: the target's place is the other way round.
    static void Mirror(std::vector<u8>& answer) {
        const int count = std::min<int>(answer[0], 10);
        for (int i = 0; i < count; i++) {
            u32 act;
            std::memcpy(&act, &answer[4 + 4 * i], 4);
            if ((act & 0xF) == 1) {   // a move: bits 4-7 the place it aims at
                act ^= 0x10;
            }
            std::memcpy(&answer[4 + 4 * i], &act, 4);
        }
    }

    void tick(Core::System& system) {
        if (!active) {
            return;
        }
        if (Engine() == 3) {
            d6.tick(system, peerMode);
            active = d6.active;
            return;
        }
        if (ub.phase == UsumBattle::Off || ub.phase == UsumBattle::Over) {
            system.Memory().Write32(kSeedFlag, 0);
            active = false;
            in.clear();
            return;
        }
        frames++;
        if (!patched) {
            if (peerMode == 0 || (!patch(system) && active && frames > 60 * 60)) {
                stop(system);   // the computer plays client 1, on both consoles
            }
            return;
        }
        if (released) {
            return;
        }
        auto& memory = system.Memory();
        // The battle still there (its module, its MainModule).
        if (memory.Read32(data + at->calc + 8) != mm + 0x18) {
            active = false;
            return;
        }
        if (peerMode == 0) {
            release(system, "the other plays against the computer");
            return;
        }
        // This player's choice, once made: to the other console.
        const u8 cmd = memory.Read8(a0 + 0x2F00);
        const u16 serial = memory.Read16(a0 + 0x1784);
        if ((cmd == 2 || cmd == 4 || cmd == 5) && memory.Read16(a0 + 0x1786) == cmd && memory.Read16(a0 + 0x1788) == kAnswer &&
            memory.Read16(a0 + 4) == serial && int(serial) != lastSent) {
            std::vector<u8> block(4 + kAnswer);
            block[0] = 2;
            block[1] = u8(serial);
            block[2] = u8(serial >> 8);
            block[3] = cmd;
            memory.ReadBlock(a0 + 0x178C, block.data() + 4, kAnswer);
            out.push_back(std::move(block));
            lastSent = serial;
        }
        // Client 1's answer, when the server waits for it.
        if (memory.Read8(a1 + 0x2F02) != 3 || (memory.Read8(a1 + 0x2F03) & 1)) {
            return;
        }
        const u16 asked = memory.Read16(a1 + 4), what = memory.Read16(a1 + 6);
        std::vector<u8> answer;
        if (what == 2 || what == 4 || what == 5) {
            bool theirs = what == 2;
            const u16 size = std::min<u16>(memory.Read16(a1 + 8), 6);
            for (u16 i = 0; i < size; i++) {
                theirs = theirs || memory.Read8(a1 + 0xC + i) == 1;   // a place of client 1's to fill
            }
            if (theirs) {
                const auto it = in.find(asked);
                if (it == in.end()) {
                    return;   // the other player has not chosen yet
                }
                if (it->second[3] != what) {
                    release(system, "the two battles parted");
                    return;
                }
                answer.assign(it->second.begin() + 4, it->second.end());
                Mirror(answer);
            } else {
                answer.assign(kAnswer, 0);
                answer[0] = 1;   // nothing to send in
            }
        } else {
            answer.assign(4, 0);
        }
        const u16 header4[4] = {asked, what, u16(answer.size()), memory.Read16(a1 + 0xA)};
        auto process = system.Kernel().GetCurrentProcess();
        memory.WriteBlock(*process, a1 + 0x1784, header4, sizeof(header4));
        memory.WriteBlock(*process, a1 + 0x178C, answer.data(), answer.size());
        memory.Write8(a1 + 0x2F03, memory.Read8(a1 + 0x2F03) | 1);
        in.erase(in.begin(), in.upper_bound(asked));
    }
};
UsumDuel ud;

void UsumDuelRole(int id) { ud.setRole(id); }
bool UsumDuelOut(std::vector<u8>& out) { return ud.take(out); }
void UsumDuelIn(const std::vector<u8>& data) { ud.put(data); }
void UsumDuelGone() {
    if (td.game.mons.system) {
        d6.gone(*td.game.mons.system);
    }
    if (ud.active && ud.patched && td.game.mons.system) {
        ud.release(*td.game.mons.system, "the other player left");
    }
}
void UsumDuelNew() {
    if (!ud.active && ub.phase == UsumBattle::Off) {
        ud.reset();
        d6.reset();
    }
}

// A battle between players (COMBATTRE in the A menu, the real 1 v 1 of either generation, or the
// trade session's), and 5 seconds after it: the teams given back by the mod at its end are not a
// change the Soul Link should count.
bool CoopBattleOn() {
    static int after = 0;
    if (ub.phase != UsumBattle::Off || ud.active || d6.active || td.session.fighting()) {
        after = 300;
        return true;
    }
    if (after > 0) {
        after--;
        return true;
    }
    return false;
}

// Offered since the fade in after it (tested with two on 2026-11-12: three battles, a trade and
// the X menu after them).  POKECOOP_3DS_BATTLE=0 turns it off.
bool UsumBattleEnabled() {
    static const bool on = !(std::getenv("POKECOOP_3DS_BATTLE") && std::string(std::getenv("POKECOOP_3DS_BATTLE")) == "0");
    return on;
}
// The L+R panel (CoopLook): REJOINDRE an online player, to a zone this player has been to.
struct UsumLook : CoopLook::Game {
    Core::System* system = nullptr;
    std::vector<int> seats;
    std::vector<u32> visited;          // zones, sorted
    std::string path;
    bool loaded = false;
    int cooldown = 0;                  // frames after a jump, before another

    int sex() override { return -1; }
    bool setSex(int, std::string& why) override {
        why = "PAS DANS CE JEU";
        return false;
    }
    bool hasColours() const override { return false; }
    bool hasLook() const override { return false; }

    void load() {
        if (loaded) {
            return;
        }
        loaded = true;
        const char* dir = std::getenv("POKECOOP_MOD_STATE");
        if (!dir || !*dir) {
            return;
        }
        path = std::string(dir) + "/lieux_3ds.txt";
        if (FILE* in = CoopRoulette::file::open(path, "rb")) {
            unsigned z = 0;
            while (std::fscanf(in, "%u", &z) == 1) {
                visited.push_back(z);
            }
            std::fclose(in);
            std::sort(visited.begin(), visited.end());
            visited.erase(std::unique(visited.begin(), visited.end()), visited.end());
        }
    }
    // Each frame on the field: this zone is one the player has been to.
    void note(u32 zone) {
        load();
        const auto at = std::lower_bound(visited.begin(), visited.end(), zone);
        if (at != visited.end() && *at == zone) {
            return;
        }
        visited.insert(at, zone);
        if (path.empty()) {
            return;
        }
        std::string text;
        for (u32 z : visited) {
            text += std::to_string(z) + "\n";
        }
        const std::string temp = path + ".tmp";
        if (FILE* out = CoopRoulette::file::open(temp, "wb")) {
            const bool ok = std::fwrite(text.data(), 1, text.size(), out) == text.size();
            if (std::fclose(out) == 0 && ok && !CoopRoulette::file::rename(temp, path)) {
                CoopRoulette::file::remove(path);
                CoopRoulette::file::rename(temp, path);
            }
        }
    }
    int travelers() override {
        seats.clear();
        if (!st.online || !BattleKnown()) {
            return 0;
        }
        for (int s = 0; s < kSeats; s++) {
            if (st.partners[s].known && !st.partners[s].name.empty()) {
                seats.push_back(s);
            }
        }
        return int(seats.size());
    }
    std::string travelerName(int i) override {
        if (i < 0 || i >= int(seats.size())) {
            return std::string();
        }
        const std::string name = CoopTrade::caps(st.partners[seats[size_t(i)]].name, 10);
        return name.empty() ? std::string("JOUEUR") : name;
    }
    bool travel(int i, std::string& why) override {
        if (i < 0 || i >= int(seats.size()) || !st.partners[seats[size_t(i)]].known || !system) {
            why = "PLUS PERSONNE ICI";
            return false;
        }
        const Partner& p = st.partners[seats[size_t(i)]];
        const std::string name = travelerName(i);
        if (!td.game.free() || cooldown > 0 || ub.phase != UsumBattle::Off || ub.jumpPending(*system)) {
            why = "PAS ICI : RETOURNE SUR LA CARTE";
            return false;
        }
        if (SameArea(p, st.ownZone, st.ownX, st.ownZ) && std::fabs(p.x - st.ownX) < 150.0f * gUnit && std::fabs(p.z - st.ownZ) < 150.0f * gUnit) {
            why = "TU ES D" "\x02" "J" "\x02" " PR" "\x02" "S DE " + name;
            return false;
        }
        load();
        if (!std::binary_search(visited.begin(), visited.end(), p.zone)) {
            why = "TU N'ES PAS ENCORE ALL" "\x02" " L" "\x01";
            return false;
        }
        // A step behind them (a square is 100 units), on their ground.
        const float back = 70.0f * gUnit;
        const float x = p.x - std::sin(p.yaw) * back, z = p.z - std::cos(p.yaw) * back;
        if (!ub.jump(*system, p.zone & 0x00FFFFFF, x, p.y, z)) {
            why = "PAS DANS CE JEU";
            return false;
        }
        cooldown = 180;
        return true;
    }
};
UsumLook ul;
CoopLook::Panel lp;
bool lpConfigured = false;

bool UsumBattleCan() {
    Core::System* system = td.game.mons.system;
    return system && UsumBattleEnabled() && ub.ready(*system);
}
bool UsumBattleStart(const std::vector<CoopTrade::Mon>& theirs, const std::string& name) {
    Core::System* system = td.game.mons.system;
    // A real one against one waits for the other's first words (its battle, the seed, their hero).
    if (!system || !UsumBattleEnabled() || !ud.ready() || !ub.start(*system, theirs, name, ud.peerSex)) {
        return false;
    }
    ud.begin(*system);
    return true;
}
int UsumBattleOutcome() {
    if (ub.phase != UsumBattle::Off) {
        return -1;
    }
    const int o = ub.outcome < 0 ? 0 : ub.outcome;
    ub.outcome = -1;
    return o;
}
// After an exchange: the Pokemon received goes into the Pokedex.
void RegisterReceived(Core::System& system) {
    if (!td.game.toRegister) {
        return;
    }
    td.game.toRegister = false;
    if (auto process = system.Kernel().GetCurrentProcess()) {
        if (td.game.evolvedOnArrival) {
            td.news.Register(system.Memory(), *process, td.game.arrived);
        }
        td.news.Register(system.Memory(), *process, td.game.received);
    }
}

void TradeFrame(Core::System& system, bool overlayShown) {
    td.game.mons.system = &system;
    td.game.panelOpen = st.roulette && rt.roulette.isOpen();
    ub.tick(system);
    ud.tick(system);
    const u32 keys = RouletteKeys(rt.realKeys);
    td.game.keys(keys & ~td.lastKeys);
    td.lastKeys = keys;
    std::deque<std::pair<int, std::vector<u8>>> in;
    int seat = -1;
    {
        std::lock_guard g(st.lock);
        in.swap(st.tradeIn);
        seat = st.linkUp ? st.seat : -1;
    }
    td.session.setMe(seat);
    for (const auto& m : in) {
        td.session.receive(m.first, m.second.data(), m.second.size(), td.game);
    }
    RegisterReceived(system);
    if (!lpConfigured) {
        lpConfigured = true;
        lp.configure();
    }
    ul.system = &system;
    if (ul.cooldown > 0) {
        ul.cooldown--;
    }
    if (td.game.free()) {
        ul.note(st.ownZone);
    }
    // The L+R panel first, while the menu between players and the casino are closed: the menu
    // then gets what the panel let through, so the A confirming REJOINDRE (kept by the panel
    // until let go) never opens it as a new press after the trip.
    u32 menuKeys = keys;
    if (!td.session.isOpen() && !(st.roulette && rt.roulette.isOpen())) {
        menuKeys = lp.filter(keys, ul);
    }
    if (!(lp.isOpen() || td.game.panelOpen) || td.session.isOpen()) {   // panelOpen: the casino
        td.session.filter(menuKeys, td.game);
    } else {
        td.session.elsewhere();
    }
    // What happened in this game, for the others: Misc is looked for here when neither the
    // casino nor the Nuzlocke mods do it (once a frame, by one of them).
    if (!st.roulette && !st.nuzlocke) {
        KnowTitle(system);
        rt.money.system = &system;
        rt.money.tick();
    }
    if (seat >= 0) {
        td.news.tick(td.session, td.game);
    } else {
        td.news.pause();
    }
    for (int s = 0; s < kSeats; s++) {
        gEmotes[s] = s == seat ? 0 : td.session.emoteOf(s);
    }
    gMyEmote = td.session.emoteOf(seat);
    std::vector<u8> out;
    while (td.session.take(out)) {
        std::lock_guard g(st.lock);
        if (st.tradeOut.size() < 64) {
            st.tradeOut.push_back(out);
        }
    }
    td.aOpens = gGen7 != &kUsum && seat >= 0 && !td.game.panelOpen && !td.session.isOpen() && !td.session.fighting() &&
                td.game.free() && td.game.facing() >= 0;
    // The menu or its last word, over the rest.
    td.drawn = false;
    if (st.pixels.empty()) {
        return;
    }
    td.session.draw(kOverlayWidth, kOverlayHeight, [](int, int, u8, u8, u8) { td.drawn = true; });
    if (!td.drawn && !lp.isOpen()) {
        return;
    }
    if (!overlayShown) {
        std::fill(st.pixels.begin(), st.pixels.end(), 0);
    }
    const auto put = [](int x, int y, u8 r, u8 g, u8 b) { st.pixels[y * kOverlayWidth + x] = Rgba(r, g, b); };
    lp.draw(kOverlayWidth, kOverlayHeight, put, -1);
    td.session.draw(kOverlayWidth, kOverlayHeight, put);
    st.hasPixels = true;
}

} // namespace

// Les Portes de l'Infini (pmd_gti.h) : desactive par defaut (POKECOOP_GTI=1).  Dans ce jeu, rien
// des modes de la 6e et 7e generation ne tourne ; seulement le meme plan d'etage dans un salon.
struct GtiState {
    bool checked = false;
    bool on = false;            // POKECOOP_GTI et le bon titre
    u32 labSeed = 0;            // POKECOOP_GTI_SEED : graine imposee (labo), meme hors salon
    u32 shared = 0;             // la graine en vigueur
    bool link = false;
    PmdGti::SeedPatch patch;
    bool smd = false;           // Mega (pmd_smd.h) : POKECOOP_SMD, POKECOOP_SMD_SEED, son propre talon
    PmdSmd::SeedPatch patchSmd;
    PmdGti::KoShare ko;         // K.O. et experience partages dans les donjons
    u32 koFrame = 0;
    u32 roomSeed = 0;           // la graine de l'hote, tiree une fois pour toute la session (Mega et Portes)
    u32 entries = 0;            // les donjons finis ou recommences par l'hote : une nouvelle graine a chaque fois
    u32 goneFrames = 0;         // images de suite sans donjon
    bool wasIn = false;
    s32 lastFloor = -1;
    u32 lastDungeon = 0;
};
GtiState gti;

// The joiner's banner for a code the relay does not know (CoopNotice.h), over whatever else is drawn.
void NoticeFrame() {
    if (!CoopNotice::wrongCode().load() || st.pixels.empty()) {
        return;
    }
    if (!st.hasPixels) {
        std::fill(st.pixels.begin(), st.pixels.end(), 0);
    }
    CoopNotice::draw(kOverlayWidth, kOverlayHeight, [](int x, int y, u8 r, u8 g, u8 b) {
        st.pixels[y * kOverlayWidth + x] = Rgba(r, g, b);
    });
    st.hasPixels = true;
}

bool GtiFrame(Core::System& system) {
    if (!gti.checked) {
        u64 title = 0;
        if (system.GetAppLoader().ReadProgramId(title) != Loader::ResultStatus::Success) {
            return false;
        }
        gti.checked = true;
        gti.smd = title == PmdSmd::kTitle;
        const char* v = getenv(gti.smd ? "POKECOOP_SMD" : "POKECOOP_GTI");
        gti.on = IsPmdTitle(title) && v && *v && strcmp(v, "0") != 0;
        gGtiOn = gti.on;
        if (const char* s = getenv(gti.smd ? "POKECOOP_SMD_SEED" : "POKECOOP_GTI_SEED"); s && *s) {
            gti.labSeed = u32(strtoul(s, nullptr, 16));
        }
    }
    if (!gti.on) {
        return false;
    }
    auto process = system.Kernel().GetCurrentProcess();
    const bool host = st.mode != "join";
    u32 natural = 0;
    if (process) {
        natural = gti.smd ? PmdSmd::NaturalSeed(system.Memory(), *process) : PmdGti::NaturalSeed(system.Memory(), *process);
    }
    {
        std::lock_guard g(st.lock);
        gti.link = st.linkUp;
        // La graine de base : celle que l'hote tire une fois pour la session et annonce (VU au labo le
        // 2026-11-20 : sa graine naturelle changeait a chaque entree, l'ordre d'entree comptait).
        (void)natural;
        if (host) {
            while (!gti.roomSeed) {
                gti.roomSeed = PmdGti::SharedFromNatural(u32(std::random_device{}()) ^ u32(NowMs()));
            }
            st.gtiSeedOut = gti.roomSeed;
        }
        const u32 base = host ? gti.roomSeed : st.gtiSeedIn;
        // Une nouvelle graine a chaque nouvelle entree dans un donjon, pour chacun : chaque joueur compte
        // ses entrees (le donjon disparait 60 images de suite, ou, dans le donjon, l'etage redescend ou le
        // n° change : le raccourci du labo) et annonce son compte ; tous utilisent le plus grand compte
        // connu.  Deux joueurs qui sortent ensemble ont le meme compte (meme graine a l'entree suivante),
        // un joueur qui refait un donjon seul le fait monter et tout le monde passe a la graine suivante.
        // L'evenement a lieu a la sortie, bien avant la creation du 1F suivant.
        {
            u32 d = 0, id = 0;
            s32 floor = -1;
            if (process) {
                auto& mem = system.Memory();
                d = gti.smd ? PmdSmd::DungeonObject(mem, *process) : PmdGti::DungeonObject(mem, *process);
                if (d) {
                    id = mem.Read8(d + PmdGti::kOffDungeonId);
                    floor = s32(mem.Read32(d + (gti.smd ? PmdSmd::kOffFloor : PmdGti::kOffFloor)));
                }
            }
            bool event = false;
            if (d) {
                gti.goneFrames = 0;
                if (gti.wasIn && (floor < gti.lastFloor || id != gti.lastDungeon)) {
                    event = true;   // retour a l'etage 0 ou autre donjon sans etre sorti
                }
                gti.wasIn = true;
                gti.lastFloor = floor;
                gti.lastDungeon = id;
            } else if (gti.wasIn && ++gti.goneFrames >= 60) {
                gti.wasIn = false;   // sorti du donjon (60 images de suite, pas une lecture manquee)
                event = true;
            }
            if (event) {
                gti.entries++;
                st.gtiCountOut = gti.entries;
                st.gtiCountSent = {};   // annonce tout de suite
            }
        }
        const u32 count = std::max(gti.entries, st.gtiCountIn);
        const u32 mixed = base + count * 0x9E3779B9u;
        gti.shared = base ? PmdGti::SharedFromNatural(mixed ? mixed : 1u) : 0;
    }
    if (gti.labSeed) {
        gti.shared = gti.labSeed;
    }
    if (gti.smd) {
        gti.patchSmd.Apply(system, gti.shared, gti.labSeed || (st.online && gti.link));
    } else {
        gti.patch.Apply(system, gti.shared, gti.labSeed || (st.online && gti.link));
    }
    // K.O. et experience partages : chaque jeu garde ses tours, seul l'etat des ennemis voyage.
    if (process && st.online && gti.link) {
        auto& memory = system.Memory();
        PmdGti::HeroPlace place;
        const bool inDungeon = gti.smd ? PmdSmd::HeroPosition(memory, *process, place) : PmdGti::HeroPosition(memory, *process, place);
        const PmdGti::KoLayout& layout = gti.smd ? PmdSmd::kKoSmd : PmdGti::kKoGti;
        std::deque<PmdGti::KoShare::Event> in;
        {
            std::lock_guard g(st.lock);
            in.swap(st.koIn);
        }
        if (inDungeon && place.unit0) {
            for (const PmdGti::KoShare::Event& e : in) {
                gti.ko.Apply(memory, *process, place.unit0, place.zone, layout, e);
            }
            std::vector<PmdGti::KoShare::Event> mine;
            gti.ko.Scan(memory, *process, place.unit0, place.zone, layout, ++gti.koFrame, mine);
            if (!mine.empty()) {
                std::lock_guard g(st.lock);
                for (const auto& e : mine) {
                    if (st.koOut.size() < 64) {
                        st.koOut.push_back(e);
                    }
                }
            }
        }
    }
    // L'ami affiche : le chemin de la 6e generation (CoopFrame, IsHeroDraw, MoveToPartner).
    if (!st.ghosts.empty() || st.online) {
        CoopFrame(system);
    } else {
        st.hasPixels = false;
    }
    NoticeFrame();
    return true;
}

void FrameUpdate(Core::System& system) {
    if (!st.checked) {
        CheckEnvironment();
    }
    if (GtiFrame(system)) {
        return;
    }
    bool coopShown = false;
    if (!st.ghosts.empty() || st.online) {
        CoopFrame(system);
        coopShown = st.hasPixels;
    } else {
        st.hasPixels = false;
    }
    if (st.roulette) {
        RouletteFrame(system, coopShown);
    }
    if (st.nuzlocke) {
        NuzlockeFrame(system, st.hasPixels);
    }
    if (st.online) {
        TradeFrame(system, st.hasPixels);
    }
    NoticeFrame();
}

u32 GameButtons(u32 pad) {
    if (!st.checked) {
        CheckEnvironment();
    }
    rt.realKeys = pad;
    if (st.online && (td.session.isOpen() || lp.isOpen())) {
        return 0;               // the menu between two players, or the L+R panel, has the keys
    }
    if (st.online) {
        if ((pad & 1) && !(td.lastPad & 1) && td.aOpens) {
            td.holdingA = true;
        }
        if (!(pad & 1)) {
            td.holdingA = false;
        }
        td.lastPad = pad;
        if (td.holdingA) {
            pad &= ~1u;
        }
        pad = (pad & ~0x3FFu) | td.session.between(pad & 0x3FF);   // not the key that closed the menu
        pad = (pad & ~0x3FFu) | lp.between(pad & 0x3FF);           // nor L and R while they may open the panel
    }
    if (!st.roulette) {
        return pad;
    }
    if (rt.roulette.isOpen()) {
        return 0;
    }
    // Select is held back while it may be opening the roulette; X and Y go through.
    return (pad & ~0x3FFu) | rt.roulette.between(pad & 0x3FF);
}

bool ModHoldsInput() {
    return (st.roulette && rt.roulette.isOpen()) || (st.online && (td.session.isOpen() || lp.isOpen()));
}

std::string TradeLab(const std::string& line) {
    std::istringstream in(line);
    std::string op;
    in >> op;
    std::vector<CoopTrade::Mon> mons;
    if (!td.game.party(mons)) {
        return op + ": equipe illisible";
    }
    std::string out;
    char buf[300];
    if (op == "stats") {
        for (size_t i = 0; i < mons.size(); i++) {
            const UsumGame::Slot& s = td.game.mons.slots[i];
            const uint8_t* p = UsumTrade::Personal(&td.game, UsumPk7::Species(s.plain), u8(s.plain[0x1D] >> 3));
            if (!p) {
                out += "stats " + std::to_string(i) + ": pas de table\n";
                continue;
            }
            u16 st[6];
            UsumPk7::Stats(s.plain, p, st);
            bool same = true;
            int at = snprintf(buf, sizeof(buf), "stats %d espece=%u niv=%u table=%08X :", int(i), unsigned(UsumPk7::Species(s.plain)),
                              unsigned(UsumPk7::Level(s.plain)), unsigned(td.game.personalAt));
            for (int k = 0; k < 6; k++) {
                const u16 real = UsumPk7::Rd16(s.plain + 0xF2 + 2 * k);
                at += snprintf(buf + at, sizeof(buf) - size_t(at), " %u/%u", unsigned(real), unsigned(st[k]));
                same = same && real == st[k];
            }
            out += std::string(buf) + (same ? " IDENTIQUES\n" : " DIFFERENTES\n");
        }
        return out;
    }
    if (op == "receive") {
        int slot = 0, species = 0, item = -1, named = 0;
        in >> slot >> species >> item >> named;
        if (slot < 0 || slot >= int(mons.size())) {
            return "receive: pas de place";
        }
        u8 d[UsumPk7::kPartySize];
        memcpy(d, td.game.mons.slots[size_t(slot)].plain, sizeof(d));
        UsumPk7::Wr16(d + 0x08, u16(species));
        if (item >= 0) {
            UsumPk7::Wr16(d + 0x0A, u16(item));
        }
        if (named) {   // as one never nicknamed
            UsumPk7::Wr32(d + 0x74, UsumPk7::Rd32(d + 0x74) & 0x7FFFFFFFu);
        }
        UsumPk7::Wr16(d + 6, UsumPk7::Checksum(d));
        UsumPk7::Encrypt(d);
        const bool ok = td.game.give(slot, std::vector<uint8_t>(d, d + sizeof(d)));
        snprintf(buf, sizeof(buf), "receive %s evolue=\"%s\" table=%08X", ok ? "ok" : "refuse", td.game.evolved().c_str(), unsigned(td.game.personalAt));
        return buf;
    }
    // What the news watch sees; and what the game would do, to test it: own <species> marks it
    // caught in the Pokedex, morph <slot> <species> [egg] changes a party Pokemon keeping its
    // encryption constant (an evolution, an egg hatching), stamp <1-4> gives a grand trial.
    Core::System* system = td.game.mons.system;
    if (op == "news") {
        snprintf(buf, sizeof(buf), "news pokedex=%08X pret=%d attente=%d misc=%08X", unsigned(td.news.zukan), int(td.news.ready), td.news.waiting(),
                 unsigned(rt.money.misc));
        return buf;
    }
    if (op == "dex" && system && td.news.zukan) {
        // dex <species>: its flags, as PKHeX reads them
        int species = 0;
        in >> species;
        if (species < 1 || species > UsumPk7::kMaxSpecies) {
            return "dex: espece invalide";
        }
        auto& memory = system->Memory();
        const auto get = [&](u32 ofs, u32 bit) { return int((memory.Read8(td.news.zukan + ofs + bit / 8) >> (bit % 8)) & 1); };
        const u32 bit = u32(species - 1);
        std::string out = "dex " + std::to_string(species) + " attrape=" + std::to_string(get(kCaughtInZukan, bit)) + " vu=";
        for (u32 r = 0; r < 4; r++) out += std::to_string(get(kSeenInZukan + r * kSeenSize, bit));
        out += " montre=";
        for (u32 r = 0; r < 4; r++) out += std::to_string(get(kSeenInZukan + (r + 4) * kSeenSize, bit));
        out += " langues=";
        for (u32 l = 0; l < 9; l++) out += std::to_string(get(kLanguagesInZukan, bit * 9 + l));
        return out;
    }
    if (op == "own" && system && td.news.zukan) {
        int species = 0;
        in >> species;
        if (species < 1 || species > UsumPk7::kMaxSpecies) {
            return "own: espece invalide";
        }
        const u32 at = td.news.zukan + kCaughtInZukan + u32(species - 1) / 8;
        system->Memory().Write8(at, u8(system->Memory().Read8(at) | (1u << ((species - 1) % 8))));
        return "own ok " + std::to_string(species);
    }
    if (op == "morph") {
        int slot = 0, species = 0, egg = 0;
        in >> slot >> species >> egg;
        if (slot < 0 || slot >= int(mons.size())) {
            return "morph: pas de place";
        }
        u8 d[UsumPk7::kPartySize];
        memcpy(d, td.game.mons.slots[size_t(slot)].plain, sizeof(d));
        UsumPk7::Wr16(d + 0x08, u16(species));
        UsumPk7::Wr32(d + 0x74, (UsumPk7::Rd32(d + 0x74) & ~(1u << 30)) | (egg ? 1u << 30 : 0));
        UsumPk7::Wr16(d + 6, UsumPk7::Checksum(d));
        UsumPk7::Encrypt(d);
        return td.game.mons.replace(slot, d) ? "morph ok" : "morph refuse";
    }
    if (op == "stamp" && system && rt.money.misc) {
        int k = 0;
        in >> k;
        if (k < 1 || k > 4) {
            return "stamp: 1 a 4";
        }
        const u32 at = rt.money.misc + kStampsInMisc;
        system->Memory().Write32(at, system->Memory().Read32(at) | (1u << (4 + k)));
        return "stamp ok " + std::to_string(k);
    }
    return op + ": inconnu";
}

std::string TradeDebug() {
    std::string s = td.session.debug();
    char line[200];
    snprintf(line, sizeof(line), " libre=%d devant=%d champ=%d menu=%d cap=%.2f moi=%.0f,%.0f zone=%u", td.game.free(), td.game.facing(), st.field,
             td.game.menuGuess, st.ownYaw, st.ownX, st.ownZ, st.ownZone);
    s += line;
    for (int seat = 0; seat < kSeats; seat++) {
        if (gEmotes[seat]) {
            s += " bulle_de_" + std::to_string(seat) + "=" + CoopTrade::Session::emoteName(gEmotes[seat]);
        }
    }
    std::vector<CoopTrade::Mon> mons;
    if (!td.game.party(mons)) {
        s += "\nequipe illisible";
    }
    for (size_t i = 0; i < mons.size(); i++) {
        snprintf(line, sizeof(line), "\n%d: %s N.%d%s%s ec=%02X%02X%02X%02X", int(i), mons[i].name.c_str(), mons[i].level, mons[i].egg ? " oeuf" : "",
                 mons[i].fit ? "" : " K.O.", mons[i].data[3], mons[i].data[2], mons[i].data[1], mons[i].data[0]);
        s += line;
    }
    return s;
}

std::string RouletteDebug() {
    u32 money = 0;
    const bool known = rt.money.read(money);
    char line[160];
    snprintf(line, sizeof(line), " misc=%08X argent=%s%u", rt.money.misc, known ? "" : "?", money);
    return rt.roulette.debug() + line;
}

void RouletteForce(int number) {
    rt.roulette.forceNext(number);
}

std::string GtiDebug() {
    auto& system = Core::System::GetInstance();
    if (gti.smd) {
        return PmdSmd::Describe(system, gti.patchSmd, gti.shared, gti.link, st.mode != "join");
    }
    return PmdGti::Describe(system, gti.patch, gti.shared, gti.link, st.mode != "join");
}

std::string NuzlockeDebug() {
    std::string s = nz.engine.debug();
    char line[200];
    snprintf(line, sizeof(line), " | misc=%08X equipe=%08X nombre=%d badges=%d ecritures=%d refus=%d", nz.game.misc, nz.game.partyAt,
             nz.game.count, nz.game.misc ? nz.game.badges() : -1, nz.game.writes, nz.game.refused);
    s += line;
    for (int i = 0; nz.game.partyAt && i < nz.game.count && i < 6; i++) {
        const auto& slot = nz.game.slots[i];
        const u8* d = slot.plain;
        const char* form = slot.form == UsumPk7::Form::Encrypted ? "chiffre" : slot.form == UsumPk7::Form::Plain ? "clair" : "illisible";
        snprintf(line, sizeof(line), "\n%d: %s espece=%u lieu=%u oeuf=%d niveau=%u pv=%u/%u exp=%u ec=%08X pid=%08X mort=%d", i, form,
                 UsumPk7::Species(d), UsumPk7::MetLocation(d), UsumPk7::IsEgg(d), UsumPk7::Level(d), UsumPk7::Hp(d),
                 UsumPk7::MaxHp(d), UsumPk7::Exp(d), UsumPk7::EncryptionConstant(d), UsumPk7::Pid(d),
                 nz.engine.isDead(u64(UsumPk7::Pid(d)) | (u64(UsumPk7::EncryptionConstant(d)) << 32)));
        s += line;
    }
    return s;
}

const u32* OverlayPixels() {
    return st.hasPixels ? st.pixels.data() : nullptr;
}

} // namespace UsumCoop
