#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "entities/player/PlayerState.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"

namespace coop {

// The other player as seen on this machine: a real CPlayerPed (needed for clothes, fat/muscle and player animations)
// driven by the sender's CPad getter results and camera through context switching (PORTING.md §5).
struct RemotePlayer {
    enum class Mode { OnFoot, Driver, Passenger };

    uint8_t id = 0;
    game::CPlayerPed* ped = nullptr;
    int pedHandle = -1;
    int blip = 0;
    std::string markColour;  // the colour its owner chose for its mark here (G_MARK_COLOUR; empty: the allies' blue)

    bool hasState = false;
    OnFootState state;          // latest received state
    uint64_t stateRecvMs = 0;   // local time of reception
    uint64_t armedMs = 0;       // last time its owner aimed or fired (the copy's gun/fight task ends a while after)
    uint32_t lastStateTime = 0; // sender time of the latest applied state (drops reordered packets)
    bool inputFresh = false;    // a packet arrived since the ped's last ProcessControl: its edges are replayed once
    uint64_t lastWeaponTry = 0;

    Mode mode = Mode::OnFoot;  // the vehicle states belong to the vehicles slice (not ported yet)
    uint16_t vehNetId = 0;
    int8_t seat = -1;           // -1 driver, 0.. passenger seats
    bool deadShown = false;     // the owner reported death and the local ped plays it
    uint64_t deadSinceMs = 0;   // the owner's state said dead
    int16_t dieAnim = -1;       // the default group's animation its player fell with (G_PLAYER_DEATH), and when
    uint64_t dieMs = 0;
    int8_t doorArea = 0;        // the area its door was set for, and on which ped
    game::CPed* doorPed = nullptr;
    uint64_t walkSetMs = 0;     // its body's walk set last asked for (KeepWalkSet)
    uint16_t enterNetId = 0;    // its owner is getting into this vehicle (G_PLAYER_ENTER_CAR); 0: not
    int8_t enterSeat = -1;      // -1 at the wheel, -2 as a passenger (the door is the game's pick)
    uint64_t enterAskedMs = 0;  // when that message came (its vehicle's copy may follow it)
    uint64_t enterTaskMs = 0;   // the copy's own enter task started then (0: none, its owner's seated state warps it)
    std::vector<uint8_t> stats; // owner's CStats block (G_PLAYER_STATS): 224 ints (ids 82..305) then 82 floats, 0x4C8 B
    uint64_t heardMs = 0;       // its last voice frame was played (set by the voice feature)
    bool lookStale = false;     // the look (clothes, model) must be applied again
    int shotsSeen = 0;          // rounds its gun fired here (the clip going down), for the log
    int lastClip = -1, lastWeapon = -1;
    uint64_t duckOffMs = 0, phoneMs = 0, jetpackMs = 0, trainMs = 0, driveTryMs = 0;  // pending corrections / retry clocks
    uint64_t passAnimLogMs = 0; // last DBG log of remote passenger animations
    game::CVector streetPos;   // where its owner was last seen in the street (its door into an interior)
    uint64_t climbMs = 0;      // the copy climbed a wall by itself (CTaskSimpleClimb) last then
    bool animHeld = false;     // a full-body activity of its owner plays on it (Anims): its own tasks keep off it
    uint64_t overlapMs = 0;    // since when it stands inside our player (KeepApart)
    bool hiddenOnSpot = false; // hidden while both stand on one scripted spot (or gone in through a door)
    uint64_t doorMs = 0;       // its owner goes through a door since (F2_DOOR), facing doorHeading then
    float doorHeading = 0;
    int8_t doorFromArea = 0;   // the area it was in then
    bool goneInDoor = false;   // it turned from the door on its way in: out of sight until it is inside
    // a person of a script here whose place and animation it takes instead of its owner's (the bar's opponent at a pool
    // table when its owner plays there as the second player, Pool.cpp), by handle; -1: none
    int avatar = -1;
    void* avatarAnim = nullptr;  // the animation it plays of that person's
    bool faceHeld = false;      // HoldWayfarerFace
    uint16_t toyNetId = 0;       // the remote-controlled toy its player drives (RcToys), spared by our guns without
                                 // friendly fire; 0 none
    uint8_t canDriveBy = 1;      // its CPlayerInfo::canDoDriveBy: the copies take turns in the one slot
    bool driveByOn = false;  // its driver drive-by ran last frame (the call also resets the gun when the buttons are let go)
};

class Players : public Module {
public:
    const char* Name() const override { return "Players"; }
    void OnInstallHooks() override;
    void OnSessionEnd() override;
    void OnPeerLeave(uint8_t id) override;
    void OnGameStarted() override;
    void OnGameShutdown() override;
    void OnPreProcess() override;
    void OnPostProcess() override;
    void OnRender() override;
    bool OnCommand(const std::string& cmd, const std::vector<std::string>& args) override;

