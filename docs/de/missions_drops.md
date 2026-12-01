# Missions Slice Drops RE Analysis (1.0 vs DE x64)

**Target binary:** GTA SA Definitive Edition (`SanAndreas_current.exe`, Win64 x64 PE, image base `0x140000000`).  
**Evidence sources:** IDA Pro database (`SanAndreas.exe.i64`), `SanAndreas_current.exe` signature verification via `tools/de_sigcheck.py`, 1.0 source history (`3ad02b7^:src/client/features/story/missions/Missions.cpp`).

---

## Summary Matrix

| Item | 1.0 Code Location | DE Addresses & Signatures | Verdict | Core Evidence |
|---|---|---|---|---|
| **1. Cutscene-sync reconnection** | `MissionsResync()` (Missions.cpp:1472); `CCutsceneMgr::ms_cutsceneLoadStatus` `0xB5F84C`; `CCutsceneMgr::ms_running` `0xB5F851`; `CurrentArea()` `0xBA677C` | `CCutsceneMgr::LoadCutsceneData` `0x140FF83D0`; `CCutsceneMgr::Start` `0x140FF6910`; `ms_running` `0x145729414`; `ms_mode` `0x145729444`; `ms_finished` `0x145729440` | **DROP (from Missions)** | Cutscene synchronization and reconnection were factored out and migrated to the dedicated `Cutscenes` module (`features/story/cutscene-partner/ScenePartner.cpp`). `ScenePartner::OnPeerResync` already sends `CS_LOAD` and `CS_START` to reconnecting peers using DE cutscene state. |
| **2. Fades / Widescreen** | `CCamera::Fade` `0x50AC20`; `FadeAlpha` `+0xBFC`; `FadeDuration` `+0xC04`; `FadeDirection` `+0xC30`; `Fading` `+0x51`; `TheCameraWide` `+0x3D`; `SetWideScreen` `0x50C140`/`0x50C150` | `CCamera::Fade` `0x141118D30`; `TheCamera` `0x1453E13E0`; `m_bWideScreenBorder` `+0x41` (`0x1453E1421`); `m_fFadeAlpha` `+0xAC4`; `m_fFadeDuration` `+0xAC8`; `m_nFadeInOutFlag` `+0xAF2`; `m_bFading` `+0x55`; opcode `0x016A` (`0x1410D54D6`); opcode `0x02A3` (`0x1410D8BC3`); `bFadeOutScript` `0x145212491` | **DROP (direct hook)** / **PORT (via SCM Cmd)** | Direct CCamera function hooking is bypassed by Unreal Engine. Opcode `0x016A` (`DO_FADE`) dispatches directly to the UE UI manager via `sub_140B03F30(qword_145724750, duration, dir, 0)` and `GET_FADING_STATUS` queries UE (`sub_140C26FF0`). Opcode `0x02A3` writes `TheCamera + 0x41` (`word_1453E1420 = 256`), which UE reads to format the viewport. Replicating fades is best driven partner-side via `Cmd(0x016A).I(ms).I(dir).Run()` rather than hooking internal camera methods. |
| **3. Locate markers** | `CTheScripts::HighlightImportantArea` `0x485E00`; `C3dMarkers::PlaceMarkerSet` `0x725BA0`; DRAW_SPHERE callsite `0x4845F8` | `CTheScripts::HighlightImportantArea` `0x1410E5770`; `C3dMarkers::PlaceMarkerSet` `0x1412816B0`; `C3dMarkers::PlaceMarker` `0x141280600`; DRAW_SPHERE callsite `0x1410DF648` | **PORT** | Fully present in native engine. `HighlightImportantArea` calculates the bounding cylinder and invokes `PlaceMarker` (`sub_141280600`), which bridges directly to the UE marker actor component (`vtable + 536`). Opcode `0x03A1` (`DRAW_SPHERE`) calls `PlaceMarkerSet` at `0x1410DF648`. |
| **4. Race checkpoints** | `kScriptCheckpoints` `0xA44070` (20 $\times$ 8 B); `CCheckpoint` struct: `type` `+0x00`, `pos` `+0x10`, `dir` `+0x1C`, `size` `+0x2C` | `CTheScripts::ScriptCheckpointArray` `0x145212B80` (20 $\times$ 16 B); `CCheckpoint` struct identical: `type` `+0x00`, `pos` `+0x10`, `dir` `+0x1C`, `size` `+0x2C`; `CCheckpoint::Render` `0x1412817A0`; `CCheckpoints::Render` `0x1412825B0`; `m_aCheckpnts` `0x1456424C0` (32 $\times$ 0x38 B) | **PORT** | Checkpoint layout in DE is 100% identical to 1.0 (`sizeof(CCheckpoint) = 0x38`, 56 bytes). The script tracking array `CTheScripts::ScriptCheckpointArray` is widened for x64 pointers: stride increased from 8 bytes to 16 bytes (`+0x00` `u8 used`, `+0x08` `CCheckpoint*`). |
| **5. CLEAR_AREA for copies** | Opcode `0x0395` handler callsite `0x484361` $\to$ `CWorld::ClearExcitingStuffFromArea` `0x563220` | Opcode `0x0395` handler callsite `0x1410DEF1E` $\to$ `CWorld::ClearExcitingStuffFromArea` `0x141192550` | **PORT** | Call site `0x1410DEF1E` in `sub_1410DDCB0` (case 17) issues `call sub_141192550` (`E8 2D 36 0B 00`). Arguments match 1.0: `(CVector* at, float radius, uint8_t flag)`. Redirecting this callsite enables host-clearing of partner vehicle copies when mission areas reset. |
| **6. Hidden radar start points** | `RadarOnMission()` redirects callsites in `CRadar::DrawCoordBlip` `0x586D81` and `CRadar::Draw3dMarkers` `0x585C4E` to check `HostMissionRecent()` | Inlined in `CRadar::Draw3dMarkers` (`0x1411C25FF`) and `CRadar::DrawCoordBlip` (`0x1411C49B2`); directly test `ScriptSpace[OnAMissionFlag] == 1` (`0x1451BDAE0 + dword_145212DC4`) | **PORT (via data / MissionFlag)** | In DE, MSVC inlined `CTheScripts::IsPlayerOnAMission()` into both radar drawing routines (no call instructions to redirect). Both sites check `CTheScripts::ScriptSpace[dword_145212DC4] == 1`. In DE co-op, setting the partner's `MissionFlag() = 1` while the host is on a mission natively hides contact point markers and radar start blips without binary hooks. |

