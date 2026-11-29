#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "common/settings.h"
#include "core/core.h"
#include "core/hle/kernel/process.h"
#include "core/memory.h"
#include "core/usum_coop.h"
#include "core/usum_lab.h"
#include "core/frontend/framebuffer_layout.h"
#include "video_core/gpu.h"
#include "video_core/pica/shader_setup.h"
#include "video_core/renderer_base.h"

namespace UsumLab {

namespace {

struct Lab {
    bool checked = false;
    bool on = false;
    std::string dir;
    long lastId = 0, curId = 0;
    std::vector<std::string> prog;
    size_t pc = 0;
    std::vector<std::string> out;
    u32 frame = 0;

    u32 pressMask = 0;
    int pressLeft = 0;
    u32 heldMask = 0;
    int releaseLeft = 0;
    int waitLeft = 0;
    int touchLeft = 0;
    u16 touchX = 0, touchY = 0;
    bool circleOn = false;
    bool circleAsync = false;   // "stick": the program goes on while the stick is held
    s16 circleX = 0, circleY = 0;
    int circleLeft = 0;

    FILE* drawFile = nullptr;
    int drawFrames = 0;
    u32 drawIndex = 0;
    int wantProgramDraw = -1;
    std::string programFile;

    FILE* traceFile = nullptr;
    int traceFrames = 0;
    int skipFrom = -1, skipTo = -1;
    int drawCount = 0;
};
Lab lab;

std::string path(const std::string& file) {
    return lab.dir + "/" + file;
}

int keyBit(const std::string& k) {
    static const std::map<std::string, int> names = {
        {"A", 0},    {"B", 1},    {"SELECT", 2}, {"START", 3}, {"RIGHT", 4}, {"LEFT", 5},
        {"UP", 6},   {"DOWN", 7}, {"R", 8},      {"L", 9},     {"X", 10},    {"Y", 11},
    };
    const auto it = names.find(k);
    return it == names.end() ? -1 : it->second;
}

void finish(const char* status) {
    std::ostringstream s;
    s << "id " << lab.curId << " " << status << " frame=" << lab.frame << "\n";
    for (const std::string& l : lab.out) {
        s << l << "\n";
    }
    const std::string tmp = path("out.txt.tmp");
    if (FILE* f = fopen(tmp.c_str(), "wb")) {
        const std::string text = s.str();
        fwrite(text.data(), 1, text.size(), f);
        fclose(f);
        remove(path("out.txt").c_str());
        rename(tmp.c_str(), path("out.txt").c_str());
    }
    lab.out.clear();
    lab.prog.clear();
    lab.pc = 0;
}

void poll() {
    std::ifstream in(path("cmd.txt"), std::ios::binary);
    if (!in) {
        return;
    }
    std::string line;
    long id = 0;
    if (!std::getline(in, line) || sscanf(line.c_str(), "id %ld", &id) != 1 || id <= lab.lastId) {
        return;
    }
    lab.lastId = lab.curId = id;
    lab.prog.clear();
    lab.pc = 0;
    lab.out.clear();
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }
        if (!line.empty() && line[0] != '#') {
            lab.prog.push_back(line);
        }
    }
}

