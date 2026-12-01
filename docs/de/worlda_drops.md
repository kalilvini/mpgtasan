# WorldA Drops RE Facts: Property, Garage Stored Cars, Spray Tags

Target binary: GTA SA Definitive Edition (Win64 x64 PE), base `0x140000000`.
Evidence: IDA DB (`SanAndreas.exe.i64`), decompiled bytecode of `mainV1.scm`, direct signature checking on `SanAndreas_current.exe`.

---

## 1. Property System (BUYPRO1, SCM Globals & Missions)

### Runtime Base & Mission Index
- **ScriptSpace Base VA**: `0x1451BDAE0` (RVA `0x10B2419`, signature in `Addresses.inc` `CTheScripts_ScriptSpace`).
- **BUYPRO1 Mission Index**: **134** (identical to 1.0).
  - Evidence: `mainV1.scm` exclusive mission table at `0xe67c`: entry 134 points to offset `0x30170f` containing opcode `0x03a4` `SCRIPT_NAME` `"BUYPRO1\0"`.
  - In `BUY1`, `BUY2`, `BUY3`, `BUY_PRO` threads: launched via `0x0417` (`LOAD_AND_LAUNCH_MISSION_INTERNAL`) with argument `134` (`05 86 00`).

### Global Variable Mapping (1.0 vs DE)

All offsets are byte offsets relative to `CTheScripts_ScriptSpace` (`0x1451BDAE0`). Array count = 32 properties ($k = 0..31$), stride = 4 bytes ($int32$ / $float$).

| Purpose | 1.0 Byte Offset | DE Byte Offset | Formula / Base | Evidence in `mainV1.scm` / SCM Disassembly |
|---|---|---|---|---|
| **Property Index ($k$)** | `$6940` | **`$12620`** (`0x314C`) | `$12620` | `BUY1`..`BUY3` (`0x15e54`): `04ae 02 4c31 0400` (`$12620 = k`); `BUYPRO1` (`0x301741`): `0871 02 4c31 0420` (switch on `$12620` with 32 cases) |
| **Bought Flags ($k$)** | `$2912` | **`$2932`** (`0x0B74`) | `$2932 + 4 * k` | Initialized 0 at `0x40da4` (`$2932..$3056`); `BUY_PRO` loop checks `$2932[k] == 0` and sets `$2932[k] = 1` (`0x16019`) |
| **For-Sale Pickups ($k$)** | `$6740` | **`$12420`** (`0x3084`) | `$12420 + 4 * k` | `BUY1` `0x15dfe`: `REMOVE_PICKUP $12420`; `BUY_PRO` `0x15fde`: checks pickup array `$12420[k]`; $k=3$ pickup is `$12432` (`0x3090`) |
| **Blips ($k$)** | `$6484` | **`$12164`** (`0x2F84`) | `$12164 + 4 * k` | `BUYPRO1` case 3 (`0x3019fe`): `REMOVE_BLIP $12176` (`$12164 + 12`), `ADD_BLIP .. Out $12176`; case 4 (`0x301a7c`): blip `$12180` |
| **Position X ($k$)** | `$6096` | **`$11776`** (`0x2E00`) | `$11776 + 4 * k` | `BUY1` `0x15dfe`: pos X `$11776`; `BUYPRO1` case 3: pos X `$11788` (`$11776 + 12`); case 4: `$11792` |
| **Position Y ($k$)** | `$6224` | **`$11904`** (`0x2E80`) | `$11904 + 4 * k` | `BUY1` `0x15dfe`: pos Y `$11904`; `BUYPRO1` case 3: pos Y `$11916` (`$11904 + 12`); case 4: `$11920` |
| **Position Z ($k$)** | `$6352` | **`$12032`** (`0x2F00`) | `$12032 + 4 * k` | `BUY1` `0x15dfe`: pos Z `$12032`; `BUYPRO1` case 3: pos Z `$12044` (`$12032 + 12`); case 4: `$12048` |
| **Property Price ($k$)** | N/A (inlined in 1.0) | **`$12292`** (`0x3004`) | `$12292 + 4 * k` | Initialized at `0x41094`: price $k=3$ is `$12304` ($30,000); deducted via opcode `0x0623` in `BUYPRO1` |

