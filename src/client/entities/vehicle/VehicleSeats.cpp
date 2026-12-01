// Players in vehicles: the local player's driver/passenger state out, the remote player's ped into its seat.
// Enter/exit are not messages of their own: a state with another mode is the whole story (the remote ped is warped into
// or out of its seat). Getting in is the exception (Players::StartEnter, G_PLAYER_ENTER_CAR): the copy gets its own enter task
// and the warp here is the fallback.
#include <cstdlib>
#include <algorithm>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Script.h"

namespace coop {

using namespace game;
using game::script::Cmd;

void Vehicles::SendOccupant(const OnFootState& common) {
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* v = me ? me->Vehicle() : nullptr;
    NetVehicle* nv = m_hooked ? EnsureNetworked(v) : nullptr;
    if (!nv) return;
    if (v->Driver() == me) {
        // The seat is its driver's: a remote player who drives this vehicle keeps it, and our game's enter task that pulled
        // his copy out of it claimed it (ownership flip, both warped in and out every few seconds). Ours sits beside him.
        if (IsMirror(*nv))
            for (auto& [id, rp] : Players::Instance().All())
                if (rp.mode == RemotePlayer::Mode::Driver && rp.vehNetId == nv->netId && NowMs() - rp.stateRecvMs < 1500) {
                    GiveWay(*nv);
                    LOGI("Vehicle %04X: player %d drives it, ours gives way", nv->netId, (int)id);
                    return;
                }
        TakeOwnership(*nv);
        VehicleState vs = VehicleState::Capture(v);
        MarkTower(vs, v);
        vs.time = common.time;
        Writer w(proto::G_PLAYER_DRIVER);
        w.U16(nv->netId);
        vs.Write(w);
        common.Write(w);
        Net().Send(proto::CH_STATE, w);
    } else {
        Writer w(proto::G_PLAYER_PASSENGER);
        w.U16(nv->netId);
        w.I8((int8_t)std::max(PassengerSeatOf(v, me), 0));
        common.Write(w);
        Net().Send(proto::CH_STATE, w);
    }
}

// the occupant's state replaces its on-foot state: the vehicle's position stands for the ped's
static void Feed(uint8_t from, OnFootState&& st, uint16_t netId, int8_t seat) {
    RemotePlayer& rp = Players::Instance().Touch(from);
    if (rp.hasState && (int32_t)(st.time - rp.lastStateTime) < 0) return;
    rp.lastStateTime = st.time;
    st.input.e.clear();
    rp.state = std::move(st);
    rp.hasState = true;
    rp.stateRecvMs = NowMs();
    rp.inputFresh = true;
    rp.mode = seat < 0 ? RemotePlayer::Mode::Driver : RemotePlayer::Mode::Passenger;
    rp.vehNetId = netId;
    rp.seat = seat;
}

void Vehicles::HandleDriver(uint8_t from, Reader& r) {
    uint16_t netId = r.U16();
    VehicleState vs;
    OnFootState st;
    if (!vs.Read(r) || !st.Read(r) || from == Net().MyId()) return;
    st.pos = vs.pos;
    st.vel = vs.vel;
    Feed(from, std::move(st), netId, -1);
    ApplyDriverState(from, netId, vs);
}

void Vehicles::HandlePassenger(uint8_t from, Reader& r) {
    uint16_t netId = r.U16();
    int8_t seat = r.I8();
    OnFootState st;
    if (!r.Ok() || !st.Read(r) || from == Net().MyId()) return;
    Feed(from, std::move(st), netId, seat < 0 ? 0 : seat);
}

// DE: the car/ped code (sub_141221C10, called by the warp commands through the seat code) looks a type 0/1 ped up in
// CWorld::Players and reads garbage (address 0x187) when it is not there: the remote ped is registered in slot 1 only
// while it is processed (Players), so warps put it there for the call.
constexpr int kRemoteSlot = 1;
struct RemoteSlot {
    CPlayerInfo* slot = PlayerInfo(kRemoteSlot);
    CPlayerPed* saved = slot->ped;
    explicit RemoteSlot(CPlayerPed* ped) { slot->ped = ped; }
    ~RemoteSlot() { slot->ped = saved; }
};

void WarpRemoteFromCar(const RemotePlayer& rp, const CVector& to) {
    RemoteSlot slot(rp.ped);
    Cmd(0x0362).I(rp.pedHandle).F(to.x).F(to.y).F(to.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
}

// The remote ped's place: in the seat its latest state names, or out of any vehicle when it is on foot.
void Vehicles::ApplySeats() {
    for (auto& [id, rp] : Players::Instance().All()) {
        CPlayerPed* ped = rp.ped;
        if (!ped || !IsPedValid(ped) || !rp.hasState) continue;
        if (rp.mode == RemotePlayer::Mode::OnFoot) {
            if (CVehicle* in = ped->VehicleIfIn(); in && IsVehicleValid(in)) {  // the flag alone is not enough (fresh peds)
                if (rp.enterTaskMs && NowMs() - rp.enterTaskMs < kEnterGraceMs) continue;  // its own enter task got it in before its owner's seated state
                LOGI("Remote player %d is on foot but sits in vehicle %p here: taken out", id, (void*)in);
                WarpRemoteFromCar(rp, rp.state.pos);
            }
            continue;
        }
        NetVehicle* nv = Find(rp.vehNetId);
        if (!nv || !Alive(*nv)) continue;  // the vehicle announcement has not arrived yet
        int curSeat = ped->InVehicle() && ped->Vehicle() == nv->veh ? PassengerSeatOf(nv->veh, ped) : -2;
        bool seatMatches = curSeat == rp.seat || (rp.seat >= 0 && curSeat >= 0 && nv->veh->Passengers()[rp.seat] && nv->veh->Passengers()[rp.seat] != ped);
        if (ped->InVehicle() && ped->Vehicle() == nv->veh && seatMatches) {
            if (rp.enterTaskMs) {  // got in by its own enter task, no warp
                LOGD("Remote player %d: enter of vehicle %04X: copy seated by its own task after %llu ms, no warp", id, rp.vehNetId,
                     (unsigned long long)(NowMs() - rp.enterTaskMs));
                if (rp.seat < 0 && nv->veh->Driver() == ped) nv->veh->SetStatus(3);  // STATUS_PHYSICS: the task made it its player's (the local pad would drive it)
                rp.enterTaskMs = 0, rp.enterNetId = 0;
            }
            continue;
        }
        // its own enter task (Players::StartEnter) is still on its way to this vehicle: it is let finish; the warp below is for a task
        // that was not given, failed or is late
        const bool task = rp.enterTaskMs && rp.enterNetId == rp.vehNetId && EnteringVehicle(ped, nv->veh);
        if (task && NowMs() - rp.enterTaskMs < kEnterGraceMs && (ped->GetPosition() - nv->veh->GetPosition()).Length() < 8.0f) continue;
        if (NowMs() - m_retryMs[id] < 1500) continue;  // retry no more often than every 1.5 s
        m_retryMs[id] = NowMs();
        const char* why = !rp.enterTaskMs ? "no enter task was given" : task ? "enter task late or far"
                          : ped->InVehicle() && ped->Vehicle() == nv->veh ? "its task seated it in another seat" : "enter task ended without seating";
        if (task) {
            RemoteSlot slot(ped);
            Cmd(0x0792).I(rp.pedHandle).Run();  // CLEAR_CHAR_TASKS_IMMEDIATELY: the late enter task goes
        }
        if (CVehicle* in = ped->VehicleIfIn(); in && IsVehicleValid(in)) WarpRemoteFromCar(rp, ped->GetPosition());
        // a player warped in as the driver of a car no player owned yet reports a car theft against FindPlayerPed, ours
        // here, and makes it a player's car: the local pad drove it until the next frame
        nv->veh->VehicleFlagsLo() |= 1u << 17;  // CVehicle::bHasBeenOwnedByPlayer [INFERENCE: 1.0 byte 0x42A bit 1 of the dword at +0x428]
        if (rp.seat < 0) {
            if (nv->veh->Driver() && nv->veh->Driver() != ped) continue;  // seat taken locally
            RemoteSlot slot(ped);
            Cmd(0x036A).I(rp.pedHandle).I(nv->handle).Run();              // WARP_CHAR_INTO_CAR
            if (nv->veh->Driver() == ped) nv->veh->SetStatus(3);          // STATUS_PHYSICS: its owner's state moves it
        } else {
            int seat = SeatOrAny(nv->veh, rp.seat);
            if (seat < 0 || nv->veh->Passengers()[seat]) {
                seat = -1;
                for (int s = 0; s < nv->veh->MaxPassengers() && s < 8; ++s)
                    if (!nv->veh->Passengers()[s]) {
                        seat = s;
                        break;
                    }
            }
            if (seat < 0) continue;  // no free passenger seat
            RemoteSlot slot(ped);
            Cmd(0x0430).I(rp.pedHandle).I(nv->handle).I(seat).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
        }
        LOGI("Remote player %d put into vehicle %04X seat %d (now in %d)", id, rp.vehNetId, rp.seat, ped->InVehicle());
        LOGD("Remote player %d: enter of vehicle %04X: fell back to warp (%s)", id, rp.vehNetId, why);
        rp.enterTaskMs = 0, rp.enterNetId = 0;
    }
}

// G: the nearest car with a free seat within 10 m, a car the partner drives first
bool Vehicles::OnKeyDown(int vk) {
    if (vk != 'G' || !m_hooked || !Net().Online() || !core::IsPlayerReady()) return false;
    CPlayerPed* me = FindPlayerPed(0);
    CPoolHeader* pool = VehiclePool();
    if (!me || me->InVehicle() || !pool) return false;
    CVector mp = me->GetPosition();
    CVehicle* best = nullptr;
    int bestSeat = -1;
    float bestScore = 1e9f;
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = (CVehicle*)(pool->objects + (size_t)i * kVehiclePoolElemSize);
        float d = (v->GetPosition() - mp).Length();
        if (d > 10.0f || v->Status() == 5 /* wrecked */ || v->IsTrain()) continue;  // a train's copy is locked (Trains)
        int freeSeat = -1;
        for (int s = 0; s < v->MaxPassengers() && s < 8; ++s)
            if (!v->Passengers()[s]) {
                freeSeat = s;
                break;
            }
        if (freeSeat < 0) continue;
        float score = d - (v->Driver() && Players::Instance().FindByPed(v->Driver()) ? 100.0f : 0.0f);
        if (score < bestScore) {
            bestScore = score;
            best = v;
            bestSeat = freeSeat;
        }
    }
    if (!best) return false;
    Cmd(0x05CA).I(GetPedRef(me)).I(GetVehicleRef(best)).I(10000).I(bestSeat).Run();  // TASK_ENTER_CAR_AS_PASSENGER
    return false;
}

// E2E (tools/e2e/vehicles.py has no script channel into the game): SACOOP_E2E_VEHICLE=<model> makes the host spawn that
// car beside itself and sit in it once the partner's ped exists here.
void Vehicles::SpawnTestVehicle() {
    static const int model = [] { const char* e = getenv("SACOOP_E2E_VEHICLE"); return e ? atoi(e) : 0; }();
    if (!model || m_testDone || !Net().IsHost()) return;
    static uint64_t since = 0;  // the partner's copy settles first
    if (std::none_of(Players::Instance().All().begin(), Players::Instance().All().end(),
                     [](auto& kv) { return kv.second.ped != nullptr; }))
        return;
    if (!since) since = NowMs();
    if (NowMs() - since < 3000 || (!IsModelLoaded(model) && !LoadModelNow(model))) return;
    CPlayerPed* me = FindPlayerPed(0);
    CVector p = me->GetPosition();
    int car = -1;
    Cmd(0x00A5).I(model).F(p.x + 4.0f).F(p.y + 4.0f).F(p.z + 1.0f).Out(&car).Run();  // CREATE_CAR
    Cmd(0x036A).I(GetPedRef(me)).I(car).Run();                                         // WARP_CHAR_INTO_CAR
    m_testDone = true;
    LOGI("E2E: host spawned vehicle model %d (handle %d) and sits in it", model, car);
}

// E2E (tools/e2e/vehicles_polish.py): SACOOP_E2E_POLISH=1 makes the host spawn a car (damage, horn, mended again later), a
// Rhino (turret), a Dodo (landing gear), a tow truck with a car hooked to it, and a bike (tyres), and set that state; both
// games log what each of those vehicles looks like (own / mirror) once a second for the E2E to compare.
void Vehicles::PolishTest(bool log) {
    static const bool on = getenv("SACOOP_E2E_POLISH") != nullptr;
    if (!on || !m_hooked || !core::IsPlayerReady() || !game::de::Has(game::de::Id::CVehicle_SpecialHydraulicWheels0)) return;
    constexpr int kModels[8] = {496, 432, 593, 525, 445, 463, 487, 567};  // Blista, Rhino, Dodo, Tow Truck, Admiral, Freeway, Maverick, Savanna
    static int car[8];
    static uint64_t since = 0, t0 = 0, lastLog = 0;
    static bool dmgDone = false, fixDone = false;
    uint64_t now = NowMs();
    CPlayerPed* me = FindPlayerPed(0);
    if (Net().IsHost() && !t0 && std::any_of(Players::Instance().All().begin(), Players::Instance().All().end(),
                                             [](auto& kv) { return kv.second.ped != nullptr; })) {
        if (!since) since = now;
        bool loaded = true;
        for (int m : kModels) loaded = (IsModelLoaded(m) || LoadModelNow(m)) && loaded;
        Cmd(0x06E9).I(1087).Run();                       // REQUEST_VEHICLE_MOD: hydraulics
        loaded = Cmd(0x06EA).I(1087).Run() && loaded;    // HAS_VEHICLE_MOD_LOADED
        if (now - since >= 3000 && loaded) {
            CVector p = me->GetPosition();
            for (int i = 0; i < 8; ++i)
                Cmd(0x00A5).I(kModels[i]).F(p.x + 14.0f * (i + 1)).F(p.y + 8.0f).F(p.z + 1.0f).Out(&car[i]).Run();  // CREATE_CAR
            t0 = now;
            LOGI("E2E polish: host spawned the vehicles");
        }
    }
    if (t0) {
        CVehicle* v[8];
        for (int i = 0; i < 8; ++i) v[i] = GetVehicle(car[i]);
        if (std::all_of(v, v + 8, [](CVehicle* x) { return x != nullptr; }) && now - t0 > 3000) {
            Field<uint32_t>(v[0], 0x80C) = 45;                                          // horn counter: a honk
            Field<float>(v[1], 0xCC8) = 1.2f, Field<float>(v[1], 0xCCC) = 0.4f;        // turret
            v[2]->PlaneGear() = 1.0f, Field<uint8_t>(v[2], 0xD5C) = 1;                // landing gear up
            Field<uint8_t>(v[6], 0xDA1) = 1, Field<float>(v[6], 0xD7C) = 100.0f;       // heli searchlight on, pointing at (100, 50, 5)
            Field<float>(v[6], 0xD80) = 50.0f, Field<float>(v[6], 0xD84) = 5.0f, Field<float>(v[6], 0xD88) = 0.8f;
            if (!dmgDone) {
                dmgDone = true;
                uint8_t* dm = (uint8_t*)v[0] + 0x8A8 + 4;
                dm[5] = 3;                         // door 0 missing
                dm[12] = 1;                        // a light broken (the dword at struct +16)
                dm[16] = 0x20;                     // panel 1 bashed (4 bits each, low nibble first)
                CallVirtual<void>(v[0], 58);       // SetupDamageAfterLoad: the visuals follow
                Field<uint8_t>(v[5], 0xB2C) = 1;   // bike: front tyre burst
#ifdef __ANDROID__  // SetTowLink: CAutomobile vtable slot 68 there
                LOGI("E2E polish: tow link %d", (int)CallVirtual<bool>(v[4], 68, v[3], true));  // hooked and put at the hitch
#else
                LOGI("E2E polish: tow link %d", (int)CallVirtual<bool>(v[4], 69, v[3], true));  // hooked and put at the hitch
#endif
                int dummy = 0;
                Cmd(0x06E7).I(car[7]).I(1087).Out(&dummy).Run();  // ADD_VEHICLE_MOD: hydraulics
            }
            if (!fixDone && now - t0 > 14000) {
                fixDone = true;
                CallVirtual<void>(v[0], 57);  // Fix
                Field<uint16_t>(v[5], 0xB2C) = 0;
                LOGI("E2E polish: host mended the car");
            }
        }
    }
    if (!log || now - lastLog < 1000) return;  // the log is written at the end of the frame, after the mirrors were given their state
    lastLog = now;
    for (auto& [id, nv] : m_byId) {
        if (!Alive(nv) || std::find(std::begin(kModels), std::end(kModels), (int)nv.model) == std::end(kModels)) continue;
        if (nv.model == 567 && IsMirror(nv)) SetHydraulics(nv.veh, 0.0f, 100.0f);  // no remote driver here: a stick pushed forward
        CVehicle* x = nv.veh;
        char hex[41];
        for (int i = 0; i < 20; ++i) snprintf(hex + i * 2, 3, "%02x", Field<uint8_t>(x, 0x8A8 + 4 + i));
        LOGD("POLISH %s model=%d dmg=%s tyres=%d,%d counter=%u audio=%d turret=%.2f,%.2f gear=%.2f,%d tower=%d light=%d,%.2f,%.1f hyd=%d,%d,%.2f",
             IsMirror(nv) ? "mirror" : "own", nv.model, hex, Field<uint8_t>(x, 0xB2C), Field<uint8_t>(x, 0xB2D), Field<uint32_t>(x, 0x80C),
             Field<uint8_t>(x, 0x1A8 + 266), Field<float>(x, 0xCC8), Field<float>(x, 0xCCC), x->PlaneGear(), Field<uint8_t>(x, 0xD5C),
             Field<void*>(x, 0x7A0) != nullptr, Field<uint8_t>(x, 0xDA1), Field<float>(x, 0xD88), Field<float>(x, 0xD7C),
             (Field<uint32_t>(x, 0x5C0) & 0x20000) != 0, Field<int8_t>(x, 0x6F7),
             Field<int8_t>(x, 0x6F7) >= 0 && Field<int8_t>(x, 0x6F7) < 4 && game::de::Has(game::de::Id::CVehicle_SpecialHydraulicWheels0) ? Ref<float>(DE(CVehicle_SpecialHydraulicWheels0) + Field<int8_t>(x, 0x6F7) * 0x28 + 4) : -1.0f);
    }
}

// One line per half second under verbose_log: the E2E reads it
void Vehicles::LogSummary() {
    if (!Cfg().verboseLog || NowMs() - m_lastSummary < 500) return;
    m_lastSummary = NowMs();
    CPlayerPed* me = FindPlayerPed(0);
    if (CVehicle* v = me->InVehicle() ? me->Vehicle() : nullptr) {
        CVector p = v->GetPosition();
        NetVehicle* nv = Find(v);
        LOGD("VEHICLES me veh=%04X model=%d pos=%.2f,%.2f,%.2f speed=%.2f driver=%d", nv ? nv->netId : 0, v->ModelIndex(), p.x, p.y, p.z,
             v->MoveSpeed().Length() * 50.0f, v->Driver() == me);
    }
    for (auto& [id, nv] : m_byId) {
        if (!IsMirror(nv) || !Alive(nv)) continue;
        CVector p = nv.veh->GetPosition();
        RemotePlayer* rp = Players::Instance().FindByPed(nv.veh->Driver());
        LOGD("VEHICLES mirror veh=%04X model=%d pos=%.2f,%.2f,%.2f state=%.2f,%.2f,%.2f driver_remote=%d", id, nv.model, p.x, p.y, p.z,
             nv.state.pos.x, nv.state.pos.y, nv.state.pos.z, rp != nullptr);
    }
}

// E2E: what the radar's zoom reads (the speed of the player's vehicle), once before the game's physics step (right after the
// mirrors were given their speed) and once after it
void Vehicles::RideLog(bool pre) {
    static const bool on = getenv("SACOOP_E2E_RIDE") != nullptr;
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* v = on && me && me->InVehicle() ? me->Vehicle() : nullptr;
    if (!v) return;
    NetVehicle* nv = Find(v);
    bool mirror = nv && IsMirror(*nv);
    LOGD("E2E ride speed %s %s %.2f net=%.2f frozen=%d dt=%.2f", pre ? "pre" : "post", mirror ? "mirror" : "own", v->MoveSpeed().Length() * 50.0f,
         mirror && nv->hasState ? nv->state.vel.Length() : -1.0f, (v->PhysicalFlags() & 0x2000) != 0, TimeStep());
}

}  // namespace coop