void step(Core::System& system) {
    while (lab.pc < lab.prog.size()) {
        if (lab.pressLeft || lab.waitLeft || lab.touchLeft || (lab.circleLeft && !lab.circleAsync)) {
            return;
        }
        std::istringstream cmd(lab.prog[lab.pc++]);
        std::string op;
        cmd >> op;
        auto* process = system.Kernel().GetCurrentProcess().get();
        if (op == "press" || op == "hold") {
            std::string keys, k;
            int n = 1;
            cmd >> keys >> n;
            std::stringstream ks(keys);
            u32 mask = 0;
            while (std::getline(ks, k, ',')) {
                const int b = keyBit(k);
                if (b < 0) {
                    lab.out.push_back("touche inconnue " + k);
                    finish("error");
                    return;
                }
                mask |= 1u << b;
            }
            if (op == "hold") {
                lab.heldMask = mask;
            } else {
                lab.pressMask = mask;
                lab.pressLeft = n;
            }
        } else if (op == "release") {
            lab.heldMask = 0;
        } else if (op == "wait") {
            cmd >> lab.waitLeft;
        } else if (op == "touch") {
            cmd >> lab.touchX >> lab.touchY >> lab.touchLeft;
        } else if (op == "circle" || op == "stick") {
            // circle <x> <y> <frames> : -156..156 ; stick does not wait for the end
            int x = 0, y = 0;
            cmd >> x >> y >> lab.circleLeft;
            lab.circleAsync = op == "stick";
            lab.circleOn = true;
            lab.circleX = s16(x);
            lab.circleY = s16(y);
        } else if (op == "save" || op == "load") {
            u32 slot = 1;
            cmd >> slot;
            system.SendSignal(op == "save" ? Core::System::Signal::Save : Core::System::Signal::Load, slot);
            lab.waitLeft = 30;
        } else if (op == "fast") {
            std::string v;
            cmd >> v;
            Settings::values.frame_limit.SetValue(v == "on" ? 0.0 : 100.0);
        } else if (op == "dump") {
            // dump <addr hex> <len hex> <file>
            std::string file;
            u32 addr = 0, len = 0;
            cmd >> std::hex >> addr >> len >> std::dec >> file;
            if (FILE* f = fopen(path(file).c_str(), "wb")) {
                std::vector<u8> page(0x1000);
                u32 written = 0;
                for (u32 a = addr; a < addr + len; a += 0x1000) {
                    if (process && system.Memory().IsValidVirtualAddress(*process, a)) {
                        system.Memory().ReadBlock(*process, a, page.data(), page.size());
                        written += 0x1000;
                    } else {
                        std::fill(page.begin(), page.end(), u8(0));
                    }
                    fwrite(page.data(), 1, page.size(), f);
                }
                fclose(f);
                lab.out.push_back("dump " + file + " lisible=" + std::to_string(written));
            }
        } else if (op == "peekf") {
            // peekf <addr hex> <count>
            u32 addr = 0;
            int n = 1;
            cmd >> std::hex >> addr >> std::dec >> n;
            std::ostringstream s;
            for (int i = 0; process && i < n; i++) {
                const u32 a = addr + i * 4;
                if (!system.Memory().IsValidVirtualAddress(*process, a)) {
                    s << "? ";
                    continue;
                }
                const u32 v = system.Memory().Read32(a);
                float fv;
                memcpy(&fv, &v, 4);
                s << fv << " ";
            }
            lab.out.push_back(s.str());
        } else if (op == "draws") {
            // draws <frames> <file> : every draw's vertex shader uniforms
            std::string file;
            cmd >> lab.drawFrames >> file;
            lab.drawFile = fopen(path(file).c_str(), "w");
            lab.drawIndex = 0;
        } else if (op == "vsdump") {
            // vsdump <draw index in the current capture> <file>
            cmd >> lab.wantProgramDraw >> lab.programFile;
        } else if (op == "shot") {
            // shot <file.tga> : the two screens as the renderer draws them, whatever the backend
            std::string file;
            cmd >> file;
            const Layout::FramebufferLayout layout = Layout::FrameLayoutFromResolutionScale(1);
            static std::vector<u8> pixels;
            pixels.resize(layout.width * layout.height * 4);
            const std::string target = path(file);
            const u16 w = u16(layout.width), h = u16(layout.height);
            system.GPU().Renderer().RequestScreenshot(
                pixels.data(),
                [target, w, h](bool flipped) {
                    if (FILE* f = fopen(target.c_str(), "wb")) {
                        const u8 header[18] = {0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                               u8(w), u8(w >> 8), u8(h), u8(h >> 8), 32,
                                               u8(flipped ? 0x08 : 0x28)};
                        fwrite(header, 1, sizeof(header), f);
                        fwrite(pixels.data(), 1, pixels.size(), f);
                        fclose(f);
                    }
                },
                layout);
            lab.waitLeft = 3;
        } else if (op == "trace") {
            // trace <file> : every draw's state during one frame
            std::string file;
            cmd >> file;
            lab.traceFile = fopen(path(file).c_str(), "w");
            lab.traceFrames = 2;
        } else if (op == "skip") {
            // skip <from> <to> : leave out those draws of each frame; skip -1 -1 to stop
            cmd >> lab.skipFrom >> lab.skipTo;
        } else if (op == "pokefile") {
            // pokefile <addr hex> <file> : the file's bytes written into the game's memory
            std::string file;
            u32 addr = 0;
            cmd >> std::hex >> addr >> std::dec >> file;
            std::ifstream f(path(file), std::ios::binary);
            std::vector<u8> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (process && !bytes.empty() && system.Memory().IsValidVirtualAddress(*process, addr) &&
                system.Memory().IsValidVirtualAddress(*process, addr + u32(bytes.size()) - 1)) {
                system.Memory().WriteBlock(*process, addr, bytes.data(), bytes.size());
                lab.out.push_back("pokefile " + file + " " + std::to_string(bytes.size()));
            } else {
                lab.out.push_back("pokefile impossible " + file);
            }
        } else if (op == "nuzlocke") {
            lab.out.push_back(UsumCoop::NuzlockeDebug());
        } else if (op == "trade") {
            lab.out.push_back(UsumCoop::TradeDebug());
        } else if (op == "stats" || op == "receive" || op == "news" || op == "dex" || op == "own" || op == "morph" || op == "stamp") {
            std::string rest;
            std::getline(cmd, rest);
            lab.out.push_back(UsumCoop::TradeLab(op + rest));
        } else if (op == "gti") {
            lab.out.push_back(UsumCoop::GtiDebug());
        } else if (op == "model") {
            lab.out.push_back(UsumCoop::ModelDebug());
        } else if (op == "roulette") {
            lab.out.push_back(UsumCoop::RouletteDebug());
        } else if (op == "roulettenext") {
            int n = -1;
            cmd >> n;
            UsumCoop::RouletteForce(n);
        } else if (op == "log") {
            std::string rest;
            std::getline(cmd, rest);
            lab.out.push_back(rest);
        } else {
            lab.out.push_back("commande inconnue " + op);
            finish("error");
            return;
        }
    }
    if (!lab.prog.empty() && lab.pc >= lab.prog.size() && !lab.pressLeft && !lab.waitLeft &&
        !lab.touchLeft && (!lab.circleLeft || lab.circleAsync)) {
        finish("ok");
    }
}

} // namespace

