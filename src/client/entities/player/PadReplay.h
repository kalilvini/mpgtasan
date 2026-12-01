#pragma once
// Remote player input on DE (docs/de/PORTING.md §5, CONTEXT.md B2): the CPad getters read UE input, not CPad memory, so
// the local CJ's results are recorded in his CPlayerPed::ProcessControl, sent as a table and returned (instead of the
// original) while the remote ped's ProcessControl runs.
#include <cstdint>
#include <vector>

#include "common/lib/buffer/Buffer.h"

namespace coop::input {

// One getter result: (getter index, key of its non-pointer arguments) -> value. Getters that returned nothing (0) are
// not in the table: the replay returns 0 for them. Every getter but the look stick is sticky: a non-zero result seen
// between two packets is sent even when it is gone again by the time of the send (level = false: the remote replays it
// in the first frame after the packet only), a result still held is level (replayed every frame until the next packet).
struct Entry {
    uint8_t g = 0;
    bool level = false;  // held at the send (replayed every frame) rather than an edge (replayed once per packet)
    uint32_t key = 0;
    int32_t val = 0;     // char/bool: the byte; int: the value; look stick: the float's bits
};

struct Table {
    std::vector<Entry> e;
    void Write(Writer& w) const;
    bool Read(Reader& r);
    const Entry* Find(int g, uint32_t key) const;
    // a packet that arrived before the last one was replayed keeps its edges
    void MergeEdgesFrom(const Table& older);
    bool Has(int g) const;  // any result of getter g (it returned non-zero)
};

// Getters in the table (PadReplay.cpp kGetters, the last is the look stick). The order is the wire's.
constexpr int G_COUNT = 42;
constexpr int G_FIRE = 35;  // CPad_GetWeapon: the on-foot / passenger fire

// OnFootState::driveBy: what the look/fire getters of an occupant's drive-by returned, and its drive-by task (1022) running
enum : uint8_t { D_LEFT = 1, D_RIGHT = 2, D_FIRE = 4, D_TASK = 8 };

bool Install();  // hook the getters; false when any is unresolved (the module then installs nothing)

// Local CJ: around his ProcessControl. EndLocal folds the frame into the pending send table.
void BeginLocal();
void EndLocal();
Table TakeSend();  // the table for the next packet (consumes the edges seen since the last one)
bool Changed();    // a getter went from zero to non-zero or back since the last packet: send now

// Remote ped: around its ProcessControl. `fresh`: its table arrived since its last replay (edges are returned once).
// `drive`: its D_FIRE answers the fire getter when the table has none (an occupant sends no table).
// `walk` {left/right, up/down} (+-128): the copy's walk stick, for a copy a task walks on its owner's side (the pad is still there).
void BeginReplay(const Table& t, bool fresh, uint8_t drive = 0, const int16_t* walk = nullptr);
void EndReplay();

// CVehicle::DoDriveByShootings reads look left/right and the car gun outside any ped ProcessControl. Local: records the
// bits (EndDriveBy returns them). Remote (`replay`): the call sees those bits instead of this machine's buttons.
void BeginDriveBy(const uint8_t* replay = nullptr);
uint8_t EndDriveBy();

}  // namespace coop::input
