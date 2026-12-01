// The safe houses' garages keep the cars left in them: the partner's game asks the host's to keep and bring out cars
// (see "the cars a safe house keeps"). The doors of the shops (Pay 'n' Spray, bomb shops, mod shops) move in both games
// as in the game of the player who uses the garage (see HookGarageUpdate). The partner's game sends the stored records of
// its cars; the host's game keeps them in the store's places and lists whose they are. The garages are shared (the
// players' choice, 02.11): when a garage opens for a partner, every car it keeps there goes out in the partner's game.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/player/Players.h"
#include "entities/session/Flow.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"
#include "shared/ui/chat/Chat.h"

namespace coop {

namespace {
using namespace game;
using game::script::Cmd;

// DE: CGarages::aGarages[50], 0x11C bytes each (1.0: 0xD8). Fields as in 1.0 up to +0x34: corner x,y,z +0..+8, direction A
// +0xC/+0x10, direction B +0x14/+0x18, top z +0x1C, width along A +0x20, along B +0x24, box coords +0x28..+0x34; then
// everything after is 4 bytes further than 1.0: name +0x48, type +0x50, door state +0x51 (CGarages::Update tests +0x50,
// CloseHideOutGaragesBeforeSave sub_14109B0B0 clears +0x51)
constexpr size_t kGarageSize = 0x11C;
constexpr int kMaxGarages = 50;
uint8_t TypeOf(void* g) { return Field<uint8_t>(g, 0x50); }
uint8_t& DoorState(void* g) { return Field<uint8_t>(g, 0x51); }
std::string NameOf(void* g) { return std::string(Field<char[8]>(g, 0x48), strnlen(Field<char[8]>(g, 0x48), 8)); }

// CGarage::IsPointInsideGarage: the point lies between the floor and the top inside the box spanned by the two directions
bool Inside(void* g, const CVector& p) {
    float x = p.x - Field<float>(g, 0x00), y = p.y - Field<float>(g, 0x04);
    float a = x * Field<float>(g, 0x0C) + y * Field<float>(g, 0x10), b = x * Field<float>(g, 0x14) + y * Field<float>(g, 0x18);
    return p.z >= Field<float>(g, 0x08) && p.z <= Field<float>(g, 0x1C) && a >= 0 && a <= Field<float>(g, 0x20) && b >= 0 &&
           b <= Field<float>(g, 0x24);
}

// ---------------------------------------------------------------- the cars a safe house keeps
// The safe houses' garages keep the cars left in them (CGarages::aCarsInSafeHouses: 4 CStoredCar of 0x40 B a house, the
// house = FindSafeHouseIndexForGarageType(garage type)). They are part of the host's world and its save, and the partner's
// game loads that world again and again (story progress), so the partner's game neither puts cars away nor brings any
// out: both games doing it made every kept car twice, and a car the partner had put away was gone with the next world.
// The partner's game asks the host's instead. When a garage closes behind a car of the partner's, the host's game keeps
// it (as it would its own) and the partner's lets it go. When a garage opens for the partner, the host's game hands over
// what it keeps there and the partner's brings the cars out (where the partner is, the ground is loaded). The host's
// snapshots of its world for the partners are saves too: they no longer slam an open garage shut on the cars in it.
// DE: CGarage::Update restores inline: CGarage::PositionStoredCars (once per opening), then CStoredCar::RestoreCar per
// populated slot, then CWorld::Add + PlaceOnRoadProperly. The partner's game skips the whole step at its first call.
constexpr int kStoredCars = 4;
constexpr size_t kStoredCarSize = 0x40;
constexpr int kE2eModel = 411;  // E2E: the car the host's garage keeps
enum : uint8_t { GARAGE_STORE = 1, GARAGE_KEPT = 2, GARAGE_BRING_OUT = 3, GARAGE_CARS = 4, GARAGE_BACK = 5, GARAGE_COUNT = 6 };
constexpr int kHouses = 20;  // CGarages::aCarsInSafeHouses
bool g_handOver = false;  // the rows for all this are resolved

bool IsHideout(uint8_t t) { return (t >= 16 && t <= 18) || (t >= 24 && t <= 32) || (t >= 39 && t <= 42) || t == 45; }
void* GarageAt(int i) { return i >= 0 && i < kMaxGarages ? (void*)(DE(CGarages_aGarages) + (uintptr_t)i * kGarageSize) : nullptr; }
uint8_t IndexOf(void* g) { return (uint8_t)(((uintptr_t)g - DE(CGarages_aGarages)) / kGarageSize); }
uint8_t* StoreOf(void* g) {
    return (uint8_t*)(DE(CGarages_aCarsInSafeHouses) +
                      (uintptr_t)Call<int>(DE(CGarages_FindSafeHouseIndexForGarageType), (int)TypeOf(g)) * 0x100);
}
uint16_t& ModelOf(uint8_t* car) { return Ref<uint16_t>((uintptr_t)car + 0x12); }  // CStoredCar::m_wModelIndex, 0 = empty
uint8_t* FreeSlot(uint8_t* store) {
    for (int k = 0; k < kStoredCars; ++k)
        if (!ModelOf(store + k * kStoredCarSize)) return store + k * kStoredCarSize;
    return nullptr;
}

// the partner's game in the host's world: its garages keep nothing of their own
bool Partner() { return Net().Online() && !Net().IsHost() && flow::InHostWorld(); }

bool Occupied(CVehicle* v) {
    if (v->Driver()) return true;
    for (int i = 0; i < 8; ++i)
        if (v->Passengers()[i]) return true;
    return false;
}

void AskBringOut(void* garage) {
    if (!core::IsPlayerReady()) return;  // a world loading
    Writer w(proto::G_GARAGE);
    w.U8(GARAGE_BRING_OUT);
    w.U8(IndexOf(garage));
    Net().Send(proto::CH_RELIABLE, w);
}

// host: the partners' cars in its stores. Their records lie in the store's places like the host's own (the host's save
// keeps them), these say whose they are, for this session: a loaded world brings the host's cars only.
struct PartnerCar {
    uint8_t owner;
    std::array<uint8_t, kStoredCarSize> record;
};
std::map<uint8_t*, std::vector<PartnerCar>> g_partnerCars;  // by the store (a house's 4 places)
std::map<int, uint64_t> g_askedMs;                          // partner: our cars (by handle) asked to be kept, when
uint8_t* g_putBack = nullptr;                               // host: the store whose partner records CGarage::Update's restore skipped

size_t PartnerCount(uint8_t* store) {
    auto it = g_partnerCars.find(store);
    return it == g_partnerCars.end() ? 0 : it->second.size();
}

// The game's own restore and clear-out of a house's garage see the host's cars only: the partners' records are out of
// the places while they run, and back in free places after. The clear-out empties all four places first and rebuilds
// them from the cars standing inside: a partner's car taken in while the host's door stood open was wiped when it shut.
void TakePartnersOut(uint8_t* store) {
    auto it = g_partnerCars.find(store);
    if (it == g_partnerCars.end()) return;
    for (int k = 0; k < kStoredCars; ++k) {
        uint8_t* place = store + k * kStoredCarSize;
        for (const PartnerCar& c : it->second)
            if (ModelOf(place) && !memcmp(place, c.record.data(), kStoredCarSize)) {
                memset(place, 0, kStoredCarSize);
                break;
            }
    }
}
void PutPartnersBack(uint8_t* store) {
    auto it = g_partnerCars.find(store);
    if (it == g_partnerCars.end()) return;
    for (auto c = it->second.begin(); c != it->second.end();) {
        if (uint8_t* place = FreeSlot(store)) {
            memcpy(place, c->record.data(), kStoredCarSize);
            ++c;
        } else {
            LOGW("A garage's store is full: a car of player %d no longer in it", c->owner);
            c = it->second.erase(c);
        }
    }
}
// the records the game's restore brought out (it clears a place's model for each car it made): out of the list too, or
// the next clear-out put them back while their cars stood in the garage, and they came out twice
void ForgetTakenOut(uint8_t* store) {
    auto it = g_partnerCars.find(store);
    if (it == g_partnerCars.end()) return;
    std::erase_if(it->second, [store](const PartnerCar& c) {
        for (int k = 0; k < kStoredCars; ++k)
            if (!memcmp(store + k * kStoredCarSize, c.record.data(), kStoredCarSize)) return false;
        return true;
    });
}


// Copies of the other players' cars in the host's garage when its door shuts: the clear-out skips mission cars
// (CreatedBy 2, DE +0x780), so they pass for mission cars while it runs. It put them away and deleted them while their
// owners still had them, and each opening brought one more out (#27).
std::vector<std::pair<CVehicle*, uint8_t>> PassCopiesAsMission(void* garage) {
    std::vector<std::pair<CVehicle*, uint8_t>> marked;
    CPoolHeader* pool = VehiclePool();
    for (int i = 0; pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = (CVehicle*)(pool->objects + (size_t)i * kVehiclePoolElemSize);
        NetVehicle* nv = Vehicles::Instance().Find(v);
        if (!nv || !Vehicles::Instance().IsMirror(*nv) || v->CreatedBy() == 2 || !Inside(garage, v->GetPosition())) continue;
        marked.push_back({v, v->CreatedBy()});
        v->CreatedBy() = 2;  // CVehicle::m_nCreatedBy: MISSION_VEHICLE, the counters untouched
    }
    return marked;
}
void Unmark(const std::vector<std::pair<CVehicle*, uint8_t>>& marked) {
    for (auto& [v, by] : marked)
        if (IsVehicleValid(v)) v->CreatedBy() = by;
}

// What StoreAndRemoveCarsForThisHideOut would put away of ours goes to the host's store as the store's own records
// (CStoredCar::StoreCar here): the host's game needs no copy of the car, which it had only within 170 m of its player,
// and the car stays here until the host has it.
void AskToKeep(void* garage) {
    if (!core::IsPlayerReady()) return;  // a world loading: nothing of ours in it
    CPoolHeader* pool = VehiclePool();
    std::vector<std::pair<int, std::array<uint8_t, kStoredCarSize>>> cars;
    for (int i = 0; pool && i < pool->size && cars.size() < kStoredCars; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = (CVehicle*)(pool->objects + (size_t)i * kVehiclePoolElemSize);
        NetVehicle* nv = Vehicles::Instance().Find(v);
        int h = GetVehicleRef(v);
        if ((nv && Vehicles::Instance().IsMirror(*nv)) || v->CreatedBy() == 2 || Occupied(v) || !Inside(garage, v->GetPosition()) ||
            (g_askedMs.count(h) && NowMs() - g_askedMs[h] < 5000))
            continue;
        std::array<uint8_t, kStoredCarSize> rec{};
        Call<void>(DE(CStoredCar_StoreCar), (void*)rec.data(), (void*)v);
        if (!ModelOf(rec.data())) continue;
        cars.push_back({h, rec});
        g_askedMs[h] = NowMs();
    }
    if (cars.empty()) return;
    Writer w(proto::G_GARAGE);
    w.U8(GARAGE_STORE);
    w.U8(IndexOf(garage));
    w.U8((uint8_t)cars.size());
    for (auto& [h, rec] : cars) {
        w.I32(h);
        w.Bytes(rec.data(), kStoredCarSize);
    }
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("Garage %s: %zu car(s) of ours go to the host's store", NameOf(garage).c_str(), cars.size());
}

using StoreFn = int64_t (*)(void*, void*);
#ifdef __ANDROID__  // StoreAndRemoveCarsForThisHideOut(CStoredCar*, int max): both callers pass 4 (`mov w2,#0x4`)
using StoreMaxFn = int64_t (*)(void*, void*, int);
StoreMaxFn g_origStoreMax = nullptr;
int64_t OrigStore(void* g, void* store) { return g_origStoreMax(g, store, kStoredCars); }
StoreFn g_origStore = &OrigStore;
#else
StoreFn g_origStore = nullptr;
#endif
// the host's own clear-out: its cars into the places the partners' do not hold, the copies of theirs left alone. DE's has
// no slot limit (it empties all four places and stores up to four), so it runs on a scratch store and the host's cars
// that fit beside the partners' records are copied over.
void HostStore(void* garage, uint8_t* store) {
    if (!Net().Online()) {
        g_origStore(garage, store);
        return;
    }
    int room = kStoredCars - (int)PartnerCount(store);
    TakePartnersOut(store);
    auto marked = PassCopiesAsMission(garage);
    uint8_t scratch[kStoredCars * kStoredCarSize];
    g_origStore(garage, scratch);
    Unmark(marked);
    memset(store, 0, sizeof scratch);
    for (int k = 0; k < room && k < kStoredCars; ++k) memcpy(store + k * kStoredCarSize, scratch + k * kStoredCarSize, kStoredCarSize);
    PutPartnersBack(store);
}
int64_t HookStore(void* garage, void* store) {  // StoreAndRemoveCarsForThisHideOut: the door closed / before a save
    if (Partner()) {
        AskToKeep(garage);
        return 0;
    }
    HostStore(garage, (uint8_t*)store);
    return 0;
}

StoreFn g_origPosition = nullptr;
int64_t HookPosition(void* garage, void* store) {  // CGarage::Update: a hideout opens, its cars come out
    if (!Partner()) {  // every car kept here comes out, the partners' too (shared garages)
        int64_t r = g_origPosition(garage, store);
        ForgetTakenOut((uint8_t*)store);
        return r;
    }
    for (int k = 0; k < kStoredCars; ++k) ModelOf((uint8_t*)store + k * kStoredCarSize) = 0;  // this game's copy of the host's: not ours to restore
    AskBringOut(garage);
    return 0;  // nothing to wait for here: the door opens at once
}

std::vector<std::pair<uint8_t*, std::array<uint8_t, kStoredCarSize>>> g_forSave;
bool RecordNear(const uint8_t* store, int model, const CVector& p) {
    for (int k = 0; k < kStoredCars; ++k) {
        const uint8_t* rec = store + k * kStoredCarSize;
        if (ModelOf((uint8_t*)rec) == model && (Ref<CVector>((uintptr_t)rec) - p).Length() < 2.0f) return true;  // m_vPosn
    }
    return false;
}
void KeepCopiesForSave() {
    CPoolHeader* pool = VehiclePool();
    for (int i = 0; pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = (CVehicle*)(pool->objects + (size_t)i * kVehiclePoolElemSize);
        NetVehicle* nv = Vehicles::Instance().Find(v);
        if (!nv || !Vehicles::Instance().IsMirror(*nv) || nv->script || Occupied(v)) continue;
        CVector p = v->GetPosition();
        void* g = nullptr;
        for (int k = 0; !g && GarageAt(k); ++k)
            if (IsHideout(TypeOf(GarageAt(k))) && Inside(GarageAt(k), p)) g = GarageAt(k);
        // its record is there already: the other game put the car away a moment ago, and its copy is not gone yet
        if (!g || RecordNear(StoreOf(g), v->ModelIndex(), p)) continue;
        uint8_t* place = FreeSlot(StoreOf(g));
        if (!place) {
            LOGW("Garage %s is full: a car of player %d there is not in the save", NameOf(g).c_str(), nv->owner);
            continue;
        }
        Call<void>(DE(CStoredCar_StoreCar), (void*)place, (void*)v);
        if (nv->crashProofHere) place[0x10] &= (uint8_t)~8u;  // m_nStoredCarFlags: collision-proof as a copy only
        g_forSave.push_back({StoreOf(g), {}});
        memcpy(g_forSave.back().second.data(), place, kStoredCarSize);
    }
    if (!g_forSave.empty()) LOGI("The save keeps %zu car(s) of garages opened in the other games", g_forSave.size());
}

using CloseFn = int64_t (*)();
CloseFn g_origCloseBeforeSave = nullptr;
int64_t HookCloseBeforeSave() {  // CGarages::CloseHideOutGaragesBeforeSave, by the saves
    if (core::SavingSnapshot()) return 0;  // the partners' copy of the world: an open garage stays open with its cars
    int64_t r = g_origCloseBeforeSave();
    if (Net().Online() && Net().IsHost()) KeepCopiesForSave();
    return r;
}

using SaveFn = bool (*)();
SaveFn g_origGaragesSave = nullptr;
bool HookGaragesSave() {
    bool ok = g_origGaragesSave();
    for (auto& [store, rec] : g_forSave)
        for (int k = 0; k < kStoredCars; ++k)
            if (uint8_t* place = store + k * kStoredCarSize; !memcmp(place, rec.data(), kStoredCarSize)) {
                memset(place, 0, kStoredCarSize);
                break;
            }
    g_forSave.clear();
    return ok;
}

std::array<int8_t, kHouses> g_sentCount;
void SendCount(void* g) {
    uint8_t* store = StoreOf(g);
    int house = Call<int>(DE(CGarages_FindSafeHouseIndexForGarageType), (int)TypeOf(g));
    if (house < 0 || house >= kHouses) return;
    int n = 0;
    for (int k = 0; k < kStoredCars; ++k) n += ModelOf(store + k * kStoredCarSize) != 0;
    if (n == g_sentCount[house]) return;
    g_sentCount[house] = (int8_t)n;
    Writer w(proto::G_GARAGE);
    w.U8(GARAGE_COUNT);
    w.U8((uint8_t)house);
    w.U8((uint8_t)n);
    Net().Send(proto::CH_RELIABLE, w);
}



// What CStoredCar::RestoreCar can make here: it asks the streamer for the model and every part unchecked (a model of a mod
// this game lacks crashes it), and CVehicle::SetRemap reads the model's four paintjobs at the index.
bool Restorable(const uint8_t* car) {
    if (!IsVehicleModel(Ref<uint16_t>((uintptr_t)car + 0x12))) return false;  // m_wModelIndex
    for (int i = 0; i < 15; ++i) {  // m_awCarMods, -1 for none
        int part = Ref<int16_t>((uintptr_t)car + 0x14 + (uintptr_t)i * 2);
        if (part != -1 && !IsValidModel(part)) return false;
    }
    int8_t paintjob = Ref<int8_t>((uintptr_t)car + 0x3A);
    return paintjob >= -1 && paintjob < 4;
}

// the restore loop of CGarage::Update on records: a car that comes out is cleared from them
void RestoreCars(void* garage, uint8_t* cars) {
    Call<int64_t>(DE(CGarage_PositionStoredCars), garage, (void*)cars);
    for (int k = 0; k < kStoredCars; ++k) {
        uint8_t* c = cars + k * kStoredCarSize;
        if (!ModelOf(c)) continue;
        auto* v = Call<CVehicle*>(DE(CStoredCar_RestoreCar), (void*)c);
        if (!v) continue;
        Field<uint8_t>(v, 0x675) |= 0x20;  // as the game's loop sets it
        WorldAdd(v);
        int type = Field<int32_t>(v, 0x894);  // m_nVehicleType: 0 automobile, 9 bike
        if (type == 0) Call<void>(DE(CAutomobile_PlaceOnRoadProperly), (void*)v);
        else if (type == 9) Call<void>(DE(CBike_PlaceOnRoadProperly), (void*)v);
        ModelOf(c) = 0;
    }
}

// host: a partner's record into a free place of the store, and on its list
bool KeepForPartner(uint8_t* store, uint8_t owner, const uint8_t* rec) {
    uint8_t* place = Restorable(rec) ? FreeSlot(store) : nullptr;
    if (!place) return false;
    memcpy(place, rec, kStoredCarSize);
    PartnerCar c{owner, {}};
    memcpy(c.record.data(), rec, kStoredCarSize);
    g_partnerCars[store].push_back(c);
    return true;
}

void Handle(uint8_t from, Reader& r) {
    uint8_t op = r.U8(), index = r.U8();
    if (op == GARAGE_COUNT) {  // index: a house. Only the host's game sends it: the 1.0 partner's game checks its full store with it
        // Limitation: DE's CGarage::Update counts a house's cars inline (5 sites), nothing to hook: the count is ignored here
        r.U8();
        return;
    }
    void* g = GarageAt(index);
    if (!r.Ok() || from == Net().MyId() || !g || !IsHideout(TypeOf(g)) || !core::IsPlayerReady()) return;
    if (op == GARAGE_STORE && Net().IsHost()) {
        uint8_t n = r.U8(), *store = StoreOf(g);
        std::vector<int32_t> kept;
        bool full = false;
        for (int i = 0; i < n && i < kStoredCars; ++i) {
            int32_t h = r.I32();
            std::vector<uint8_t> rec = r.Bytes(kStoredCarSize);
            if (!r.Ok() || rec.size() != kStoredCarSize) break;
            if (KeepForPartner(store, from, rec.data())) kept.push_back(h);
            else full = true;
        }
        Writer w(proto::G_GARAGE);
        w.U8(GARAGE_KEPT);
        w.U8(index);
        w.U8((uint8_t)kept.size());
        for (int32_t h : kept) w.I32(h);
        w.U8(full ? 1 : 0);
        w.U8(from);  // the handles are that game's

        Net().Send(proto::CH_RELIABLE, w);
        LOGI("Garage %s keeps %zu car(s) of player %d%s", NameOf(g).c_str(), kept.size(), from, full ? " (no room for more)" : "");
    } else if (op == GARAGE_KEPT && from == Net().HostId() && !Net().IsHost()) {
        uint8_t n = r.U8();
        std::vector<int32_t> kept;
        for (int i = 0; i < n && i < kStoredCars; ++i) kept.push_back(r.I32());
        bool full = r.U8() != 0;
        if (r.U8() != Net().MyId() || !r.Ok()) return;

        int gone = 0;
        for (int32_t h : kept) {
            g_askedMs.erase(h);
            CVehicle* v = GetVehicle(h);
            if (!v || !IsVehicleValid(v) || Occupied(v)) continue;
            // Limitation: upstream StopEntering(v) here (flush an enter-car task aimed at v) has no DE helper yet, docs/de/followups.md
            Cmd(0x00A6).I(h).Run();  // DELETE_CAR: the vehicle sync tells the host's game it is gone
            ++gone;
        }
        if (full) ui::TheChat().AddSystem(TR("Гараж хоста полон: машина осталась снаружи.", "The host's garage is full: the car stays outside."));
        LOGI("Garage %s: the host keeps %d car(s) of ours now%s", NameOf(g).c_str(), gone, full ? ", no room for more" : "");
    } else if (op == GARAGE_BRING_OUT && Net().IsHost()) {  // every car kept here goes to its game, ours too: out of our store
        uint8_t* store = StoreOf(g);
        std::vector<std::array<uint8_t, kStoredCarSize>> cars;
        for (int k = 0; k < kStoredCars; ++k) {
            uint8_t* place = store + k * kStoredCarSize;
            if (!ModelOf(place)) continue;
            memcpy(cars.emplace_back().data(), place, kStoredCarSize);
            memset(place, 0, kStoredCarSize);
        }
        g_partnerCars.erase(store);
        if (cars.empty()) return;
        Writer w(proto::G_GARAGE);
        w.U8(GARAGE_CARS);
        w.U8(index);
        w.U8(from);  // they come out in that game alone
        w.U8((uint8_t)cars.size());
        for (auto& c : cars) w.Bytes(c.data(), kStoredCarSize);
        Net().Send(proto::CH_RELIABLE, w);
        LOGI("Garage %s opened for player %d: %zu car(s) go out there", NameOf(g).c_str(), from, cars.size());
    } else if (op == GARAGE_CARS && from == Net().HostId() && !Net().IsHost()) {
        if (r.U8() != Net().MyId()) return;
        uint8_t n = r.U8(), cars[kStoredCars * kStoredCarSize] = {};
        for (int k = 0; k < n && k < kStoredCars; ++k) {
            std::vector<uint8_t> c = r.Bytes(kStoredCarSize);
            if (c.size() == kStoredCarSize) memcpy(cars + k * kStoredCarSize, c.data(), kStoredCarSize);
        }
        if (!r.Ok()) return;
        uint8_t kept[kStoredCars * kStoredCarSize] = {};  // cars this game cannot make: they stay the host's as they are
        for (int k = 0; k < kStoredCars; ++k) {
            uint8_t* c = cars + k * kStoredCarSize;
            int model = ModelOf(c);
            if (!model) continue;
            // CStoredCar::RestoreCar makes nothing of a model not in memory yet (it only asks for it)
            if (Restorable(c)) LoadModelNow(model);
            else std::swap_ranges(c, c + kStoredCarSize, kept + k * kStoredCarSize);
        }
        RestoreCars(g, cars);  // the cars are ours
        // what could not come out goes back into the host's store
        Writer w(proto::G_GARAGE);
        w.U8(GARAGE_BACK);
        w.U8(index);
        std::vector<uint8_t*> left;
        for (int k = 0; k < kStoredCars; ++k) {
            if (ModelOf(cars + k * kStoredCarSize)) left.push_back(cars + k * kStoredCarSize);
            if (ModelOf(kept + k * kStoredCarSize)) left.push_back(kept + k * kStoredCarSize);
        }
        if (!left.empty()) {
            w.U8((uint8_t)left.size());
            for (uint8_t* c : left) w.Bytes(c, kStoredCarSize);
            Net().Send(proto::CH_RELIABLE, w);
        }
        LOGI("Garage %s: %d car(s) of the host's store out here, %zu back", NameOf(g).c_str(), n - (int)left.size(), left.size());
    } else if (op == GARAGE_BACK && Net().IsHost()) {
        uint8_t n = r.U8(), *store = StoreOf(g);
        int back = 0;
        for (int k = 0; k < n && k < kStoredCars; ++k) {
            std::vector<uint8_t> c = r.Bytes(kStoredCarSize);
            if (r.Ok() && c.size() == kStoredCarSize && KeepForPartner(store, from, c.data())) ++back;
        }
        LOGI("Garage %s: %d car(s) back in the store", NameOf(g).c_str(), back);
    }
}

// ---------------------------------------------------------------- doors of the shops
// CGarage::Update moves a shop's door for this game's player only: the other game's Pay 'n' Spray stood open while the
// player inside had it shut, and a mod shop stayed shut in front of the other player's car. The game whose player uses
// a garage drives its door in both games; the other one slides its door as a script's garage (type 19) does, with the
// door's sound and collision but no respray, bomb, money, wanted level or frozen controls there.
enum : uint8_t { DOOR_SHUT = 0, DOOR_OPEN = 1, DOOR_NONE = 2 };  // NONE: the sender's door follows ours
enum : uint8_t { STATE_CLOSED = 0, STATE_OPEN = 1, STATE_CLOSING = 2, STATE_OPENING = 3, STATE_OPEN_WAITING = 4 };
struct Door {
    uint8_t remote = DOOR_NONE, from = 0;  // the other game's door
    uint8_t sent = 0xFF;                   // ours, as last sent
    bool mirroring = false;                // ours follows the other game's
    bool forOther = false;                 // a safe house's: held open here for the other player
    bool lifted = false;                   // and its door lifted while shut, to go down again after
};
Door g_doors[kMaxGarages];
bool g_hooked = false;
bool g_hideoutRows = false;  // the rows HideoutUpdate calls are resolved

// The doors a script opens and shuts (mission garages, the burglary lockup BURG_LK, the script-controlled ones): during
// the host's story mission they are its mission's, and the partner's followed nothing. "Home Invasion" opens the
// lockup for the van: shut in the partner's game, the van's copy was driven into it and the partner fell through.
bool ScriptDoor(uint8_t t) { return t == 1 || t == 14 || t == 15 || (t >= 19 && t <= 21) || t == 23; }
bool DoorShared(uint8_t t) { return (t >= 2 && t <= 5) || (t >= 36 && t <= 38) || ScriptDoor(t); }  // + bomb shops, Pay 'n' Spray, mod shops

// whose game drives the door: the player's whose car is in the garage, else of the players within 30 m (a mod shop
// keeps its door open that near) one in a car before one on foot, the nearer of two alike (the host's when they are
// about as near); nobody near: each game its own. Both games come to the same answer.
bool Theirs(void* g, uint8_t from) {
    // a script's door: the host's mission drives it in both games, and so does the script of a joint side activity this
    // game takes part in (BURGJB opens its lockup for the van the partner drives, shut here: 01.11); out of those each
    // game's own scripts do
    if (ScriptDoor(TypeOf(g)))
        return (!Net().IsHost() && from == Net().HostId() && HostMissionRecent(0)) || (from != 0xFF && from == SideLeader());
    const RemotePlayer* rp = Players::Instance().Get(from);
    CPlayerPed* me = FindPlayerPed(0);
    if (!rp || !rp->hasState || !me) return false;
    CVehicle* car = FindPlayerVehicle();
    bool theyRide = rp->mode != RemotePlayer::Mode::OnFoot, theyOut = rp->state.area != 0;  // the garages are outdoors
    // our car inside: ours to drive, unless we only ride in it (FindPlayerVehicle counts a passenger): the passenger's
    // Pay 'n' Spray resprayed the copy and took the passenger's $100 too, its bomb shop armed it for $500
    if (car && Inside(g, car->GetPosition())) return car->Driver() != FindPlayerPed(0);
    if (theyRide && !theyOut && Inside(g, rp->state.pos)) return true;
    CVector c{(Field<float>(g, 0x28) + Field<float>(g, 0x2C)) / 2, (Field<float>(g, 0x30) + Field<float>(g, 0x34)) / 2,
              Field<float>(g, 0x08)};  // the middle of its box (m_fLeftCoord..m_fBackCoord), on the floor
    float mine = me->AreaCode() ? 1e9f : (me->GetPosition() - c).Length();
    float theirs = theyOut ? 1e9f : (rp->state.pos - c).Length();
    if (mine > 30.0f || theirs > 30.0f) return theirs <= 30.0f;
    if ((car != nullptr) != theyRide) return theyRide;
    return theirs + 5.0f < mine || (std::fabs(mine - theirs) <= 5.0f && from == Net().HostId());
}

using GarageUpdateFn = int64_t (*)(void*, int);
GarageUpdateFn g_origGarageUpdate = nullptr;

// A safe house's door opens for this game's player only (CGarage::Update reads FindPlayerCoors and FindPlayerVehicle), and
// a door that opens up is solid whenever it is not open, from the moment it starts to shut (m_bDoorClosed,
// CObject::ProcessGarageDoorBehaviour). Shut or shutting here, it stood in the other player's way into its garage: the
// copy of its car was pushed out by the door and pulled back by the sync, and shook (Holder, 29.10). While that player
// is at the door as the game asks of its own (in a car within 10 m, on foot within 4 m) it opens here too: a shutting one
// turns back as for our player still inside, an open one stays open, a shut one is only lifted (its store neither comes
// out nor is cleared out when it shuts, which would drop the cars still kept in it).
// DE: flags +0x52 (1.0 +0x4E; CGarage::Update tests 2 at its tail, 8 with the door position +0x38 and sets 0x40 once it
// is up, sub_141095270), door position float +0x38 as in 1.0.
constexpr uint8_t kGarageInactive = 0x02, kDoorOpensUp = 0x08, kDoorClosed = 0x40;  // CGarage::m_nFlags
bool OtherPlayerAt(void* g) {
    for (const auto& [id, rp] : Players::Instance().All()) {
        float r = rp.mode == RemotePlayer::Mode::Driver ? 10.0f : rp.mode == RemotePlayer::Mode::OnFoot ? 4.0f : 0.0f;
        if (rp.hasState && rp.state.area == 0 && r > 0.0f &&
            Call<float>(DE(CGarage_CalcDistToGarageRectangleSquared), g, rp.state.pos.x, rp.state.pos.y) < r * r)
            return true;
    }
    return false;
}
int64_t HideoutUpdate(void* g, int id) {
    if (Net().Online() && Net().IsHost()) SendCount(g);

    uint8_t& state = DoorState(g);
    uint8_t& flags = Field<uint8_t>(g, 0x52);
    bool theirs = Net().Online() && core::IsPlayerReady() && !(flags & kGarageInactive) && OtherPlayerAt(g);
    Door& d = g_doors[id];
    if (theirs != d.forOther) LOGI("Garage %s: %s", NameOf(g).c_str(), theirs ? "open for the other player too" : "ours alone again");
    d.forOther = theirs;
    if (theirs && state == STATE_CLOSING) state = STATE_OPENING;
    uint8_t was = state;
    int64_t r = g_origGarageUpdate(g, id);
    if (g_putBack) PutPartnersBack(g_putBack), g_putBack = nullptr;  // the restore of this update is done
    if (!theirs) {  // lifted for the other player while shut: down again (shut, the game leaves the door where it is)
        if (d.lifted && state == STATE_CLOSED && Field<float>(g, 0x38) > 0.0f) Call<uint8_t>(DE(CGarage_SlideDoorClosed), g);
        else d.lifted = false;
        return r;
    }
    if (was == STATE_OPEN && state == STATE_CLOSING) state = STATE_OPEN;
    else if (state == STATE_CLOSED) Call<uint8_t>(DE(CGarage_SlideDoorOpen), g), d.lifted = true;  // the door alone
    if (flags & kDoorOpensUp) flags &= ~kDoorClosed;                                               // no wall in it meanwhile
    return r;
}

int64_t HookGarageUpdate(void* g, int id) {  // CGarages::Update -> CGarage::Update, every garage
    if (id >= 0 && id < kMaxGarages && g_hideoutRows && IsHideout(TypeOf(g))) return HideoutUpdate(g, id);
    if (id < 0 || id >= kMaxGarages || !DoorShared(TypeOf(g))) return g_origGarageUpdate(g, id);
    Door& d = g_doors[id];
    uint8_t& state = DoorState(g);
    bool on = Net().Online() && core::IsPlayerReady();
    bool theirs = on && d.remote != DOOR_NONE && Theirs(g, d.from);
    int64_t r;
    if (theirs) {
        if (d.remote == DOOR_OPEN ? state != STATE_OPEN : state != STATE_CLOSED)
            state = d.remote == DOOR_OPEN ? STATE_OPENING : STATE_CLOSING;
        uint8_t& type = Field<uint8_t>(g, 0x50);
        uint8_t own = type;
        type = 19;  // GARAGE_SCRIPT_CONTROLLED: its Update only slides the door
        r = g_origGarageUpdate(g, id);
        type = own;
    } else {
        // ours again: left shut, a Pay 'n' Spray or a bomb shop would respray or arm our car wherever it is, take our
        // money and clear our wanted level
        if (d.mirroring && TypeOf(g) >= 2 && TypeOf(g) <= 5 && state != STATE_OPEN && state != STATE_OPENING &&
            state != STATE_OPEN_WAITING)
            state = STATE_OPENING;
        r = g_origGarageUpdate(g, id);
    }
    if (theirs != d.mirroring) LOGI("Garage %s: its door %s", NameOf(g).c_str(), theirs ? "follows the other game" : "is ours again");
    d.mirroring = theirs;
    uint8_t v = theirs ? DOOR_NONE : (state == STATE_OPEN || state == STATE_OPENING || state == STATE_OPEN_WAITING) ? DOOR_OPEN : DOOR_SHUT;
    if (on && v != d.sent) {
        Writer w(proto::G_GARAGE_DOOR);
        w.U8((uint8_t)id);
        w.U8(v);
        Net().Send(proto::CH_RELIABLE, w);
        if (d.sent != 0xFF) LOGD("Garage %s: our door %s", NameOf(g).c_str(), v == DOOR_OPEN ? "open" : v == DOOR_SHUT ? "shut" : "follows");
        d.sent = v;
    }
    return r;
}

void HandleDoor(uint8_t from, Reader& r) {
    uint8_t id = r.U8(), v = r.U8();
    if (!r.Ok() || from == Net().MyId() || id >= kMaxGarages || v > DOOR_NONE) return;
    if (g_doors[id].remote != v && g_doors[id].mirroring)
        LOGD("Garage %d: the other game's door %s", id, v == DOOR_OPEN ? "open" : v == DOOR_SHUT ? "shut" : "follows ours");
    g_doors[id].remote = v;
    g_doors[id].from = from;
}

class Garages : public Module {
public:
    const char* Name() const override { return "Garages"; }
    void OnInstallHooks() override {
        if (!game::de::Has(game::de::Id::CGarages_Update_call) || !game::de::Has(game::de::Id::CGarages_aGarages)) {
            LOGE("Garages: address rows unresolved: shop door sync is off");
            return;
        }
        g_hooked = true;
        g_hideoutRows = game::de::Has(game::de::Id::CGarage_SlideDoorOpen) && game::de::Has(game::de::Id::CGarage_SlideDoorClosed) &&
                        game::de::Has(game::de::Id::CGarage_CalcDistToGarageRectangleSquared);
        if (!g_hideoutRows) LOGE("Garages: the safe house door rows are unresolved: its door is not held open for the other player");
        mem::RedirectCallFn(DE(CGarages_Update_call), &HookGarageUpdate, &g_origGarageUpdate);  // CGarages::Update
        Net().SetHandler(proto::G_GARAGE_DOOR, &HandleDoor);
        using game::de::Id;
        for (Id id : {Id::CGarages_aCarsInSafeHouses, Id::CGarages_FindSafeHouseIndexForGarageType, Id::CStoredCar_RestoreCar,
                      Id::CStoredCar_StoreCar, Id::CGarage_PositionStoredCars, Id::CGarage_Update_PositionStoredCars_call,
                      Id::CGarage_Update_StoreCars_call, Id::CGarages_CloseHideOutGaragesBeforeSave_StoreCars_call,
                      Id::CGarages_CloseHideOutGaragesBeforeSave, Id::CAutomobile_PlaceOnRoadProperly, Id::CBike_PlaceOnRoadProperly})
            if (!game::de::Has(id)) {
                LOGE("Garages: address row #%d unresolved: the safe houses' car hand-over is off", (int)id);
                return;
            }
#ifdef __ANDROID__
        auto hookStore = +[](void* g, void* store, int) { return HookStore(g, store); };
        mem::RedirectCallFn(DE(CGarage_Update_StoreCars_call), hookStore, &g_origStoreMax);
        mem::RedirectCallFn(DE(CGarages_CloseHideOutGaragesBeforeSave_StoreCars_call), hookStore, &g_origStoreMax);
#else
        mem::RedirectCallFn(DE(CGarage_Update_StoreCars_call), &HookStore, &g_origStore);
        mem::RedirectCallFn(DE(CGarages_CloseHideOutGaragesBeforeSave_StoreCars_call), &HookStore, &g_origStore);
#endif
        mem::RedirectCallFn(DE(CGarage_Update_PositionStoredCars_call), &HookPosition, &g_origPosition);
        mem::HookFn(DE(CGarages_CloseHideOutGaragesBeforeSave), &HookCloseBeforeSave, &g_origCloseBeforeSave,
                    "CGarages::CloseHideOutGaragesBeforeSave");
        if (game::de::Has(game::de::Id::CGarages_Save))
            mem::HookFn(DE(CGarages_Save), &HookGaragesSave, &g_origGaragesSave, "CGarages::Save");
        g_sentCount.fill(-1);

        g_handOver = true;
        Net().SetHandler(proto::G_GARAGE, &Handle);
    }
    void OnGameStarted() override {  // a world loaded: what its stores hold is its own
        g_sentCount.fill(-1);

        m_gameStart = NowMs();
        g_partnerCars.clear();
        g_askedMs.clear();
        g_putBack = nullptr;
    }
    void OnPeerJoin(uint8_t) override { g_sentCount.fill(-1); }  // the stores' counts go to it again
    void OnPeerResync(uint8_t) override {  // its world is new: the next update sends every door again
        for (Door& d : g_doors) d.sent = 0xFF;
        g_sentCount.fill(-1);

    }
    void OnPeerLeave(uint8_t id) override {
        for (Door& d : g_doors)
            if (d.from == id) d.remote = DOOR_NONE;
    }
    void OnSessionEnd() override {  // a door that followed the other game is handed back by the next update
        g_partnerCars.clear();  // their records stay in the stores, the host's now (as a loaded world's are)
        g_askedMs.clear();
        for (Door& d : g_doors) d.remote = DOOR_NONE, d.sent = 0xFF;
        g_sentCount.fill(-1);

    }

