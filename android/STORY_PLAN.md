# Plan: shared story between a PC host and an Android partner

Status (2026-11-15): steps 1–5 implemented.
- Step 1: the load failed at `CheckSaveHash` (PC's own hash), then in `LoadScriptMetaData` (PC's columns and
  version CRC), then in `LoadVehiclePool` (POOLS).
- Steps 2–3: the converter (`PcSave_android.cpp` / `tools/android/pc_save_to_android.py`) fixes all three. An
  INTRO_2 PC save loaded on the phone to gameplay.
- Step 4: the game's own `FixStackPointer` moved every script past the PC-only block by −45.
- Step 5: the end-to-end co-op test with a PC host is pending.
- Step 6 (the reverse direction) is not started.

POOLS turned out to differ in format after all: PC writes one extra byte after each ped, vehicle and object save
structure.

## What is known (evidence)

Inputs compared:
- PC: the user's `GTASAsf2.sav` (521,046 B) and `Desktop.7z` (`main.scm` = `mainV1.scm`, 3,203,821 B).
- Android 1.87: `GTASAsf1.sav` from the phone (391,601 B), the main script read from game memory
  (`CTheScripts::ScriptSpace`), and `libUE4.so` (sha256 `cd3a9c23…`).

| Fact | PC | Android |
|---|---|---|
| Save format (header words 1 and 6) | 41 | 35 |
| `GetSavedVersionNumber` accepts | n/a | 0..35 (loop `cmp #0x24`, CRC of `"GTASA%d"`) |
| Main script size | 265,302 | 265,257 |
| Script globals (`METADATA` CSV, 3,652 names) | same name → same index | same |
| Main script code | equal up to 161,098; a block 45 B longer at PC 161,098..161,690; equal after, shifted by −45 | |
| Mission scripts | 127 of 150 the same size; 23 differ (e.g. #7 −353, #29 +869, #149 −1178) | |
| Save blocks | 28 named blocks, same order | same |
| Blocks of different size | `METADATA` +127,924, `POOLS` +1,481, `PATHS` +28, `BRIEFS` +12 | |
| `METADATA` (UE-compressed CSV) | 1,238,497 B: globals, locals (+Type, ScopeStart, ScopeEnd), labels, script names, consts, sub/mission/streamed tables, **13,289 SyncPoints** | 755,010 B: same sections minus the extra columns and **no SyncPoints** |

Engine facts from `libUE4.so`:
- **The game already migrates script state between script versions.** `CTheScripts::Load` and
  `CTheScripts::Serialize` call `FGTAScriptMetadata::FixStackPointer` with the save's own metadata
  (`LoadScriptMetaData(FArchive&)` ← `CGenericGameStorage::Serialize`). Saves carry labels, line numbers and
  globals by name so instruction pointers and variables can be moved to the running script. This is DE's own
  path for mainV1 against the original main.
- `GTASerialize` checks the save with `FGTAScriptMetadata::CheckSaveHash` before `CGenericGameStorage::Serialize`.
- The crash when loading the PC save happened in `GenericLoad+0x2C4`: a virtual call through
  `CGenericGameStorage::ArchivePtr` with a garbage vtable. This was **after** the format/hash path, so the
  archive was never set up for this file. Which check failed exactly is **not known yet**.

The mod's own dependencies on script layout (jevify, 112 hunks in 26 files; flagged ones read by hand):

| Kind | Hunks | Result |
|---|---|---|
| Globals by fixed offset | 39 | Safe: every global has the same index on both. |
| Script name, list or locals | 14 | Safe. |
| Run-time values only | 21 | Safe. |
| Fixed main-script code addresses | 4 | Safe: Exports `kIdleIp` 0x21328, `kRedrawIp` 0x20F4E and Minigames `kBdisply` 0x1F6E1 sit before the 45-byte block, with identical bytes. Contest reads instruction bytes, not addresses. |
| Mission-relative offsets | 3 | MissionRules `kDecon*` is in mission 50: same size (18,777) on both. Pool and Script.cpp are run-time. |
| Not script memory | 31 | Not relevant. |

So once a world loads, the mod's story code needs no per-platform tables. The problem is getting the world to
load at all.

## Options

| | Idea | Effort | Risk |
|---|---|---|---|
| A | **Convert the PC save to Android format 35** on the partner, then let the game's own `FixStackPointer` path move script positions. | Medium–large: per-block converter for 4 blocks plus the header. | Unknown block layouts (POOLS, PATHS, BRIEFS); a wrong field crashes later in play, not at load. |
| B | **Have the host's world sent as state, not a save.** | Very large: it rebuilds what the save does (stats, garages, pickups, script vars, mission progress). | Endless edge cases. |
| C | **Same-platform story only** (today). | Done. | Players can't share missions across platforms. |
| D | **Make the Android game read format 41 directly**: hook the version check and the block readers. | Medium. | Same unknown layouts as A, but inside the game's reader, which is harder to debug. |

Chosen: **A**, in steps, each with a stop condition. C stays as the fallback whenever a step fails.

## Steps

1. **Find why the load fails.** Hook `GetSavedVersionNumber`, `CheckSaveHash`, `CheckDataNotCorrupt` and
   `CGenericGameStorage::Serialize` on the phone and log their returns while loading the PC save in a test build.
   - Gate: the exact first check that fails, and the stale `ArchivePtr` explained.
2. **Make a 35-header copy.** Rewrite header words 1 and 6 (41 → 35) and recompute the two hash words at +8..+0x17
   and +0x1C..0x23. They differ per save, so find what `AddSaveHash` hashes (MD5 per `HashFileFromArchive`).
   - Gate: the game gets past the version and hash checks into `Serialize` (log from step 1).
3. **Diff the blocks** between a PC and an Android save made at the **same story point**.
   Done 2026-11-15 with PC `GTASAsf1.sav` (519,613 B, format 41) and phone slot 1 (391,599 B, format 35), both
   after INTRO_2:
   - 27 of 28 blocks keep the same record layout. 11 are byte-identical (GAMELOGIC, RESTART, ZONES, GANGS,
     SETPIECES, PEDTYPE, TAGS, IPLS, SHOPPING, USER_3DMARKERS, SEARCHLIGHTS). The rest differ only in play state.
     The size differences are content, not format:
     - `PATHS`: record count 0x25 vs 0x24, 28-byte records.
     - `ENTRYEXIT`: −12 B, two 6-byte entries.
     - `BRIEFS`: −1 B, one string length.
   - `SCRIPTS` is the same size (60,216) on both.
   - `POOLS` +75 B: identical for the first 446 bytes (header and player), then play-state divergence. Not proven
     whether this is a format difference. The step-1 loader log decides.
   - `METADATA` is the only proven format difference. To convert it, write Android's column set (drop
     Type/ScopeStart/ScopeEnd, drop SyncPoints) and re-compress in the same UE chunked zlib format (`0x9E2A83C1`
     tag, 128 KiB blocks).
   - Remaining gate: the converter round-trips an Android save byte-for-byte (convert(parse(x)) == x) and outputs
     a PC→35 file the game loads to gameplay. Test without co-op on the phone; never use the first mission.
