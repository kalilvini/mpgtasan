# Patches slice: 1.0 vs Definitive Edition (x64) audit

Complete audit of all patches and hooks configured in `src/client/app/patches/Patches.cpp` (1.0 x86 `Apply()` lines ~582-630 and associated helper functions).

---

## 1. Summary Table

| Patch / Target | 1.0 Addr / Mechanism | Verdict | DE Addr / Replacement / Evidence |
|---|---|---|---|
| `CGameLogic::IsCoopGameGoingOn` | `0x441390` (retFalse byte patch) | **PORT** | `0x14108AC00` (`108AC00`). DE fn exists intact: `bool CGameLogic_IsCoopGameGoingOn() { return CWorld_Players[0] && qword_1453EA8F0; }`. Hook or patch to return `false` prevents native split-screen activation while remote `CPlayerPed` sits in `Players[1]`. Callers: `0x141096699` (CGarage::Update), `0x14111536F` / `0x141116567` (CCamera::Process), `0x1413C945C` (CVehicle). |
| `CCarCtrl::CreateCarForScript` | `0x431F80` (MinHook hook) | **PORT** | `0x141056870` (`1056870`). `(int model, CVector* pos, u8 missionCleanup) -> CVehicle*`. Hook guards against spawning unstreamed models (e.g. OG Loc Manana), calling `RequestModel` + `LoadAllRequestedModels` (both already mapped in `Addresses.inc`). |
| `CTheScripts::ClearSpaceForMissionEntity` | `0x486B00` (MinHook hook) | **PORT** | `0x1410E4B90` (`10E4B90`). `(CVector* pos, CEntity* entity) -> void`. Hook prevents spawned/warped remote player copies, mirrors, and props from wiping out nearby traffic/peds. |

---

## 2. Detailed Findings & Signatures

### CGameLogic::IsCoopGameGoingOn
- **Verdict**: PORT
- **1.0 Address**: `0x441390`
- **DE RVA**: `0x108AC00` (`0x14108AC00`)
- **Signature**: `48 83 3D ?? ?? ?? ?? 00 74 0D 48 83 3D ?? ?? ?? ?? 00 74 03 B0 01 C3 32 C0 C3`
- **Disassembly**:
  ```asm
  0x14108ac00  cmp     cs:CWorld_Players, 0       ; 48 83 3D ... 00
  0x14108ac08  jz      short loc_14108AC17        ; 74 0D
  0x14108ac0a  cmp     cs:qword_1453EA8F0, 0      ; 48 83 3D ... 00 (Players[1])
  0x14108ac12  jz      short loc_14108AC17        ; 74 03
  0x14108ac14  mov     al, 1                      ; B0 01
  0x14108ac16  retn                               ; C3
  0x14108ac17  xor     al, al                     ; 32 C0
  0x14108ac19  retn                               ; C3
  ```
- **Analysis**:
  Takes no arguments, returns boolean in AL (`true` if both `CWorld_Players[0]` and `Players[1]` are non-null).
  Callers in DE:
  - `0x141096699` in `CGarage::Update` (`sub_141095270`)
  - `0x14111536F` and `0x141116567` in `CCamera::Process` (`sub_141115070`)
  - `0x1413C945C` in `CVehicle` (`sub_1413C9300`)
  In 1.0, this was patched with `33 C0 C3` (`xor eax, eax; ret`). In DE x64, it can either be patched with `32 C0 C3` (`xor al, al; ret`) or hooked via MinHook.

### CCarCtrl::CreateCarForScript
- **Verdict**: PORT
- **1.0 Address**: `0x431F80`
- **DE RVA**: `0x1056870` (`0x141056870`)
- **Signature**: `48 8B C4 48 89 58 08 48 89 68 10 48 89 70 18 48 89 78 20 41 56 48 83 EC 50 0F 29 70 E8 4C 8D 35`
- **Prototype**: `CVehicle* CreateCarForScript(int model, CVector* pos, uint8_t missionCleanup)`
- **Analysis**:
  Called by opcode handler `0x1410B61F0` (case 165 = `CREATE_CAR`) and other vehicle spawning routines.
  Hooking this function allows ensuring the model is loaded via:
  ```cpp
  if (!game::IsModelLoaded(model) && game::IsVehicleModel(model)) {
      game::RequestModel(model, 0x10);
      game::LoadAllRequestedModels(false);
  }
  ```
  Both `CStreaming::RequestModel` (`0x12870D0`) and `CStreaming::LoadAllRequestedModels` (`0x1288ED0`) are verified and already present in `Addresses.inc`.

### CTheScripts::ClearSpaceForMissionEntity
- **Verdict**: PORT
- **1.0 Address**: `0x486B00`
- **DE RVA**: `0x10E4B90` (`0x1410E4B90`)
- **Signature**: `40 55 53 57 41 55 48 8D AC 24 ?? ?? ?? ?? 48 81 EC 58 0A 00 00 44 0F 29 8C 24`
- **Prototype**: `void ClearSpaceForMissionEntity(const CVector* pos, CEntity* entity)`
- **Analysis**:
  Iterates through world entities and collision sectors around `pos` and removes/deletes colliding peds or vehicles (`0x1410E55EE`, `0x1410E566A`, `0x1410E56CF`). Called directly by `CCarCtrl::CreateCarForScript` (`0x141056966`), `sub_141056C80`, and script opcode handlers.
  Hooking prevents deleting local vehicles/peds when remote player entities and held props spawn or teleport:
  ```cpp
  if (game::script::Running() && entity && !entity->IsVehicle() && entity != (game::CEntity*)game::FindPlayerPed(0)) return;
  ```