    // E2E (tools/e2e/worlda.py): SACOOP_E2E_WORLDA=1 prints how many garages this game has and their types once, to show the
    // table's layout is right ("E2E garage: ...": a game's real garages have types 1..45 at +0x50). The server's host
    // then puts a car it makes into the first hideout garage's store; the partner asks for the garage's cars the way its
    // door opening does and prints the cars of that model it has ("E2E garage hand-over: ...").
    void OnPostProcess() override {
        static const bool on = getenv("SACOOP_E2E_WORLDA") != nullptr;
        if (!g_hooked || !on || !core::IsPlayerReady()) return;
        if (!m_printed) {
            m_printed = true;
            int n = 0, shops = 0, hideouts = 0;
            for (int i = 0; i < kMaxGarages; ++i) {
                uint8_t t = TypeOf((void*)(DE(CGarages_aGarages) + (uintptr_t)i * kGarageSize));
                n += t != 0;
                shops += DoorShared(t);
                hideouts += IsHideout(t);
            }
            LOGI("E2E garage: %s %d garages, %d shops, %d hideouts", Net().IsHost() ? "host" : "partner", n, shops, hideouts);
        }
        bool partner = false;
        for (auto& [id, peer] : Net().Peers()) partner |= id != Net().MyId();
        if (!partner) m_partnerSince = 0;
        else if (!m_partnerSince) m_partnerSince = NowMs();
        if (!partner || !g_handOver || NowMs() - m_e2eMs < 2500) return;
        m_e2eMs = NowMs();
        void* g = nullptr;
        for (int i = 0; i < kMaxGarages && !g; ++i)
            if (IsHideout(TypeOf(GarageAt(i)))) g = GarageAt(i);
        CPlayerPed* me = FindPlayerPed(0);
        if (!g || !me || me->AreaCode() != 0) return;
        if (Net().IsHost() && m_e2eStage == 0 && NowMs() - m_partnerSince > 30000) {  // the partner is in the world by then
            m_e2eStage = 1;
            uint8_t* store = StoreOf(g);
            uint8_t* slot = nullptr;
            for (int k = 0; k < kStoredCars && !slot; ++k)
                if (!ModelOf(store + k * kStoredCarSize)) slot = store + k * kStoredCarSize;
            CVector at = me->GetPosition();
            int handle = 0;
            if (slot && LoadModelNow(kE2eModel)) Cmd(0x00A5).I(kE2eModel).F(at.x + 6.0f).F(at.y).F(at.z + 1.0f).Out(&handle).Run();  // CREATE_CAR
            if (!slot || !handle) {
                LOGI("E2E garage hand-over: host could not make a car (slot %p)", (void*)slot);
                return;
            }
            Call<void>(DE(CStoredCar_StoreCar), (void*)slot, (void*)GetVehicle(handle));
            Cmd(0x00A6).I(handle).Run();  // DELETE_CAR: only the record is left
            LOGI("E2E garage hand-over: host keeps model %d in garage %s house slot %d", ModelOf(slot), NameOf(g).c_str(),
                 (int)(slot - store) / (int)kStoredCarSize);
        } else if (!Net().IsHost() && m_e2eStage == 0 && NowMs() - m_gameStart > 60000) {
            m_e2eStage = 1;
            LOGI("E2E garage hand-over: partner asks for the cars of garage %s", NameOf(g).c_str());
            AskBringOut(g);
        }
        if (m_e2eStage == 0) return;
        int cars = 0;
        CPoolHeader* pool = VehiclePool();
        for (int i = 0; pool && i < pool->size; ++i)
            if (pool->byteMap[i] >= 0 && ((CVehicle*)(pool->objects + (size_t)i * kVehiclePoolElemSize))->ModelIndex() == kE2eModel) ++cars;
        int stored = 0;
        for (int k = 0; k < kStoredCars; ++k) stored += ModelOf(StoreOf(g) + k * kStoredCarSize) == kE2eModel;
        LOGI("E2E garage hand-over: %s has %d car(s) of model %d, %d in the store", Net().IsHost() ? "host" : "partner", cars, kE2eModel,
             stored);
    }

private:
    bool m_printed = false;
    uint64_t m_e2eMs = 0, m_gameStart = 0, m_partnerSince = 0;
    int m_e2eStage = 0;
};

Garages g_garages;
struct Reg {
    Reg() { core::RegisterModule(&g_garages); }
} g_reg;
}  // namespace

}  // namespace coop
