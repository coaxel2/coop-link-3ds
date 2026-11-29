// Test lab of the co-op mod, inert without the AZAHAR_LAB variable: commands in
// <dir>/cmd.txt ("id N", then one per line), results in <dir>/out.txt, like melonDS's B2Lab.
#pragma once

#include "common/common_types.h"

namespace Core {
class System;
}
namespace Pica {
struct Uniforms;
}

namespace UsumLab {

bool Enabled();

// Every emulated frame, from the emulation thread.
void FrameUpdate(Core::System& system);

// Forced input, read by HID at each pad update.
u32 ForcedPad();                                     // bits of PadState
bool ForcedCircle(s16& x, s16& y);                   // true when the stick is forced, in HID units
bool ForcedTouch(u16& x, u16& y);

// At each draw while a capture is asked for.
bool CapturingDraws();
void Note(const char* text);                         // one line in the capture
// The vertex shader of a draw the lab asked for ("vsdump"): program, swizzles, entry point.
bool WantsProgram();
u32 DrawIndex();                                     // of the next draw in the capture
void OnProgram(const u32* code, const u32* swizzle, u32 entry, u32 drawIndex);
void OnDraw(const Pica::Uniforms& uniforms);
void OnDrawInfo(u32 color, u32 depth, u32 width, u32 height, u32 scissor, u32 depthTest, u32 depthFunc, u32 depthWrite, u32 stencil, u32 cull, u32 vertices);

// One line per draw of the next frame, and draws left out by index (to find which one breaks an image).
bool TracingDraws();
void TraceDraw(const char* line);
bool SkipThisDraw();

} // namespace UsumLab