---

## 1. Cutscene-Sync Reconnection

### 1.0 Code Mechanics
In 1.0 `src/client/features/story/missions/Missions.cpp`:
- Hooked `CCutsceneMgr::LoadCutsceneData` at `0x4D5E80` to record `g_cutsceneName`.
- Hooked `CCutsceneMgr::StartCutscene` at `0x5B1460`.
- In `MissionsResync()` (called on peer reconnect / peer join):
  ```cpp
  bool loaded = Ref<int32_t>(0xB5F84C) != 0; // CCutsceneMgr::ms_cutsceneLoadStatus
  if ((CutsceneRunning() || loaded) && g_cutsceneName[0]) {
      SendCutscene(CS_LOAD, g_cutsceneName);
      if (CutsceneRunning()) {
          SendCutscene(CS_START, "", CurrentArea());
          if (scene::Spot s; scene::CurrentSpot(s)) SendSpot(s, 0);
      }
  }
  ```
  Where `CutsceneRunning()` checked `Ref<uint8_t>(0xB5F851) != 0` (`CCutsceneMgr::ms_running`), and `CurrentArea()` read `CWorld::ms_currentArea` (`0xBA677C`).

### Definitive Edition RE Findings
- In the Definitive Edition port, cutscene handling was extracted from `Missions.cpp` into a dedicated subsystem: `src/client/features/story/cutscene-partner/ScenePartner.cpp` (module `Cutscenes`).
- `ScenePartner.cpp` already implements `OnPeerResync` (lines 653–658):
  ```cpp
  void OnPeerResync(uint8_t) override {
      if (!m_hooked || !Net().IsHost() || !g_hostCs || !g_hostName[0]) return;
      Send(CS_LOAD, g_hostName);
      Send(CS_START, "", g_hostArea | (g_wide ? 0x100 : 0), g_hostOffset);
  }
  ```
