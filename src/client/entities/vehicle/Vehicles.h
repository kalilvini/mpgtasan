#pragma once
#include <cstdint>
#include <map>
#include <set>
#include <vector>

#include "entities/player/PlayerState.h"
#include "entities/vehicle/VehicleState.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"

namespace coop {

// What a mod shop / pay'n'spray changes: colours, installed upgrades (model per slot), paintjob.
struct VehicleLook {
    uint8_t colors[4] = {};
    int16_t upgrades[15];
    int8_t paintjob = -1;
    // body damage: CDamageManager without its first float (engine, wheels, doors, lights, panels; +0x8A8 + 4),
    // the 2 tyres of a bike (+0xB2C)
    uint8_t damage[20] = {};
    uint8_t bikeTyres[2] = {};
    uint8_t lock = 0;  // CVehicle::m_nDoorLock: a mission locks and unlocks its cars after they are known to both
    VehicleLook() {
        for (int16_t& u : upgrades) u = -1;
    }
    bool operator==(const VehicleLook& o) const;
};

// A vehicle known to both players under a network id.
//  * owner == my id  -> the local game simulates it and sends its state;
//  * owner != my id  -> "mirror": the vehicle follows the received states.
struct NetVehicle {
    uint64_t groundCheckMs = 0;  // mirror: whether this game has ground under its target (checked now and then)
    bool groundless = false;
    uint16_t netId = 0;
    game::CVehicle* veh = nullptr;
    int handle = -1;
    uint8_t owner = 0;
    uint16_t model = 0;
    bool createdByUs = false;  // we created it as a mirror (delete it when the owner removes it)
    bool gaveWay = false;      // owned: the copy of another game's car made here cleared it off its spot (SpawnMirror)
    bool script = false;       // a script's car in the game that announced it
    uint8_t origBy = 0;        // what this game had it created by before it became a mirror here (0: spawned as one)
    bool heldHere = false;     // a script of this game held it when it became a mirror here
    bool crashProofHere = false;  // made collision-proof here as a mirror (taken off when it is this game's again)
    bool apart = false;           // mirror: not here for our player's school (SetApart)
    bool noCollision = false;     // mirror: its collision is off in its owner's game (F_NO_COLLISION)
    bool rideNoCollision = false; // mirror: our player rides in it, it replays its owner's motion without collision (ApplyMirror)

    uint64_t bumpMs = 0;           // mirror: our player's car last touched it then
    float sentHealth = -1;         // owned: the health last sent (a car on its roof or on fire loses it standing still)
    bool hasState = false;
    VehicleState state;
    uint64_t recvMs = 0;
    uint32_t lastTime = 0;
    uint64_t lastSendMs = 0;
    uint64_t lastChangeMs = 0;  // owned: last time it moved or was used
    VehicleLook look;            // owned: last sent; mirror: wanted
    bool hasLook = false;
    uint8_t damageShown[20] = {};        // mirror: the owner's damage last rebuilt here,
    game::CVehicle* damageOn = nullptr;  // on this vehicle (none: rebuild at the next look)
    uint64_t lookCheckMs = 0, lookSentMs = 0;
};

class Vehicles : public Module {
public:
    void ForgetOwnedBy(uint8_t owner);  // its game started over: its mirrors go, the others are this game's again
    const char* Name() const override { return "Vehicles"; }
    void OnInstallHooks() override;
    void OnSessionStart() override;
    void OnSessionEnd() override;
    void OnPeerLeave(uint8_t id) override;
    void OnGameStarted() override;
    void OnGameShutdown() override;
    void OnPreProcess() override;
    void OnPostProcess() override;
    bool OnKeyDown(int vk) override;  // G: get into the partner's car as a passenger

    static Vehicles& Instance();