---

## 2. Garage Stored-Car Hand-over (`CGarages::aCarsInSafeHouses` & Restoration)

### Stored Car Buffer Layout & Dimensions
- **DE Address**: `0x1451BC6C0`
- **Total Dimensions**: 20 safehouse garages $\times$ 4 cars $\times$ `0x40` bytes = 80 cars = `0x1400` (5120) bytes.
- **House Index Lookup**: `CGarages::FindSafeHouseIndexForGarageType` at `0x14109B260` (maps garage type 17..45 to 0..19).
- **Per-House Stride**: `4 * 0x40 = 0x100` (256) bytes (`&aCarsInSafeHouses[house * 4]`).
- **`CStoredCar` Struct Layout (0x40 / 64 bytes, identical to 1.0)**:
  - `+0x00` (`float[3]`): `m_vecPos` ($x, y, z$)
  - `+0x0C` (`int32`): `m_nFlags`
  - `+0x10` (`int16`): `m_wModelIndex` (0 when slot empty)
  - `+0x12` (`int16`): `m_wModelIndex` (checked by restore code; 0 = empty)
  - `+0x14` (`int16[15]`): `m_awCarMods` (-1 = none)
  - `+0x32` (`uint8`): `m_nPrimaryColor`
  - `+0x33` (`uint8`): `m_nSecondaryColor`
  - `+0x34` (`uint8`): `m_nTertiaryColor`
  - `+0x35` (`uint8`): `m_nQuaternaryColor`
  - `+0x36` (`uint8`): `m_nRadioStation`
  - `+0x37` (`uint8`): `m_nExtra1`
  - `+0x38` (`uint8`): `m_nExtra2`
  - `+0x39` (`uint8`): `m_nBombType`
  - `+0x3A` (`int8`): `m_nPaintJob` (-1..3)
  - `+0x3B` (`uint8`): `m_nNitroCount`
  - `+0x3C` (`int8[3]`): `m_sClassComponents` ($x, y, z$ as signed byte / 100.0)
  - `+0x3F` (`uint8`): padding

### Functions & Hook Points
1. **Spawn / Restore Function**: `CStoredCar::RestoreCar(CStoredCar* car)` = `0x141099F20`.
   - Takes pointer to `CStoredCar` (`rcx`), requests models, spawns vehicle, restores mods/colors, returns `CVehicle*`.
2. **Inlined Restore Loop inside `CGarage::Update` (`0x141095270`)**:
   - Loop at `0x141097950` iterates 4 slots: calls `CStoredCar::RestoreCar` at `0x141097959` (`call sub_141099F20`), clears slot (`mov [r14], 0`), and sets door state to opening.
   - **Hook Option A (Preferred)**: Hook/Redirect `call sub_141099F20` at callsite `0x141097959`.
   - **Hook Option B**: Mid-function hook or function detour on `CStoredCar::RestoreCar` (`0x141099F20`).
3. **Store Function**: `CGarage::StoreCar` = `sub_14109A540` / `sub_141099C70` (writes `CVehicle` state into `CStoredCar`).

---

## 3. Spray Tags (`CTagManager` State & Alpha)

Spray tags are fully present in GTA SA Definitive Edition. They use the classic tag table serialized in save blocks under the header `"TAGS"` (saved by `0x1412BD5F0`, loaded by `0x1412BD670`).

### State & Array Layout
- **Tag Array (`ms_tagDesc`)**: `0x145226BB0` (RVA `0x5226BB0`).
- **Tag Description Structure (`tTagDesc`, 16 bytes)**:
  - `+0x00` (`CEntity*`): Pointer to tag entity/building object (widened to 8 bytes on x64).
  - `+0x08` (`uint8`): Alpha value (0..255). Values $> 228$ (`0xE4`) count as sprayed.
  - `+0x09..+0x0F`: 7 bytes padding.