4. **Check the script migration.** After loading the converted save, log every running script's name, IP and
   gosub stack. Each one must sit on the same instruction as on PC: compare bytes against `mainV1.scm` with the
   −45 shift and per-mission offsets.
   - Gate: all of them match; play 10 minutes plus one mission start without a crash.
   - If the game does not move them itself, apply the −45 / mission-table shift after `CTheScripts::Load`. The
     shift code from the first attempt is in this session's history; the label table in `METADATA` gives exact
     mappings.
5. **Wire it into co-op.** In `Flow.cpp` (Android only), `LoadHostWorld` converts a format-41 world before
   writing `partner_world.b`. If conversion fails, it falls back to the own-world mode. Keep the `main.scm`
   check, comparing against the converted size.
   - Gate: E2E with the user's PC host: join, the world loads, a mission is started on PC, the phone follows.
6. **Reverse direction (Android host, PC partner).** Needs a 35 → 41 converter in the **Windows** build:
   Windows-visible change, ask first. The same block knowledge from step 3 applies. Until then PC keeps refusing
   with its existing message.
7. **Document** in `android/CHANGES.md` (block layouts, converter, gates passed) and delete the own-world
   fallback text only if both directions work.

## What is needed from the user

- Two saves made **at the same story point**, one on PC and one on the phone (step 3). Best right after a passed
  mission, standing at a safehouse.
- A few test sessions with the PC hosting (steps 4–5).
- A decision on step 6 (a Windows-side change).

## Open unknowns

- Why `ArchivePtr` was stale (step 1).
- Whether `CheckSaveHash` binds the save to the platform or game build. If it does, step 2 also needs the hash
  inputs, or a hook that skips the check for co-op worlds only.
- Whether `FixStackPointer` uses SyncPoints, which Android saves lack. If it needs them, the Android-format
  metadata loses precision, and step 4's own shift becomes required.
- `POOLS` record layout differences.