- **DE Addresses**:
  - `CCutsceneMgr::LoadCutsceneData`: `0x140FF83D0` (RVA `0xFF83D0`)
  - `CCutsceneMgr::Start`: `0x140FF6910` (RVA `0xFF6910`)
  - `CCutsceneMgr::ms_running`: `0x145729414` (RVA `0x5729414`, ref at `0xFF7A21`)
  - `CCutsceneMgr::ms_mode`: `0x145729444` (RVA `0x5729444`, 1 = streaming .CUT, 2 = playing .IFP)
  - `CCutsceneMgr::ms_finished`: `0x145729440` (RVA `0x5729440`, ref at `0xFF8232`)
  - `CCutsceneMgr::FinishCutscene`: `0x140FF8230` (RVA `0xFF8230`)
- **Verdict:** **DROP from `Missions.cpp`**. Retaining cutscene reconnection logic in `Missions.cpp` would duplicate code and conflict with the live `Cutscenes` (`ScenePartner.cpp`) module.

---

## 2. Fades & Widescreen Borders

### 1.0 Code Mechanics
In 1.0 `Missions.cpp`:
- `Fade`: `CallMethod<0x50AC20>((void*)addr::TheCamera, seconds, dir)` (dir: 0 out, 1 in).
- Monitored `TheCamera` fields:
  - `FadeAlpha`: `Ref<float>(addr::TheCamera + 0xBFC)`
  - `FadeDuration`: `Ref<float>(addr::TheCamera + 0xC04)`
  - `FadeDirection`: `Ref<int16_t>(addr::TheCamera + 0xC30)`
  - `Fading`: `Ref<uint8_t>(addr::TheCamera + 0x51)`
  - `TheCameraWide`: `Ref<uint8_t>(addr::TheCamera + 0x3D)`
- `SetWideScreen`: `0x50C140` (`CCamera::SetWideScreenOn`) and `0x50C150` (`CCamera::SetWideScreenOff`).
- Monitored `CRunningScript::Process` (`0x469F00`) to detect `DO_FADE` changes and broadcast `proto::G_FADE`.

### Definitive Edition RE Findings

#### Opcode 0x016A (`DO_FADE`) Handler: `sub_1410D4BF0` case 51 (RVA `0x10D54D6`)
```c
case 51: // Opcode 362 (0x016A DO_FADE)
  sub_1410B1AA0(a1, 2); // param 0: duration ms, param 1: inOut (0: out, 1: in)
  if ( byte_1457293F1 )
    goto LABEL_9;
  // UE Bridge notification:
  if ( !qword_145724750 || !(unsigned __int8)sub_140B03F30(qword_145724750, durationSec, inOut, 0) ) {
    sub_141118D30(qword_1453E13E0, durationSec, inOut); // Fallback CCamera::Fade
  }
  if ( !*(_BYTE *)(a1 + 278) )
    goto LABEL_9;
  byte_145212491 = *(&CTheScripts_ScriptParams + 1) != 1; // bFadeOutScript flag
```
- **UE-Side Replacement**: When `qword_145724750` (the UE adapter singleton) is active, `sub_140B03F30` queues an asynchronous fade request directly to the Unreal Engine viewport renderer.
- **GET_FADING_STATUS (Opcode 0x016B)** in case 52 does not inspect `TheCamera`:
  ```c
  v57 = sub_140BD2A80();
  isFading = sub_140C26FF0(v57); // Queries UE widget/viewport state directly
  sub_1410E2020(a1, isFading);
  ```
- **Fallback `CCamera::Fade`** (`0x141118D30`, RVA `0x1118D30`):
  - `TheCamera` base: `0x1453E13E0`
  - `m_bFading`: byte at `TheCamera + 0x55` (`0x1453E1435`)
  - `m_fFadeAlpha`: float at `TheCamera + 0xAC4` (`0x1453E1EA4`)
  - `m_fFadeDuration`: float at `TheCamera + 0xAC8` (`0x1453E1EA8`)
  - `m_nFadeInOutFlag`: int16 at `TheCamera + 0xAF2` (`0x1453E1ED2`)
  - `m_uiFadeTimeStarted`: uint32 at `TheCamera + 0xAF8` (`0x1453E1ED8`)
  - Internally dispatches `"SimpleFade"` UI commands to UE.

