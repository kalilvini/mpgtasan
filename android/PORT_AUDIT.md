# Android port audit

What was checked against Android `libUE4.so` (1.87.0, arm64), and what was not. Method: NDK `llvm-objdump` on the function that uses a field or call, symbols from `coop-re/android_symbols.txt`.

## Checked

| Area | How | Result |
|---|---|---|
| Address rows (`de/android/*.inc`) | each row resolves at load; `device_smoke.py` counts unresolved rows | 0 unresolved, 0 hook failures |
| Hooks on inlined functions | `deadhooks` scan: hook targets with no `bl`/reference | `IsCoopGameGoingOn` (28 inlined sites patched), `GetHornState` (hook moved to `ProcessVehicleSirenAlarmHorn`), 8 `CAudioEngine` mission wrappers (call sites redirected) |
| `RedirectCall` sites | instruction at each site is `bl` | 27 of 27 |
| Member calls without `this` | `tools/android/abi_audit.py` (reads of x0 before write) | 3 fixed (`COnscreenTimer::Init`, `ControlGun`, `GetTrackPlayTime`); remaining flags are in `#ifdef _WIN32` branches |
| Raw vtable indices | grep + `VSLOT` | `HookFlush` slot 2, deleting destructor slot 1 (Itanium D0, no flag), `SetTowLink` 68 |
| CPhysical | `ApplyMoveSpeed`, `ApplyTurnSpeed`, ctor | flags +0x74, move +0x78, turn +0x84, mass +0xC0 (PC +4) — fixed |
| CCamera widescreen | `SetWideScreenOn/Off` | +0x41 — row fixed (was +0) |
| CCamera rows in `camera.inc` | listed "proven" per row | weapon mode, cams base/stride, active cam, orientation, aiming target |
| CCutsceneMgr | `HasCutsceneFinished`, script 0x06B9 | `Loaded()` via HAS_CUTSCENE_LOADED; host cutscene verified on phone |
| CPad | `android/pad.inc` | 28 of 32 getters; flags 4 bytes lower from +0x148 |
| Phone self-test (`game::SelfTest`) | `device_smoke.py --selftest` | 51 pass / 3 fail (`cam.source`, `cam.project`, `cam.frustum`) |
| E2E | phone joins PC host 192.168.1.37 | cars, passenger entry, cutscene, disconnect work (user test, other mods off) |

## Sync-critical offsets (proven by disassembly)

Same as PC unless marked. Where: the Android function whose loads/stores show the field.

| Field | Offset | Where |
|---|---|---|
| CVehicle flags | 0x670/0x674 | self-test (engine/lights/siren set by script, read back) |
| steer, gas, brake | 0x708/0x710/0x714 | `CAutomobile::ProcessControlInputs`, ctor |
| createdBy, health | 0x780, 0x79C | ctor; self-test SET_CAR_HEALTH read back |
| tractor / trailer, misc angle | 0x7A0 / 0x7A8, 0xBD4 | `CAutomobile::SetTowLink` |
| horn counter; audio entity, its horn byte | 0x80C; 0x1A8, +0x10C | `ProcessVehicleSirenAlarmHorn`; `~CVehicle` (`Terminate` on +0x1A8) |
| hydraulic slot, special flags | 0x6F7, 0x5C0 | `CVehicle::GetSpecialColModel`, ctor |
| turret | 0xCC8/0xCCC | `CAutomobile::TankControl` |
| **plane gear** | **0xD54 (PC 0xD20)**, state 0xD5C | `CPlane::ManageLandingGear`, `SetGearDown`, `PreRender` — fixed (`CVehicle::PlaneGear()`) |
| heli searchlight | 0xDA1, 0xD7C, 0xD88 | `CHeli::ProcessControl`, `PreRender` |
| bike lean / fwd / desired | 0x960 / 0x95C / 0x964 | `CBike::ProcessControl` |
| BMX pedal | 0xBB0 | `CBmx::ProcessControl` |
| train speed, rail distance, flags, track, links | 0x8AC, 0x8B0, 0x8C0, 0x8C8, 0x8E0/0x8E8 | `CTrain::ProcessControl`, `CreateMissionTrain` |
| CPed intelligence, createdBy, money | 0x5E8, 0x5F8, 0xA62 | `CPed::CPed` |
| CPed state, move, health, rotation, vehicle, type, flags, weapon slot | 0x5FC, 0x600, 0x76C, 0x784/0x788, 0x7C8, 0x7E0, 0x634, 0xA10 | self-test (script-set values read back) |
| CEntity status/type, matrix | 0x6A, 0x18 | `CEntity::CEntity`; self-test |
| CObject scale | 0x1D8 | `CObject::PreRender` |
| anim association group, hierarchy, blend, time, id, flags; block first/count | 0x1A, 0x28, 0x30/0x34, 0x38, 0x44, 0x46; +0x14/+0x18 | `CAnimBlendAssociation::Init`, `SetBlend`, `SetCurrentTime`, `CAnimManager::GetAnimation` |
| enter-car task vehicle | 0x18 | `CTaskComplexEnterCar` ctor |
| hold-entity task entity, bone, flags | 0x10, 0x24, 0x25 | `CTaskSimpleHoldEntity` ctor |
| facial task expression, time | 0x1C, 0x20 | `CTaskComplexFacial` ctor (both -1 init at 0x1C/0x24) |
| **die task group, anim** | **0x10/0x14 (PC 0x1C/0x20)** | `CTaskSimpleDie` ctor, `StartAnim` — fixed (`kDieGroup/kDieAnim`) |
| CCam front, up | 0xE8, 0x10C (unit, orthogonal in play: self-test `cam.vectors`) | `Process_Fixed`/`GetVectorsReadyForRW` write +0x110/+0x11C/+0x134, but those stay zero in play (tried: `cam.vectors` then failed). Source in play: unknown, `cam.source`/`cam.frustum` still fail |
| CCam mode | +0x00 | `CCamera::GetLookingLRBFirstPerson` |

## Not proven

About 500 non-sync offsets in the jevify ledger (UI, missions, props, stats, minor features) are PC values without Android proof. Also proven: drive-by command byte 0x17 (`CTaskSimpleGangDriveBy::MakeAbortable`/`ProcessPed`), intelligence hearing/seeing 0x168/0x16C and peds-to-scan 0x170 (`CPedIntelligence` ctor). Not proven: hold-entity task offset/rotation (0x18/0x28), intelligence 0x174, duck task (intel+0x38, +0x34). Fix any mismatch under `#ifdef __ANDROID__`, as done above.

## Not checked otherwise

- Windows build not rebuilt; shared-file changes were compared with `unifdef -U__ANDROID__ -D_WIN32` only.
- 4 CPad getters (melee / disable bit) are not replayed on Android.