- **Tag Alpha Byte Pointer**: `&ms_tagDesc[i].alpha` = `0x145226BB8 + 16 * i`.
- **Total Tags Count (`ms_numTags`)**: `0x14572A400` (`int32`, 100 in vanilla).
- **Sprayed Tags Count (`ms_numTagged`)**: `0x14572A420` (`int32`, incremented when alpha $> 228$).

### Functions
1. **`CTagManager::GetAlpha(CEntity* tag)`** = `0x141102A40`.
   - Returns alpha (0..255).
2. **`CTagManager::SetAlpha`** = `0x141102AC0` (updates tag visual material and alpha).
3. **`CTagManager::ResetAlphaInRect`** = `0x141102B40`.
4. **`CWorld::SprayPaintWorld`** = `0x1411915B0`.
   - Inlined tag lookup and alpha accumulation: if resulting alpha $> 228$ (`0xE4`) and previous alpha $\le 228$, triggers tag stat/audio `"TAG_ONE"` or `"TAG_ALL"`.

---

## 4. Signatures for `map_worlda.tsv`

All signatures verified with 1 unique hit in `SanAndreas_current.exe`:

```tsv
name	kind	de_rva	sig	sig_off	notes
CGarages::aCarsInSafeHouses	global_ref	109B0E5	4C 8D 3D ?? ?? ?? ?? 45 33 F6 90 0F	0	20 safehouses x 4 cars x 0x40 B at 0x1451BC6C0; disp_at=+3; CloseHideOutGaragesBeforeSave sub_14109B0B0 loops it global=51BC6C0
CGarages::FindSafeHouseIndexForGarageType	fn	109B260	83 C1 F0 83 F9 1D 0F 87 88 00 00 00 48 63 C1	0	(int garageType) -> int safehouseIndex (0..19); sub_14109B260 in IDB. Conf H
CStoredCar::RestoreCar	fn	1099F20	48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 20 45 33 C0 48 8B F9	0	(CStoredCar* car) -> CVehicle*; streams models and instantiates vehicle; sub_141099F20 in IDB. Conf H
CGarage::Update.RestoreCar.call	callsite	1097959	E8 ?? ?? ?? ?? 48 8B D8 48 85 C0 74 ?? 80 88 75 06 00 00 20	0	E8 call to CStoredCar::RestoreCar inside CGarage::Update car restoration loop. Conf H
CTagManager::ms_tagDesc	global_ref	1102A9F	48 8D 0D ?? ?? ?? ?? 48 C1 E0 04 48 03 C1 0F B6 00 C3	0	100 x 0x10 B array {CEntity* obj, u8 alpha, u8 pad[7]} at 0x145226BB0 (alpha at +8 = 0x145226BB8); disp_at=+3 global=5226BB8
CTagManager::ms_numTags	global_ref	1102A61	48 63 15 ?? ?? ?? ?? 48 8B C2 85 D2 74 ?? 48 8B CA	0	i32 tag count at 0x14572A400; CTagManager::GetAlpha loops it; disp_at=+3 global=572A400
CTagManager::GetAlpha	fn	1102A40	48 8B 41 20 4C 8B C1 48 85 C0 74 ?? F3 0F 10 80 80 02 00 00	0	(CEntity* tag) -> u32 alpha; sub_141102A40 in IDB. Conf H
CTagManager::SetAlpha	fn	1102AC0	4C 8B 49 20 4D 85 C9 74 ?? 4C 63 05 ?? ?? ?? ?? 49 8B C0 45 85 C0 74 ?? 48 8B D0 4C 8D 15	0	(CEntity* tag, u8 alpha); sub_141102AC0 in IDB. Conf H
CTagManager::ResetAlphaInRect	fn	1102B40	41 56 48 83 EC 30 48 89 5C 24 40 4C 8D 35 ?? ?? ?? ?? 48 89 6C 24 48	0	(float* rect, char alpha); sub_141102B40 in IDB. Conf H
CWorld::SprayPaintWorld	fn	11915B0	48 89 5C 24 20 55 56 57 41 54 41 55 41 56 41 57 48 81 EC D0 00 00 00 0F 29 B4 24 C0 00 00 00	0	(float* pos, ...); updates tag alpha on spray paint; sub_1411915B0 in IDB. Conf H
```