bool Enabled() {
    if (!lab.checked) {
        lab.checked = true;
        if (const char* d = getenv("AZAHAR_LAB")) {
            lab.dir = d;
            lab.on = !lab.dir.empty();
        }
    }
    return lab.on;
}

void FrameUpdate(Core::System& system) {
    if (!Enabled()) {
        return;
    }
    lab.frame++;
    lab.drawCount = 0;
    if (lab.traceFile && --lab.traceFrames == 0) {
        fclose(lab.traceFile);
        lab.traceFile = nullptr;
    }
    if (lab.pressLeft) {
        lab.pressLeft--;
    }
    if (lab.waitLeft) {
        lab.waitLeft--;
    }
    if (lab.touchLeft) {
        lab.touchLeft--;
    }
    if (lab.circleLeft && --lab.circleLeft == 0) {
        lab.circleOn = false;
    }
    if (lab.drawFile && lab.drawFrames > 0 && --lab.drawFrames == 0) {
        fclose(lab.drawFile);
        lab.drawFile = nullptr;
    } else if (lab.drawFile) {
        fprintf(lab.drawFile, "frame\n");
    }
    if (lab.prog.empty() && lab.frame % 10 == 0) {
        poll();
    }
    step(system);
    if (lab.frame % 30 == 0) {
        if (FILE* f = fopen(path("status.txt").c_str(), "w")) {
            fprintf(f, "frame=%u pc=%zu/%zu\n", lab.frame, lab.pc, lab.prog.size());
            fclose(f);
        }
    }
}

bool TracingDraws() {
    return lab.traceFile && lab.traceFrames == 1;
}

void TraceDraw(const char* line) {
    if (TracingDraws()) {
        fprintf(lab.traceFile, "%d %s\n", lab.drawCount, line);
    }
}

bool SkipThisDraw() {
    if (!lab.on) {
        return false;
    }
    const int index = lab.drawCount++;
    return index >= lab.skipFrom && index <= lab.skipTo;
}

u32 ForcedPad() {
    return lab.on ? (lab.pressLeft ? lab.pressMask : 0) | lab.heldMask : 0;
}

bool ForcedCircle(s16& x, s16& y) {
    if (!lab.on || !lab.circleOn) {
        return false;
    }
    x = lab.circleX;
    y = lab.circleY;
    return true;
}

bool ForcedTouch(u16& x, u16& y) {
    if (!lab.on || !lab.touchLeft) {
        return false;
    }
    x = lab.touchX;
    y = lab.touchY;
    return true;
}

void Note(const char* text) {
    if (lab.drawFile) {
        fprintf(lab.drawFile, "note %u %s\n", lab.drawIndex, text);
    }
}

u32 DrawIndex() {
    return lab.drawIndex;
}

bool WantsProgram() {
    return lab.on && lab.wantProgramDraw >= 0;
}

void OnProgram(const u32* code, const u32* swizzle, u32 entry, u32 drawIndex) {
    if (int(drawIndex) != lab.wantProgramDraw) {
        return;
    }
    if (FILE* f = fopen(path(lab.programFile).c_str(), "wb")) {
        fwrite(&entry, 4, 1, f);
        fwrite(code, 4, 4096, f);
        fwrite(swizzle, 4, 4096, f);
        fclose(f);
    }
    lab.wantProgramDraw = -1;
}

bool CapturingDraws() {
    return lab.on && lab.drawFile != nullptr;
}

void OnDrawInfo(u32 color, u32 depth, u32 width, u32 height, u32 scissor, u32 depthTest, u32 depthFunc, u32 depthWrite, u32 stencil, u32 cull, u32 vertices) {
    fprintf(lab.drawFile, "info %u color=%08x depth=%08x %ux%u scissor=%u dt=%u df=%u dw=%u st=%u cull=%u v=%u\n", lab.drawIndex, color, depth, width, height, scissor, depthTest, depthFunc, depthWrite, stencil, cull, vertices);
}

void OnDraw(const Pica::Uniforms& uniforms) {
    fprintf(lab.drawFile, "draw %u", lab.drawIndex++);
    for (int i = 0; i < 96; i++) {
        const auto& v = uniforms.f[i];
        fprintf(lab.drawFile, " %g,%g,%g,%g", v.x.ToFloat32(), v.y.ToFloat32(), v.z.ToFloat32(),
                v.w.ToFloat32());
    }
    fprintf(lab.drawFile, "\n");
}

} // namespace UsumLab