    NetVehicle* Find(uint16_t netId);
    // the record's vehicle is still there (one deleted in the last frame stays listed until OnPreProcess, after the
    // network handlers that use its handle)
    static bool Alive(const NetVehicle& nv) { return nv.veh && game::GetVehicle(nv.handle) == nv.veh; }
    NetVehicle* Find(game::CVehicle* v);
    // Makes a local vehicle known to the other player (announces it) and returns its record.
    NetVehicle* EnsureNetworked(game::CVehicle* v);
    // Local player became the driver of `nv`: take ownership.
    void TakeOwnership(NetVehicle& nv);
    bool IsMirror(const NetVehicle& nv) const;
    // a skidmark with this id (low 32 bits of vehicle + wheel index) is a mirror's wheel not skidding in its owner's game
    bool SkidmarkIsFake(uint32_t id) const;
    // Applies a state received from the vehicle's driver (G_PLAYER_DRIVER).
    void ApplyDriverState(uint8_t from, uint16_t netId, const VehicleState& st);
    // a partner (re)started its game: announce our vehicles again
    void Reannounce();
    // a mirror this game keeps when its owner deletes it: an ordinary car by this game's player (HandleRemove)
    bool KeepsWhenDeleted(const NetVehicle& nv) const;
    // a car each game makes of its own at one place as its player comes near: not announced while nobody drives it
    void KeepLocal(game::CVehicle* v);
    // a copy that is not here for our player's school: whoever sits in it does not show either
    bool Apart(game::CVehicle* v) {
        NetVehicle* nv = Find(v);
        return nv && nv->apart;
    }
    // The local player sits in a vehicle (Players::SendLocalState hands over its state): driver or passenger message.
    void SendOccupant(const OnFootState& st);
    // The host's mission cleared an area: the other players' empty cars there go from this game at once (their copies
    // are mission cars here, CLEAR_AREA left them). Returns their ids for the owners (G_VEH_CLEAR).
    std::vector<uint16_t> ClearMirrors(const game::CVector& at, float radius);

private:
    VehicleSpawn SpawnOf(const NetVehicle& nv) const;
    void Announce(const NetVehicle& nv);
    void GiveWay(NetVehicle& nv);
    bool CreateMirror(const VehicleSpawn& sp);
    void ScanTraffic();
    void HandleCreate(uint8_t from, Reader& r);
    void HandleRemove(uint8_t from, Reader& r);
    void HandleSync(uint8_t from, Reader& r);
    void HandleOwner(uint8_t from, Reader& r);
    void HandleStatus(uint8_t from, Reader& r);
    void HandleDriver(uint8_t from, Reader& r);
    void HandlePassenger(uint8_t from, Reader& r);
    void SendLook(NetVehicle& nv);
    void ApplyLook(NetVehicle& nv);
    void ApplyMirror(NetVehicle& nv, float dt);
    void ApplySeats();  // remote players into / out of their seats
    void SendState(NetVehicle& nv);
    void Forget(uint16_t netId, bool deleteVehicle);
    void Drop(uint16_t netId);  // the owner let it go: a spawned mirror goes, an instance of this game stays
    void Protect(NetVehicle& nv);
    void Release(NetVehicle& nv);
    void SetApart(NetVehicle& nv, bool on);
    void TakeOver(NetVehicle& nv, uint8_t from);  // a mirror becomes this game's own car (handed over or kept)
    void HandleScriptFree(uint8_t from, Reader& r);
    void HandleClear(uint8_t from, Reader& r);
    void KeepCarWhileInside(game::CPlayerPed* me);
    void ReleaseKeptCar();
    void HoldCarsWithoutGround();
    void SpawnTestVehicle();  // E2E (tools/e2e/vehicles.py): SACOOP_E2E_VEHICLE=<model> on the host
    void PolishTest(bool log);  // E2E (tools/e2e/vehicles_polish.py): SACOOP_E2E_POLISH=1; log: also write the state lines
    void LogSummary();
    void RideLog(bool pre);  // E2E (tools/e2e/mirror_ride.py): SACOOP_E2E_RIDE=1; the speed of the vehicle our player sits in, every frame
    game::CVehicle* SpawnMirror(const VehicleSpawn& sp);
    game::CVehicle* FindAdoptable(uint16_t model, const game::CVector& pos);
    bool SitsOnMirror(game::CVehicle* v);  // a copy of the same model within 3 m (the same car-generator car)

    std::map<uint16_t, NetVehicle> m_byId;
    std::map<game::CVehicle*, uint16_t> m_byPtr;
    std::map<uint16_t, VehicleSpawn> m_pending;  // announced mirrors waiting for their model to stream in
    std::map<uint8_t, uint64_t> m_retryMs;       // remote player -> last time it was put into / out of a seat
    uint16_t m_nextId = 1;
    uint64_t m_lastScan = 0, m_lastSummary = 0;
    int m_lastDriven = -1, m_kept = -1;  // handles: the car the local player last drove, and it kept while inside
    uint8_t m_keptBy = 0;               // what it was created by before
    std::set<int> m_local;              // handles of KeepLocal's cars
    uint64_t m_worldAt = 0;             // a world loaded: its saved cars are both games' for a while (kWorldCarsMs)
    int8_t m_lastArea = 0;
    std::set<int> m_heldNoGround;       // handles of our cars HoldCarsWithoutGround froze
    uint64_t m_groundCheckMs = 0;
    bool m_hooked = false;   // every address resolved and the handlers installed: the module is live
    bool m_testDone = false;
};

// Vehicles that are synchronised at all (trains are left to each game). An RC toy is its player's game's car with
// nobody in it: that player stays on foot in it (CPed::bInVehicle), and the other game sees the toy fly or drive.
bool IsSyncableVehicle(game::CVehicle* v);
// A towed vehicle names its tower in its state (X_TOW).
void MarkTower(VehicleState& st, game::CVehicle* v);
// Lifts the wheels of a hydraulics car by a right stick (-128..128).
void SetHydraulics(game::CVehicle* v, float lr, float ud);

struct RemotePlayer;
// The remote player's ped out of its vehicle at `to` (it is put into CWorld::Players for the call, see VehicleSeats.cpp).
void WarpRemoteFromCar(const RemotePlayer& rp, const game::CVector& to);

}  // namespace coop
