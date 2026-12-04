// CoopNotice.h : le bandeau « CODE INCONNU » de l'invité, partagé par les trois mods (melonDS, mGBA, Azahar).
//
// Le relais répond « ERR NOROOM » à un code qu'il ne connaît pas. Un invité qui n'a encore jamais été lié dans cette
// session le dit en jeu (bandeau en bas de l'écran) au lieu de sembler avoir rejoint ; le bandeau part dès que le lien
// se fait. Une fois lié, NOROOM (l'hôte coupé qui revient) reste silencieux : voir wrongCode().
#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>
#include "CoopRoulette.h"

namespace CoopNotice {

// Vrai tant que la première tentative de rejoindre a reçu NOROOM et qu'aucun lien n'a encore eu lieu.
inline std::atomic<bool>& wrongCode() {
    static std::atomic<bool> b{false};
    return b;
}

// Jamais lié dans cette session : seul cas où NOROOM veut dire « code faux » et non « l'hôte revient ».
inline std::atomic<bool>& everLinked() {
    static std::atomic<bool> b{false};
    return b;
}

// Un NOROOM reçu à la connexion (appelé par le fil réseau de l'invité).
inline void roomMissing() {
    if (!everLinked().load()) {
        wrongCode().store(true);
    }
}

// Une nouvelle session (ou la fin de l'ancienne) : on repart de zéro.
inline void reset() {
    everLinked().store(false);
    wrongCode().store(false);
}

// Le lien est fait.
inline void linked() {
    everLinked().store(true);
    wrongCode().store(false);
}

// Attente avant la tentative suivante : plus lente quand le code est faux (le relais compte les codes faux d'une adresse).
inline int retrySeconds(int normal) {
    return wrongCode().load() ? 15 : normal;
}

// Dessine le bandeau en bas d'un écran w x h (put(x, y, r, g, b)), ou rien si le code n'est pas faux.
template <typename Put>
void draw(int w, int h, Put put) {
    if (!wrongCode().load() || w < 100 || h < 48) {
        return;
    }
    const char* lines[2] = {"CODE INCONNU :", "V\002RIFIE LE CODE"};
    const int boxH = 28, y1 = h - 4 - boxH, x1 = 4, bw = w - 8;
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
    fill(x1, y1, bw, boxH, 60, 10, 14);
    fill(x1, y1, bw, 1, 235, 70, 70);
    fill(x1, y1 + boxH - 1, bw, 1, 235, 70, 70);
    fill(x1, y1, 1, boxH, 235, 70, 70);
    fill(x1 + bw - 1, y1, 1, boxH, 235, 70, 70);
    for (int l = 0; l < 2; l++) {
        const int n = int(std::strlen(lines[l]));
        const int x0 = (w - n * 6) / 2, y0 = y1 + 5 + l * 11;
        for (int c = 0; c < n; c++) {
            const uint8_t* rows = CoopRoulette::detail::glyph(lines[l][c]);
            if (!rows) {
                continue;
            }
            for (int row = 0; row < 7; row++) {
                for (int col = 0; col < 5; col++) {
                    if (rows[row] & (0x10 >> col)) {
                        fill(x0 + c * 6 + col, y0 + row, 1, 1, 255, 225, 225);
                    }
                }
            }
        }
    }
}

} // namespace CoopNotice