    RemotePlayer* FindByPed(game::CPed* ped);
    RemotePlayer* Get(uint8_t id);
    RemotePlayer& Touch(uint8_t from);  // the entry of a peer, made on first use (the vehicles slice feeds its occupant states)
    // our own mark in this colour on the other players' radar (BlipColour's names, empty: the allies' blue), saved in
    // coop.ini and sent to them
    void SetMarkColour(const std::string& colour);
    void DrawRadarArrows() {}
    static void SetRadarArrowsHooked(bool) {}
    void TryEnterAsPassenger();
    // the vehicle this game's player drove last, while it exists (by handle: a reused pool slot is another car)
    game::CVehicle* LastCar() const { return game::GetVehicle(m_lastCar); }
    // our player to a spot by another player, as /tp: into that player's area (its interior's door used as a door),
    // out of its vehicle first when onFoot (else the vehicle goes along)
    void GoTo(const RemotePlayer& by, const game::CVector& spot, bool onFoot = false);
    // /tp (go over to that player) and /tphere (bring it over) once it said yes (Teleport.cpp): allowed now? (if not,
    // the chat says why: buildings are entered through their doors), and done
    bool TeleportAllowed(const RemotePlayer& other, bool bring);
    void GoToPlayer(const RemotePlayer& other);
    void Bring(uint8_t id);
    // a vehicle of this model beside our player on free ground: its handle (the script's: MARK_CAR_AS_NO_LONGER_NEEDED
    // is the caller's), -1 not yet (its model comes in the background, the pool is full), -2 no room around us
    int VehicleBeside(int model);
    // our player with another one in its vehicle: in a free seat of it (asSeat), else at the wheel of one like it beside
    // us. Later: try again (its copy not seated here yet, the model loading, no room); None: nothing for us (it walks,
    // or it is in a boat, a plane, a train)
    enum class Ride { Later, Seat, OwnVehicle, None };
    Ride RideWith(const RemotePlayer& leader, bool asSeat);
    // that player's copy takes a script person's place and animation (RemotePlayer::avatar); -1 gives it back its own
    void SetAvatar(uint8_t id, int pedHandle);
    const std::map<uint8_t, RemotePlayer>& All() const { return m_remote; }
    std::map<uint8_t, RemotePlayer>& All() { return m_remote; }  // ApplySeats clears the enter state it settled

    static Players& Instance();

private:
    void SendLocalState();
    void HandleOnFoot(uint8_t from, Reader& r);
    void HandleTeleport(uint8_t from, Reader& r);
    void SpawnRemote(RemotePlayer& rp);
    void DestroyRemote(RemotePlayer& rp);
    void ApplyState(RemotePlayer& rp);
    void DrawNameTag(RemotePlayer& rp);
    void KeepApart(RemotePlayer& rp);
    void PutAwayStuckPhone(game::CPlayerPed* me);
    void SendEnter(game::CPlayerPed* me);
    void StartEnter(RemotePlayer& rp);
    void GroupRides(game::CPlayerPed* me);
    void YieldClaimedSeat(game::CPlayerPed* me);
    void HoldLocalPassengerPose(game::CPlayerPed* me);
    void FollowHost();
    void KeepWalkSet(RemotePlayer& rp);
    void RideTrain(RemotePlayer& rp);
    void ApplyOccupant(RemotePlayer& rp);
    void E2e();
    bool TagAnchor(RemotePlayer& rp, float& sx, float& sy, float& alpha);
    void LogSummary();
    void GiveTestWeapon();