#### Opcode 0x02A3 (`SET_WIDESCREEN_BORDERS`) Handler: `sub_1410D8600` case 675 (RVA `0x10D8BC3`)
```c
case 675: // Opcode 675 (0x02A3 SET_WIDESCREEN_BORDERS)
  sub_1410B1AA0(a1, 1);
  if ( CTheScripts_ScriptParams )
    word_1453E1420 = 0x0100; // byte at +0x40 = 0, byte at +0x41 = 1 (wide on)
  else
    LOBYTE(word_1453E1420) = HIBYTE(word_1453E1420) == 1; // byte at +0x40 = 1, turns wide off
  return 0;
```
- There are no separate `SetWideScreenOn` / `SetWideScreenOff` functions in DE; the opcode writes `word_1453E1420` (`TheCamera + 0x40 / +0x41`).
- `TheCamera.m_bWideScreenBorder` is at `TheCamera + 0x41` (`0x1453E1421`).
- Widescreen bars are rendered by UE HUD widgets based on `TheCamera + 0x41`.

- **Verdict:** **DROP (direct hooking)**. Replicating fades by polling internal `TheCamera` floats fails because UE manages fade alpha independently. To synchronize fades to the partner, execute the native script command on the partner:
  ```cpp
  Cmd(0x016A).I(durationMs).I(direction).Run(); // DO_FADE
  ```
  Which cleanly activates the UE-side `sub_140B03F30` fade pipeline.

---

## 3. Locate Markers (HighlightImportantArea / PlaceMarkerSet)

### 1.0 Code Mechanics
In 1.0 `Missions.cpp`:
- Hooked `CTheScripts::HighlightImportantArea` at `0x485E00`:
  `void HookHighlight(uint32_t id, float x1, float y1, float x2, float y2, float z)`
- Redirected `DRAW_SPHERE` callsite at `0x4845F8` to `HookDrawSphere`, which called `C3dMarkers::PlaceMarkerSet` at `0x725BA0`:
  `void PlaceMarkerSet(uint32_t id, uint16_t type, CVector* pos, float radius, uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint16_t pulse, float pulseFraction, int16_t rotate)`
- Shared areas over `proto::G_MARKER`; on partner, drawn by invoking `g_origHighlight(...)` and `DrawSphere(...)`.

### Definitive Edition RE Findings
- **`CTheScripts::HighlightImportantArea`** is fully implemented at `0x1410E5770` (RVA `0x10E5770`):
  ```asm
  0x1410E5770: mov rax, rsp
  0x1410E5773: push rbx
  0x1410E5774: sub rsp, 0A0h
  0x1410E577B: movss xmm0, [rsp+0A8h+arg_28] ; z coordinate
  ```
  - Standard x64 calling convention:
    - `rcx`: `uint32_t id`
    - `xmm1`: `float x1`
    - `xmm2`: `float y1`
    - `xmm3`: `float x2`
    - Stack `[rsp+0x28]`: `float y2`
    - Stack `[rsp+0x30]`: `float z`
  - Computes center `(x1 + x2) * 0.5f`, `(y1 + y2) * 0.5f`, radius `x2 - cx`, finds ground Z if $z \le -100$, and forwards to `sub_14127C280` (`C3dMarkers::PlaceMarker`).
- **`C3dMarkers::PlaceMarkerSet`** is located at `0x1412816B0` (RVA `0x12816B0`):
  - Wraps `C3dMarkers::PlaceMarker` (`0x141280600`) with pulse period 2048.
- **`C3dMarkers::PlaceMarker`** is located at `0x141280600` (RVA `0x1280600`):
  - Updates the native 3D marker array (`unk_145641838`) and invokes `sub_14127F7C0`, which calls the UE actor component (`vtable + 536`) with the marker's RGBA and dimensions.
- **`DRAW_SPHERE` Opcode Handler (0x03A1)** in `sub_1410DDCB0` case 29:
  - Calls `C3dMarkers::PlaceMarkerSet` at callsite `0x1410DF648` (RVA `0x10DF648`): `E8 23 AA 9F FF`.
- **Verdict:** **PORT**. Both functions and the callsite are alive, functionally identical to 1.0, and properly bind to UE marker rendering components.

---

## 4. Race Checkpoints (`CCheckpoints`)

### 1.0 Code Mechanics
In 1.0 `Missions.cpp`:
- Read host checkpoints from `kScriptCheckpoints = 0xA44070` (`CTheScripts::ScriptCheckpointArray`, 20 entries $\times$ 8 bytes: `{uint8_t used, pad, uint16_t id, CCheckpoint* cp}`).
- Read `CCheckpoint` fields:
  - `type`: `Ref<uint16_t>(cp + 0x00)`
  - `pos`: `Ref<CVector>(cp + 0x10)`
  - `dir`: `Ref<CVector>(cp + 0x1C)`
  - `size`: `Ref<float>(cp + 0x2C)`
