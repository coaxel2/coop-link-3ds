// The real model of another player ("le vrai modèle").
//
// Each player records, once, every draw of their own hero as the PICA saw it: the registers, the
// vertex shader's uniforms, its program, the lighting tables, and the data those draws read
// (vertices, indices, textures).  That record travels to the others (only what they do not have
// yet), who copy the data into emulated memory of their own and draw those parts again, with the
// other player's pose, their own camera and their own lights: each one sees the other's real hero
// (sex, skin, hair, clothes).  Recording: pica_core.cpp (CaptureHeroPart), drawing: DrawModelPart,
// the rest (network, memory, pose): usum_coop.cpp.
#pragma once

#include <array>
#include <cstring>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "common/common_types.h"

namespace UsumModel {

constexpr u32 kRegs = 0x300;          // Pica::RegsInternal::NUM_REGS
constexpr u32 kMagic = 0x324D4855;    // "UHM2"
constexpr int kLoaders = 12;
constexpr int kMaxBones = 24;

// One draw of the hero.
struct Part {
    u32 id = 0;                       // 1 to 250, what the pose names it by (stable across rooms)
    u32 content = 0;                  // what it shows, addresses left out (the same part in another room)
    u32 vertices = 0;                 // num_vertices
    u32 indexed = 0;
    u32 vertexMin = 0;                // the vertex range the draw reads
    std::array<u32, kRegs> regs{};    // the sender's registers, its own addresses inside
    std::array<float, 96 * 4> f{};    // float uniforms
    std::array<u8, 16> b{};
    std::array<u8, 16> i{};
    std::array<float, 16 * 4> defaults{};  // the fixed vertex attributes
    s32 index = -1;                   // blocks of the model, -1 for none
    std::array<s32, kLoaders> loaders{};
    std::array<s32, 3> textures{};
    s32 lut = -1;                     // the 24 lighting tables
    s32 program = -1;                 // program code then swizzle data, 4096 words each
    Part() {
        loaders.fill(-1);
        textures.fill(-1);
    }
};

struct Model {
    std::vector<Part> parts;
    std::vector<std::vector<u8>> blocks;
    std::vector<u64> hashes;          // of each block, to share them between parts and messages
    std::vector<u8> restPose;         // a pose of the sender (EncodePose), for the lab's ghost
    // Where the receiver put each block (physical addresses), once installed.
    std::vector<u32> where;
};

inline u64 Hash(const u8* data, size_t size) {
    u64 h = 1469598103934665603ULL;
    for (size_t k = 0; k < size; k++) {
        h = (h ^ data[k]) * 1099511628211ULL;
    }
    return h ^ size;
}

// The block's number in the model, added when new.
inline s32 AddBlock(Model& m, const u8* data, size_t size) {
    const u64 h = Hash(data, size);
    for (size_t k = 0; k < m.blocks.size(); k++) {
        if (m.hashes[k] == h && m.blocks[k].size() == size) {
            return s32(k);
        }
    }
    m.blocks.emplace_back(data, data + size);
    m.hashes.push_back(h);
    return s32(m.blocks.size() - 1);
}

// The blocks a part uses.
template <typename F>
void ForEachBlock(const Part& p, F&& f) {
    f(p.index);
    for (s32 b : p.loaders) {
        f(b);
    }
    for (s32 b : p.textures) {
        f(b);
    }
    f(p.lut);
    f(p.program);
}

// The same model without the blocks no part uses any more.
inline Model Compact(const Model& m) {
    Model r;
    r.restPose = m.restPose;
    std::vector<s32> remap(m.blocks.size(), -1);
    for (const Part& p : m.parts) {
        Part q = p;
        const auto move = [&](s32& b) {
            if (b < 0 || b >= s32(m.blocks.size())) {
                b = -1;
                return;
            }
            if (remap[b] < 0) {
                remap[b] = s32(r.blocks.size());
                r.blocks.push_back(m.blocks[b]);
                r.hashes.push_back(m.hashes[b]);
            }
            b = remap[b];
        };
        move(q.index);
        for (s32& b : q.loaders) {
            move(b);
        }
        for (s32& b : q.textures) {
            move(b);
        }
        move(q.lut);
        move(q.program);
        r.parts.push_back(q);
    }
    return r;
}

// What the part shows: its data, its registers and its uniforms, without the addresses (they
// change when the game loads the hero again in another room) and without the pose.
inline u32 ContentOf(const Model& m, const Part& p) {
    u64 h = 1469598103934665603ULL;
    const auto mix = [&h](u64 v) { h = (h ^ v) * 1099511628211ULL; };
    mix(p.vertices);
    mix(p.indexed);
    ForEachBlock(p, [&](s32 b) { mix(b >= 0 ? m.hashes[b] : 0); });
    for (u32 k = 0; k < kRegs; k++) {
        // Addresses, the frame's buffers, the scene's lights, what only the command lists use.
        const bool skip = (k >= 0x200 && k < 0x22B) || k == 0x85 || k == 0x95 || k == 0x9D || k < 0x40 ||
                          (k >= 0x110 && k < 0x1C2) || (k >= 0x232 && k < 0x246) || (k >= 0x280 && k < 0x2B0) ||
                          (k >= 0x2C0 && k < 0x2E0);
        if (!skip) {
            mix(p.regs[k]);
        }
    }
    return u32(h ^ (h >> 32));
}

inline void Put(std::vector<u8>& out, const void* data, size_t size) {
    const u8* p = static_cast<const u8*>(data);
    out.insert(out.end(), p, p + size);
}

inline void PutU32(std::vector<u8>& out, u32 v) {
    Put(out, &v, 4);
}

// Little-endian hosts only (the Mac, Windows and Linux builds).  Blocks whose hash is in `known`
// (the others received them already) travel as their hash alone.
inline std::vector<u8> Serialize(const Model& m, const std::set<u64>* known = nullptr) {
    std::vector<u8> out;
    PutU32(out, kMagic);
    PutU32(out, u32(m.parts.size()));
    PutU32(out, u32(m.blocks.size()));
    PutU32(out, u32(m.restPose.size()));
    Put(out, m.restPose.data(), m.restPose.size());
    for (size_t k = 0; k < m.blocks.size(); k++) {
        const bool skip = known && known->count(m.hashes[k]);
        PutU32(out, u32(m.blocks[k].size()) | (skip ? 0x80000000u : 0));
        Put(out, &m.hashes[k], 8);
        if (!skip) {
            Put(out, m.blocks[k].data(), m.blocks[k].size());
        }
    }
    for (const Part& p : m.parts) {
        PutU32(out, p.id);
        PutU32(out, p.content);
        PutU32(out, p.vertices);
        PutU32(out, p.indexed);
        PutU32(out, p.vertexMin);
        Put(out, p.regs.data(), sizeof(p.regs));
        Put(out, p.f.data(), sizeof(p.f));
        Put(out, p.b.data(), sizeof(p.b));
        Put(out, p.i.data(), sizeof(p.i));
        Put(out, p.defaults.data(), sizeof(p.defaults));
        Put(out, &p.index, 4);
        Put(out, p.loaders.data(), sizeof(p.loaders));
        Put(out, p.textures.data(), sizeof(p.textures));
        Put(out, &p.lut, 4);
        Put(out, &p.program, 4);
    }
    return out;
}

// `cached` gives a block already received by its hash (null: unknown, then `missing` is set and
// the model is refused).
inline bool Deserialize(const std::vector<u8>& in, Model& m,
                        const std::function<const std::vector<u8>*(u64)>& cached = nullptr,
                        bool* missing = nullptr) {
    size_t at = 0;
    const auto get = [&](void* dst, size_t size) {
        if (at + size > in.size()) {
            return false;
        }
        std::memcpy(dst, in.data() + at, size);
        at += size;
        return true;
    };
    u32 magic = 0, parts = 0, blocks = 0, pose = 0;
    if (!get(&magic, 4) || magic != kMagic || !get(&parts, 4) || !get(&blocks, 4) || !get(&pose, 4) ||
        parts > 250 || blocks > 2048 || pose > 65536) {
        return false;
    }
    Model r;
    r.restPose.resize(pose);
    if (!get(r.restPose.data(), pose)) {
        return false;
    }
    for (u32 k = 0; k < blocks; k++) {
        u32 size = 0;
        u64 hash = 0;
        if (!get(&size, 4) || !get(&hash, 8)) {
            return false;
        }
        const bool skipped = (size & 0x80000000u) != 0;
        size &= 0x7FFFFFFFu;
        if (size > (4u << 20)) {
            return false;
        }
        std::vector<u8> b;
        if (skipped) {
            const std::vector<u8>* have = cached ? cached(hash) : nullptr;
            if (!have || have->size() != size) {
                if (missing) {
                    *missing = true;
                }
                return false;
            }
            b = *have;
        } else {
            b.resize(size);
            if (!get(b.data(), size) || Hash(b.data(), b.size()) != hash) {
                return false;
            }
        }
        r.hashes.push_back(hash);
        r.blocks.push_back(std::move(b));
    }
    for (u32 k = 0; k < parts; k++) {
        Part p;
        if (!get(&p.id, 4) || !get(&p.content, 4) || !get(&p.vertices, 4) || !get(&p.indexed, 4) ||
            !get(&p.vertexMin, 4) || !get(p.regs.data(), sizeof(p.regs)) || !get(p.f.data(), sizeof(p.f)) ||
            !get(p.b.data(), sizeof(p.b)) || !get(p.i.data(), sizeof(p.i)) ||
            !get(p.defaults.data(), sizeof(p.defaults)) || !get(&p.index, 4) ||
            !get(p.loaders.data(), sizeof(p.loaders)) || !get(p.textures.data(), sizeof(p.textures)) ||
            !get(&p.lut, 4) || !get(&p.program, 4)) {
            return false;
        }
        bool wrong = p.id == 0 || p.id > 250;
        ForEachBlock(p, [&](s32 b) { wrong = wrong || b < -1 || b >= s32(blocks); });
        if (wrong) {
            return false;
        }
        r.parts.push_back(p);
    }
    m = std::move(r);
    return true;
}

// What the receiver draws for one part of another player, this frame.
struct Draw {
    const Model* model = nullptr;
    const Part* part = nullptr;
    u32 mask = 0;                      // the palette's slots posed
    int firstBone = 10;                // the palette's first row (the game's), 3 rows a bone
    float bones[kMaxBones][3][4] = {};
    std::array<bool, 96> ours{};       // uniform rows kept from the receiver's own draw (camera)
};

} // namespace UsumModel
