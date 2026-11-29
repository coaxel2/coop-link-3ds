// Co-op for Pokemon Ultra Sun and Ultra Moon: each player plays their own game and sees the
// others on the map (up to 8 players), like the melonDS mod for Black 2.  Only reads the
// game's memory.
//
// POKECOOP_3DS_MODE=host|join, POKECOOP_3DS_CODE=<room>, POKECOOP_3DS_CODEFILE=<file where
// the host publishes its code>, POKECOOP_3DS_NAME=<name>; USUM_GHOST=dx,dz[;dx,dz...] draws
// fake players next to the player (test lab).
#pragma once

#include <string>
#include <vector>

#include "common/common_types.h"

namespace Core {
class System;
}
namespace Pica {
struct Uniforms;
}

namespace UsumModel {
struct Model;
struct Part;
struct Draw;
} // namespace UsumModel

namespace UsumCoop {

constexpr int kOverlayWidth = 400;
constexpr int kOverlayHeight = 240;

// Every emulated frame, from the emulation thread.
void FrameUpdate(Core::System& system);

// At each draw of the game: the field's camera is in the vertex shader's uniforms.
bool WantsDraws();
void OnDraw(const Pica::Uniforms& uniforms);

// Up to 8 players in a room: the others are numbered 0 to 7 (their seat; the player's own stays empty).
constexpr int kMaxPartners = 8;

// A draw of the player's own model (its bones around the player, in front of the camera)?
// meshKey tells the vertex data apart (one value per part of a model).
bool IsHeroDraw(const Pica::Uniforms& uniforms, u32 meshKey, u32 vertices);
// Rewrites the bones for that other player's place and pose; false when nothing is to be drawn
// for them (not there, not close, or a part they do not show now).
bool MoveToPartner(int partner, Pica::Uniforms& uniforms);

// The real model (usum_model.h): this player's hero recorded part by part, sent to the others,
// who draw it with this player's pose (pica_core.cpp: CaptureHeroPart, DrawModelPart).
// Recorded and drawn in this game (Ultra Sun, Ultra Moon, Sun, Moon; the 6th generation only with
// USUM_REAL_MODEL=1 until tested there).
bool RealModel();
// The part drawn with this signature: its number (what the pose names it by), -1 when not recorded yet.
int HeroPartId(u32 signature);
UsumModel::Model& LocalModel();
// A part just recorded (its blocks already in LocalModel()): its number, the one of the same part
// recorded before when it shows the same (the hero loaded again in another room).
int AddHeroPart(UsumModel::Part&& part, u32 signature);
// The hero's draw being made is that part: its number goes with the pose.
void TagHeroPart(int part);
// That other player's own hero, when their whole model is here for their pose: their parts to draw
// now (all of them, at the first draw of this player's hero in the frame, none after).  False
// otherwise: they are drawn the old way (this player's hero moved there), never left out.
bool PartnerModelDraws(int partner, const Pica::Uniforms& uniforms, std::vector<UsumModel::Draw>& draws);
// Test lab: the model's state, both ways.
std::string ModelDebug();

// RGBA image over the top screen, null when there is nothing to show.
const u32* OverlayPixels();

// The roulette mod (POKECOOP_MODS=roulette): held Select opens it on the top screen.
// From the HID update: the buttons the game gets (PadState bits, circle directions included).
u32 GameButtons(u32 pad);
// While it is open, the circle pad and the touch screen are kept from the game too.
bool ModHoldsInput();
// Test lab.
std::string RouletteDebug();
void RouletteForce(int number);

// The Soul Link and level cap mods (POKECOOP_MODS=soullink, plafond, see CoopNuzlocke.h).
// Test lab: the rules' state and the party as decoded.
std::string NuzlockeDebug();

// Les Portes de l'Infini (pmd_gti.h) : l'etat du meme plan d'etage, pour le labo (commande gti).
std::string GtiDebug();

// The menu between two players (CoopTrade.h), in a room: A in front of another player.
// Test lab: its state, who is ahead, the party.
std::string TradeDebug();
// Test lab: "stats" (each party Pokemon's stats as the mod computes them, against the game's
// own) and "receive <slot> <species> [item] [named]" (that Pokemon made into another species and
// given back as if received in a trade: the trade evolutions).
std::string TradeLab(const std::string& line);

} // namespace UsumCoop