- Partner placed them using `Cmd(0x06D5)` (`CREATE_CHECKPOINT`) and deleted them using `Cmd(0x06D6)` (`DELETE_CHECKPOINT`).
- Dropped in commit `3ad02b7` because *"the CCheckpoint layout of DE is not verified"*.

### Definitive Edition RE Findings
- **`CCheckpoint` Struct Layout**:
  Inspected in `CCheckpoint::Render` (`sub_1412817A0`, RVA `0x12817A0`) and `CCheckpoints::Render` (`sub_1412825B0`, RVA `0x12825B0`):
  - `+0x00` (`uint16`): `m_nType` (values 0..8, validated by `cmp eax, 8; jbe`)
  - `+0x04` (`uint32`): `m_nIdentifier`
  - `+0x08` (`uint8[4]`): `m_Color` (RGBA bytes)
  - `+0x0C` (`uint16`): `m_nPulsePeriod`
  - `+0x0E` (`int16`): `m_nRotateRate`
  - `+0x10` (`CVector` = 3 $\times$ `float`): `m_vecPosition` ($x, y, z$)
  - `+0x1C` (`CVector` = 3 $\times$ `float`): `m_vecDirection` ($x, y, z$)
  - `+0x28` (`float`): `m_fPulseFraction`
  - `+0x2C` (`float`): `m_fSize`
  - **Total struct size: `0x38` (56 bytes)** — **100% identical to 1.0**.
- **`CCheckpoints::m_aCheckpnts`**:
  - Global array at `0x1456424C0` (RVA `0x56424C0`), referenced at `0x1412825C2` (`lea rdi, unk_1456424C0`).
  - Contains 32 entries $\times$ `0x38` bytes = `0x700` (1792) bytes.
- **`CTheScripts::ScriptCheckpointArray`**:
  - Located at `0x145212B80` (RVA `0x1212B80`), initialized in `CTheScripts::Init` (`0x1410B2B10` at `0x1410B3E1D`).
  - Populated by opcode `0x06D5` (`CREATE_CHECKPOINT`) in `sub_1410F8770` (case `0x6D5u`).
  - Array capacity: 20 entries ($i = 0..19$).
  - **Stride: 16 (`0x10`) bytes** (widened from 8 bytes due to 64-bit pointer):
    - `+0x00` (`uint8`): `m_bUsed` (1 = active, 0 = free)
    - `+0x02` (`uint16`): `m_wIdentifier`
    - `+0x08` (`CCheckpoint*`): 64-bit pointer to active `CCheckpoint` in `m_aCheckpnts`.
- **Verdict:** **PORT**. The layout uncertainty that led to the drop is fully resolved. Host reads checkpoints from `DE(CTheScripts_ScriptCheckpointArray) + i * 16`, accesses `cp = *(CCheckpoint**)(entry + 8)`, and reads `pos (+0x10)`, `dir (+0x1C)`, `size (+0x2C)`. Partner continues placing them via `Cmd(0x06D5)` as in 1.0.

---

## 5. CLEAR_AREA for Copies

### 1.0 Code Mechanics
In 1.0 `Missions.cpp`:
- Hooked callsite `0x484361` in opcode `0x0395` (`CLEAR_AREA`) handler to redirect `CWorld::ClearExcitingStuffFromArea`:
  ```cpp
  using ClearAreaFn = void(__cdecl*)(CVector*, float, uint8_t);
  ClearAreaFn g_origClearArea = nullptr;
  void __cdecl HookScriptClearArea(CVector* at, float radius, uint8_t flag) {
      g_origClearArea(at, radius, flag);
      if (!g_currentScript || !Field<uint8_t>(g_currentScript, kScriptIsMission) || !Net().IsHost() || !Replicating()) return;
      std::vector<uint16_t> ids = Vehicles::Instance().ClearMirrors(*at, radius);
      if (ids.empty()) return;
      // ... sends proto::G_VEH_CLEAR ...
  }
  ```