    std::map<uint8_t, RemotePlayer> m_remote;
    uint64_t m_lastSend = 0;
    uint64_t m_lastSummary = 0;
    bool m_armed = false;
    uint64_t m_e2eSeen = 0;
    int m_e2eStage = 0;
    int m_e2eCar = -1;
    uint64_t m_markSentMs = 0;  // our mark's colour went out last then
    int m_lastCar = -1;
    uint64_t m_phoneStuckMs = 0;
    int m_bikeFor = -1;
    int8_t m_knockOffSaved = -1;
    bool m_jetpackGiven = false;  // the partner got a jetpack for the one the host has on (Zero's and Toreno's missions)
    uint16_t m_enterSent = 0;  // the vehicle our enter task's last message named
    bool m_deathSent = false;
    uint64_t m_groupRideMs = 0;
    uint64_t m_outsideAt = 0;  // a partner's loaded world put it indoors: StartOutside then
    void StartOutside();
    uint64_t m_yieldMs = 0;
    int m_rideCar = -1;
    uint64_t m_rideSinceMs = 0;
    std::vector<int> m_riders;
    uint64_t m_followAt = 0;
    bool m_hooked = false;  // every address resolved and hooked: the module is live
};

// distance to the nearest remote player in the same interior (huge when there is none), and who it is
float RemoteDistance(const game::CVector& p, int8_t area, uint8_t* who = nullptr);
// this game keeps what a player who leaves had in the others' sight, its cars and people: with more games left each would
// keep its own copy of them, and show the others' on top of it. The host's, or with the host gone the first one's in line.
bool WeInherit(uint8_t leaving);
// the partners in an order all games share: 0 the first, 1, 2; the host -1
int PartnerRank(uint8_t id);
// from someone facing heading, `apart` away: the first partner at its right hand, the second at its left, the third behind it
game::CVector PartnerSide(float heading, uint8_t id, float apart);
// Three or four players: a game shows the others what stands near any of them, also near a third player far from ours. That
// stays out of this game's pools, as it would with two players, until it comes `within` of our player or its toy
bool FarFromUs(const game::CVector& at, int8_t area, float within);
// the same to what a remote player sees from: its CJ or its remote-controlled toy (RcToys)
float RemoteViewDistance(const game::CVector& p, int8_t area);
// the copy here of the remote-controlled toy that player drives (RcToys), or null
game::CVehicle* RemoteToy(const RemotePlayer& rp);
// our CJ sits in a vehicle a mission froze in place (FREEZE_CAR_POSITION), parked out of the world: ZERO4's RC part
// keeps it on a BMX in the air of area 10, ZERO2 in a van under Zero's shop. No place for another player to come to.
bool OwnCarFrozen();
bool TaskWalks(game::CPed* ped);  // a go-to task walks it (a door's walk-in, a script's), not its pad
// the ped has an enter-car task on that vehicle (700/701 and the script's timed 712/713)
bool EnteringVehicle(game::CPed* ped, game::CVehicle* v);
constexpr uint64_t kEnterGraceMs = 8000;  // a copy's own enter task has this long before its owner's seated state warps it
int ActivePrimaryTaskType(game::CPed* ped, void** taskOut = nullptr);
// our player was put into interior `area` at `inside` by the mod (a teleport, a follow): the street door it came
// through, as a door's use sets it (SET_CHAR_HAS_USED_ENTRY_EXIT); `from`: where it stood before
void UseStreetDoor(int area, const game::CVector& inside, const game::CVector& from);

}  // namespace coop

namespace coop {
// Seat helpers other slices use (pure views; the task-manager helpers ActivePrimaryTaskType/StopEntering go with the
// vehicles slice, which owns the enter/exit-car work).
int PassengerSeatOf(game::CVehicle* v, game::CPed* ped);  // -1 driver, 0.. passenger, -2 not in it
// An enter-car task keeps the door it goes to (node 8..11), not the passenger seat: the seat back for the network.
int SeatOfTargetDoor(int door);
// a passenger seat this vehicle has, or -1 (any): a seat it does not have gives the game a garbage door and a crash
int SeatOrAny(game::CVehicle* v, int seat);
// features/trains: the engine of a train in this game (a copy or ours) nearest to p within `range`, or null (1.0 FindNearestTrain)
// the train a carriage belongs to: the id its game gave it and the carriage's index from the engine (false: not a tracked train)
bool TrainOf(game::CVehicle* carriage, uint16_t& id, uint8_t& index);
// the copy here of train `id` of player `owner`, carriage `index` (null when unknown)
game::CVehicle* TrainCarriage(uint8_t owner, uint16_t id, uint8_t index);
game::CVehicle* NearestTrainEngine(const game::CVector& p, float range);
}  // namespace coop
