#pragma once
// Views over the animation system: CAnimBlendAssociation (playing instance), CAnimBlendHierarchy
// (animation data, CAnimManager::ms_aAnimations) and CAnimBlock (one IFP file, ms_aAnimBlocks).
// An animation is identified across games by (IFP block index, index inside the block): both games
// register the same IFP files in the same order, while hierarchy addresses differ.
// DE: the "clump" every function takes is the UE-actor object at entity+0x20 (CEntity::RwObject()); its animation list head
// object is at clump+0x300 (CAnimManager::BlendAnimation 0x140FF09B0 reads `*(clump+0x300)`). An association is linked
// by a node at assoc+8 {next +0, prev +8}; the iteration below walks those nodes.
// Function rows: docs/de/map_ped.tsv (CAnimManager::BlendAnimation(hier), CAnimBlendAssociation::SetCurrentTime), globals
// docs/de/map_game.tsv (CAnimManager::ms_a*).
#include <cctype>
#include <cstdint>
#include <unordered_map>

#include "shared/game/Game.h"

namespace game::anim {

inline uintptr_t Hierarchies() { return DE(CAnimManager_ms_aAnimations); }  // DE: 0x28 bytes each (1.0: 0x18)
inline uintptr_t Blocks() { return DE(CAnimManager_ms_aAnimBlocks); }       // DE: 0x20 bytes each, 180 of them
inline int NumBlocks() { return Ref<int32_t>(DE(CAnimManager_ms_numAnimBlocks)); }
constexpr int kIfpBase = 25575;  // DE: REQUEST_ANIMATION (handler 0x4ED) requests streaming id block + 0x63E7
// DE: 2 loop, 4 auto-remove, 0x10 partial, 0x4000 block referenced: CAnimManager::BlendAnimation / CAnimBlendAssociation::
// SetCurrentTime test these bits (0x140FF09B0, 0x140FEA900); 0x8000 indestructible, 0x1000 secondary-task animation
// [INFERENCE: as 1.0 (gta-reversed ANIMATION_SECONDARY_TASK_ANIM); the DE code has no fixed-offset literal to confirm it]
constexpr uint16_t F_LOOPED = 0x2, F_AUTO_REMOVE = 0x4, F_PARTIAL = 0x10, F_SECONDARY = 0x1000, F_BLOCK_REFERENCED = 0x4000,
                   F_INDESTRUCTIBLE = 0x8000;

// First / next association of a clump (null at the end). DE: head object at clump+0x300, node = assoc + 8.
#ifdef __ANDROID__  // Android: CAnimManager::BlendAnimation(AGTASKActor*, ...) 0x5294dbc `ldr x10, [x0, #0x308]`
constexpr int kAnimListHead = 0x308;
#else
constexpr int kAnimListHead = 0x300;
#endif
inline void* First(void* clump) {
    void** head = clump ? Field<void**>(clump, kAnimListHead) : nullptr;
    return head && head[0] ? (uint8_t*)head[0] - 8 : nullptr;
}
inline void* Next(void* a) {
    void* node = Field<void*>(a, 0x08);
    return node ? (uint8_t*)node - 8 : nullptr;
}
// DE association fields (BlendAnimation 0x140FF09B0, assoc ctor 0x140FEA480, AddAnimation 0x140FEFD00):
inline int16_t Group(void* a) { return Field<int16_t>(a, 0x1A); }
inline void* Hierarchy(void* a) { return Field<void*>(a, 0x28); }
inline float& BlendAmount(void* a) { return Field<float>(a, 0x30); }
inline float& BlendDelta(void* a) { return Field<float>(a, 0x34); }
inline float CurrentTime(void* a) { return Field<float>(a, 0x38); }
inline int16_t Id(void* a) { return Field<int16_t>(a, 0x44); }
inline uint16_t& Flags(void* a) { return Field<uint16_t>(a, 0x46); }
// DE: (assoc*, float t) member fn, wraps/clamps by the hierarchy's total time (map_ped.tsv)
inline void SetCurrentTime(void* a, float t) { Call<void>(DE(CAnimBlendAssociation_SetCurrentTime), a, t); }
// blends it out and deletes it once out (CAnimBlendAssociation::UpdateBlend removes only auto-remove ones)
inline void FadeOut(void* a) {
    BlendDelta(a) = -4.0f;
    Flags(a) |= F_AUTO_REMOVE;
}
inline float TotalTime(void* hierarchy) { return Field<float>(hierarchy, 0x18); }  // DE: hierarchy +0x18 (UpdateBlend compares it with the time)

inline uintptr_t Block(int i) { return Blocks() + (uintptr_t)i * 0x20; }
inline bool BlockLoaded(int i) { return Ref<uint8_t>(Block(i) + 0x10) != 0; }  // DE: HAS_ANIMATION_LOADED handler tests byte +0x10 == 1

// hierarchy -> (block, index); false for animations outside the IFP blocks. A cutscene's animations are in a
// temporary last block (CCutsceneMgr loads them with LoadAnimFile): the same index means another one elsewhere.
// DE: hierarchy +0x14 = block index; block +0x14 = first hierarchy index, +0x18 = count (RemoveAnimBlock 0x140FF2B40)
inline bool Locate(void* h, int& block, int& idx) {
    if (!h) return false;
    block = Field<int32_t>(h, 0x14);
    if (block < 0 || block >= NumBlocks()) return false;
    intptr_t off = (intptr_t)h - (intptr_t)(Hierarchies() + (uintptr_t)Ref<int32_t>(Block(block) + 0x14) * 0x28);
    idx = (int)(off / 0x28);
    return off >= 0 && off % 0x28 == 0 && idx < Ref<int32_t>(Block(block) + 0x18);
}

// CAnimBlendHierarchy::m_hashKey: the key of the animation's name (CKeyGen::GetUppercaseKey), the same in every game
inline uint32_t NameKey(void* h) { return Field<uint32_t>(h, 0x00); }

// the block's name as a key (any case, as CAnimManager::GetAnimationBlockIndex compares them), never 0
inline uint32_t BlockKey(int block) {
    const char* s = (const char*)Block(block);
    uint32_t k = 2166136261u;
    for (int i = 0; i < 16 && s[i]; ++i) k = (k ^ (uint8_t)tolower((uint8_t)s[i])) * 16777619u;
    return k ? k : 1;
}

// the block of that name here, -1: none (0, or an IFP this game has not)
inline int BlockByKey(uint32_t key) {
    static std::unordered_map<uint32_t, int> blocks;
    static int counted = -1;
    int n = NumBlocks();  // ms_numAnimBlocks: our own files' blocks come after the game's
    if (n != counted) {
        blocks.clear();
        for (int b = 0; b < n; ++b) blocks.emplace(BlockKey(b), b);
        counted = n;
    }
    auto it = blocks.find(key);
    return key && it != blocks.end() ? it->second : -1;
}

// (block, name key) -> hierarchy. The IFP is requested (kept in memory) when it is not loaded yet: nullptr then, as for
// a name this game's file does not have.
inline void* Find(int block, uint32_t key) {
    if (block < 0 || block >= NumBlocks()) return nullptr;
    if (!BlockLoaded(block)) {
        RequestModel(kIfpBase + block, 2);
        return nullptr;
    }
    uintptr_t first = Hierarchies() + (uintptr_t)Ref<int32_t>(Block(block) + 0x14) * 0x28;
    for (int i = 0, n = Ref<int32_t>(Block(block) + 0x18); i < n; ++i)
        if (Ref<uint32_t>(first + (uintptr_t)i * 0x28) == key) return (void*)(first + (uintptr_t)i * 0x28);
    return nullptr;
}

// (block, index) -> hierarchy. The IFP is requested (kept in memory) when it is not loaded yet: nullptr then.
inline void* Resolve(int block, int idx) {
    if (block < 0 || block >= NumBlocks() || idx < 0) return nullptr;
    if (!BlockLoaded(block)) {
        RequestModel(kIfpBase + block, 2);
        return nullptr;
    }
    if (idx >= Ref<int32_t>(Block(block) + 0x18)) return nullptr;
    return (void*)(Hierarchies() + (uintptr_t)(Ref<int32_t>(Block(block) + 0x14) + idx) * 0x28);
}

// CAnimManager::BlendAnimation(clump, hierarchy, flags, delta). The association references the IFP
// itself, so a copied BLOCK_REFERENCED flag would release that reference twice (DE: BlendAnimation only counts the block
// when the bit is clear); an indestructible copy would never be freed after blending out. Returns the association.
inline void* Blend(void* clump, void* h, uint16_t flags, float delta) {
    return Call<void*>(DE(CAnimManager_BlendAnimation_hier), clump, h, (int16_t)(flags & ~(F_BLOCK_REFERENCED | F_INDESTRUCTIBLE)), delta);
}

// The animation a ped is seen playing: a script's (TASK_PLAY_ANIM blends it by name, with no group, as a partial one laid
// over the rest) before the strongest full-body one. A face's, an arm's and a flinch are partial too, each of a group or
// flagged so. With full-body ones only, a copy stood upright at the pool table while its person aimed and struck: POOL's
// are all partial (28.10).
inline void* Main(void* clump) {
    void *named = nullptr, *body = nullptr;
    for (void* a = First(clump); a; a = Next(a)) {
        int block, idx;
        if (BlendDelta(a) < 0.0f || !Locate(Hierarchy(a), block, idx)) continue;
        bool partial = (Flags(a) & F_PARTIAL) != 0;
        if (partial && (Group(a) >= 0 || (Flags(a) & (F_SECONDARY | F_INDESTRUCTIBLE)))) continue;
        void*& best = partial ? named : body;
        if (!best || BlendAmount(a) > BlendAmount(best)) best = a;
    }
    return named ? named : body;
}

}  // namespace game::anim