### Definitive Edition RE Findings
- **Opcode `0x0395` Handler**: Handled in `sub_1410DDCB0` case 17 (RVA `0x10DEF00`):
  ```asm
  0x1410DEF10: movss [rsp+70h], xmm6 ; pos.x
  0x1410DEF16: movss [rsp+74h], xmm7 ; pos.y
  0x1410DEF1C: movss [rsp+78h], xmm8 ; pos.z
  0x1410DEF1E: call sub_141192550   ; E8 2D 36 0B 00
  ```
- **Callsite**: `0x1410DEF1E` (RVA `0x10DEF1E`), instruction `E8 2D 36 0B 00`.
- **Target Function**: `CWorld::ClearExcitingStuffFromArea` at `0x141192550` (RVA `0x1192550`):
  - Prototype: `void ClearExcitingStuffFromArea(CVector* at [rcx], float radius [xmm1], uint8_t flag [r8b])`.
  - Same semantics: clears non-mission vehicles, peds, and objects within the radius.
- **Verdict:** **PORT**. Hooking callsite `0x1410DEF1E` with `mem::RedirectCall` allows intercepting CLEAR_AREA and broadcasting `G_VEH_CLEAR` to clear partner vehicle mirrors.

---

## 6. Hidden Radar Start Points

### 1.0 Code Mechanics
In 1.0 `Missions.cpp`:
```cpp
using OnMissionFn = bool(__cdecl*)();
OnMissionFn g_origRadarOnMission = nullptr;
bool __cdecl RadarOnMission() {
    return g_origRadarOnMission() || (Net().Online() && !Net().IsHost() && HostMissionRecent(0));
}
// Hooked callsites in CRadar:
mem::RedirectCallFn(0x586D81, &RadarOnMission, &g_origRadarOnMission);  // CRadar::DrawCoordBlip
mem::RedirectCallFn(0x585C4E, &RadarOnMission, &g_origRadarOnMission);  // CRadar::Draw3dMarkers
```
In 1.0, both radar routines called `CTheScripts::IsPlayerOnAMission()` (`0x464D50`). When `true`, the radar hides contact point markers (the yellow mission start cylinders) and map blips.

### Definitive Edition RE Findings
- In the Definitive Edition, `CTheScripts::IsPlayerOnAMission()` was **inlined** by the compiler directly into both radar rendering functions:
  1. **`CRadar::Draw3dMarkers` (`sub_1411C2400` at `0x1411C25FF`)**:
     ```asm
     0x1411C25FF: mov eax, cs:dword_145212DC4            ; CTheScripts::OnAMissionFlag
     0x1411C2605: test eax, eax
     0x1411C2607: jz short loc_1411C2618
     0x1411C2609: cmp dword ptr [rax+r11+51BDAE0h], 1    ; ScriptSpace[OnAMissionFlag] == 1?
     0x1411C2612: jz loc_1411C2BC5                       ; Skip drawing 3D contact marker
     ```
  2. **`CRadar::DrawCoordBlip` / `DrawRadarMap` (`sub_1411C4870` at `0x1411C49B2`)**:
     ```asm
     0x1411C49B2: test r12d, r12d                         ; r12d = OnAMissionFlag
     0x1411C49B5: jz short loc_1411C49D1
     0x1411C49B7: lea rax, __ImageBase
     0x1411C49BE: cmp dword ptr [rdx+rax+51BDAE0h], 1    ; ScriptSpace[OnAMissionFlag] == 1?
     0x1411C49C6: jnz short loc_1411C49D1
     0x1411C49C8: movzx edx, r11b
     0x1411C49CC: and dl, 40h                            ; Filter out contact blip
     ```
- Because the check is inlined, there are no `call` instructions to redirect with `RedirectCall`.
- However, both sites evaluate the exact same memory location:
  `CTheScripts::ScriptSpace[CTheScripts::OnAMissionFlag]` (`0x1451BDAE0 + dword_145212DC4`), which corresponds directly to `MissionFlag()` in `Missions.cpp`:
  ```cpp
  int32_t& MissionFlag() {
      return Ref<int32_t>(DE(CTheScripts_ScriptSpace) + (uintptr_t)Ref<int32_t>(DE(CTheScripts_OnAMissionFlag)));
  }
  ```
- **Verdict:** **PORT (via state replication)**. Rather than patching binary code, the partner sets `MissionFlag() = 1` while receiving host mission activity (and clears it on mission end). This natively causes the inlined radar checks in `Draw3dMarkers` and `DrawCoordBlip` to hide contact points and start blips.
