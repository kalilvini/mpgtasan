# Android arm64 port: change log

Branch `android`, rebased on `v0.2.0-de` (SA:COOP 0.3.3; the pre-rebase port is branch `backup-v0.1.0-port`). The per-file list below was judged on the v0.1.0-de diff; 93 files: 33 engine rows, 28 POSIX shim, 20 Android-only, 8 other, 4 mixed.
Build: `sh android/build.sh` (NDK 27, arm64-v8a, android-26, C++20, `android/compat.h` force-included) -> `libcoop.so` for AML (links; exports only `__GetModInfo`, `__INeedASpecificGame`, `OnModLoad`). Server/bot on macOS: `sh tools/posix/build.sh`.

## Changes the Windows build sees

Checked with `unifdef -U__ANDROID__ -D_WIN32` on old vs new text. Everything else is behind `#ifdef __ANDROID__` / `#ifndef _WIN32` or in Android/POSIX-only files.

| File | Windows-visible change |
|---|---|
| `src/client/app/patches/Patches.cpp` | CreateCarForScript / ClearSpace bodies extracted into EnsureCarModel / SkipClearSpace helpers (same behaviour) |
| `src/client/entities/ped/Peds.cpp` | group-key test moved into a lambda; `CallVirtual(t, 4)` -> `VSLOT(4)` (=4 on Windows) |
| `src/client/features/anims/Anims.cpp` | unused `TASK_COMPLEX_IN_AIR_AND_LAND` constant removed |
| `src/client/features/story/cutscene-partner/SceneSpot.cpp` | `CallVirtual(task, 4)` -> `VSLOT(4)` (=4 on Windows) |
| `src/client/features/story/pool/Pool.cpp` | actor-creation row behind `kActorId`/`CreateActor` (same row on Windows) |
| `src/client/features/voice/Voice.cpp` | member `m_micTriedMs` moved (layout only) |
| `src/client/shared/game/Anim.h` | `0x300` -> `kAnimListHead` (=0x300 on Windows) |
| `src/client/shared/game/Game.cpp` | window check split into a `hwnd` local (same result) |
| `src/client/shared/game/de/Addr.h` | `VSLOT(n)` = n on Windows |
| `src/common/api/nat-traversal/NatTraversal.cpp` | none: byte-identical to v0.2.0-de again (POSIX moved to `NatTraversal_posix.cpp`) |
| `src/server/features/internet/Internet.cpp` | line wrap only |
| `third_party/enet/include/enet/unix.h` | whitespace only |
| `src/client/features/world-objects/WorldObjects.cpp` | **behaviour fix (both platforms):** garage doors (objectFlags `0x4000000`, set by `CObject::ProcessGarageDoorBehaviour`) are not map objects to sync; their records snapped the door back each scan while online (flicker at every garage, PC and Android) |
| `tools/build.py` | skips `*_android.cpp` / `*_posix.cpp`; runs llvm-mingw without `.exe` off Windows (macOS build of `coop.asi`) |
| `src/client/features/story/missions/Missions.cpp` | **behaviour fix (both platforms):** `HookCanPlayerStartMission` answers the partner with the game's own result outside a script (`g_currentScript` null): DE's `CEntryExit::TransitionStarted` calls `CanPlayerStartMission`, so no entrance let a partner in or out |
| `src/client/shared/api/net-client/NetClient.cpp`, `src/server/features/internet/Internet.cpp` | **behaviour fix (both platforms):** LAN discovery by code sends `SACOOP-DISCOVER <key>` first (a v0.2.1 server answers only its own code's key, old servers ignore it), then the bare request as before; the answer format is unchanged |
| `src/client/entities/player/Players.cpp`, `Players.h` | **behaviour fix (both platforms):** a remote copy's TASK_SIMPLE_USE_GUN (1017) / TASK_SIMPLE_FIGHT (1016) is aborted (`MakeAbortable`, slot `VSLOT(6)`, ABORT_PRIORITY_IMMEDIATE) once its owner has not aimed or fired for 1 s (`RemotePlayer::armedMs`); the old `ControlGun(0xF)` end only ran while the copy stood still. Verified by the user on Android (PC host, phone partner); PC side not run |
| `src/client/pages/connect-menu/ConnectMenu.cpp` | loop over the peers' rows gained braces (Windows: same code); the TP item is `#ifdef __ANDROID__` |

## Since the rebase on v0.2.0-de (0.3.3)

- Conflicts: Population (both hooks kept), SceneSpot (upstream's embedded `CUTSCENE_PLACES`), Voice (upstream push-to-talk toggle under `#else`), Server (upstream `SwitchGame`).
- coop.rc's RCDATA on Android: `app/resources/RcBlobs_android.S` `.incbin`s the three texts; `RcData(name)` (`RcData_android.cpp`) serves `Embedded()` and the microphone icon.
- `_stricmp`/`_strnicmp`: one force-included `android/compat.h` instead of per-file defines.
- NAT: `NatTraversal.cpp` restored to upstream (Windows only); `NatTraversal_posix.cpp` = sockets + HTTPS through the curl binary (fork/exec; `/system/bin/curl` on Android, `/usr/bin/curl` on macOS). Verified on macOS against ntfy.sh: GET 200, publish + subscribe stream round trip.
- Core: Android data/config folders from AML; crash handler, hang detector, exe info, MessageBox Windows-only.
- Win32 guards (subagent): SaveGame, Emotes, Progress, Script, AnimsMenu, ConnectMenu, PlayersMenu, Widgets, Chat, Renderer. Clipboard and the GDI icon rasterizer are empty on Android (mic icon blank).
- Saves: `/data/data/com.rockstargames.gtasa.de/files/UE4Game/Gameface/Gameface/Saved/SaveGames/GTASAsf<N>.sav` (seen with root; same names as PC).
- Script commands: Android `CRunningScript::Process` dispatches inline; a short AML inline hook on its `blr x8` (Process+0x170) swaps x8 for `CoopScriptCommandA64`, which calls the same `ScriptCommand(script, handler, op)` as PC's stub. All 27 handler-table entries have this-adjust 0.
- Radar: the inlined on-mission tests (Draw3dMarkers+0x24C, DrawCoordBlip+0x64, cbz and the ScriptSpace load +0xC) get four short inline hooks that make the game's own test hide when `coop_radar_hide` is set.
- Rows: `android/v033.inc` (23 exact-symbol rows, incl. CShopping keys = uint32[560] stride 4 vs PC 24, fixed in Progress.cpp); `re_a/b/c.inc` from the RE slices.

- ABI facts found on the phone: `CRGBA` by value is passed by reference (it is not trivially copyable there: `CFont::SetDropColor` reads `[x0]`); `CVector` by value is an HFA in s0..s2 (PopulateInterior, GenerateNewOne). Android-only call shapes: `CHud::SetHelpMessage(FString const&, bool, bool, bool, uint, int)`, `GTASerialize(int, bool, bool)`, `CreateMissionTrain(..., int)`, `LoadAllRequestedModels(bool)`, `CTagManager::SetAlpha(CEntity*, uchar)`, `GetGTABoneMatrix` returns `CMatrix` by value, `FName(const char*, int, EFindName)`.
- Game text is UTF-16 but `wchar_t` is 32-bit on Android: `game::GxtChar`/`GXT("")`/`ToGxt`/`FromGxt` (Game.h) at every site that hands text to the game (Missions texts and help, CText::Get users, save names, CFont). Sites found with a jevify pass over all 75 `wchar_t` uses.
- `mem::RedirectCall` on Android writes its own `ldr x16; br x16` stub page within BL reach: AML's `HookBL` left the BL pointing into non-executable heap (crash in `CAERadioTrackManager::Service`).
- Inlined on Android, replaced: `CVehicle::SetCreatedBy` (UpdateCarCount around +0x780), `CClock::SetGameClock` in PassTime (PassTime hooked whole), `C3dMarkers::PlaceMarkerSet` in DRAW_SPHERE (the `bl PlaceMarker` redirected), PC's merged `SetMissionAudioTarget` (Android's four 1.0 functions hooked).
- CCarGenerator on Android keeps 1.0's layout: model +0, position int16 +4/+6/+8 x 0.125 (DoInternalProcessing); PC DE has model +0x12, position +0x14.. /4. Population.cpp reads the Android one.
- Renderer: rectangles through `CSprite2d::DrawRect`; `CFont::Details` is PC's `CFont::State` (same offsets); named sprites and weapon icons are off (no by-name draw found).

- Remote input replay: `android/pad.inc` maps 28 of PC's 32 address-named CPad getters to Android `CPad::` methods (flag offsets, source order, return types; CPad flags sit 4 bytes lower on Android from +0x148). 4 stay TODO (11584C0, 1158760, 1158B80, 115BCA0: melee / disable bit) and are simply not replayed on Android; the look stick is `AimWeaponLeftRight` (float, not PC's double).
- Vtable slots: every task/model-info getter goes through `VSLOT` (Props `HoldTasks` called slot 2/4 raw and spun forever in a game function: the freeze on joining). Vehicles/VehicleSeats: `SetTowLink` is Android slot 68 (67 GetTowBarPos, 69 BreakTowLink); Trains: the deleting destructor is slot 1 (`D0`), called without PC's flag argument.
- PC host's world: a PC DE save (format 41) is rewritten on the phone to Android's format 35 by `entities/session/PcSave_android.cpp` (byte-identical to `tools/android/pc_save_to_android.py`), then loaded as usual. Format words +4/+0x18/+0x30/+0x34 and CRC32("GTASA<n>") in SIMPLE_VARIABLES; MD5 of the file with its first 24 bytes zeroed at +8 (`FGTAScriptMetadata::CheckSaveHash`); METADATA's CSV in Android's columns (5-column locals, no SyncPoints), UE chunked zlib level 9; POOLS loses the one extra byte PC writes after each ped, vehicle and object save structure. The game's own `FGTAScriptMetadata::FixStackPointer` moves script positions across the 45-byte longer PC main.scm block: verified on the phone with an INTRO_2 PC save (every script −45 past PC 161,690, loaded to gameplay). Not handled: more than one ped in POOLS. A world that cannot be rewritten keeps the own-world fallback (players and vehicles synced, story not). `android/STORY_PLAN.md` holds the evidence.
- E2E on the phone: libcoop.so joined `build/posix/coop-server` on the Mac (192.168.1.38:7788) as host; `coop-bot` joined, chatted, and received the phone's state stream.
- Inlined two-player test: `CGameLogic::IsCoopGameGoingOn` is inlined at ~30 sites on Android, so the PC function patch did nothing. `Patches.cpp` `PatchCoopChecks()` turns the 28 null-tested `ldr xN,[xB,#0x1c0]` loads (Players[1].ped) into `mov xN, xzr`, each guarded by its expected word (`tools/android/coop_sites.py`).
- CPhysical sits 4 bytes lower on Android: flags +0x74, move speed +0x78, turn speed +0x84, mass +0xC0 (`CPhysical::ApplyMoveSpeed`/`ApplyTurnSpeed`, ctor). Copied cars got speed in the wrong fields: floating, snap-back loop, runaway speed. Self-test `vehicle.physical` passes on the phone (51/54; the 3 left are camera position checks).
- Missing `this`: `COnscreenTimer::Init` (disconnect crash), `CTaskSimpleUseGun::ControlGun`, `CAEAudioHardware::GetTrackPlayTime` (`AEAudioHardware` row). Itanium deleting destructor slot 1 without flag in Objects.cpp; `HookFlush` via `VSLOT(2)` (freeze).
- Inlined on Android, replaced: horn (`GetHornState` → hook `ProcessVehicleSirenAlarmHorn`); mission audio Preload/PlayLoaded/Clear call sites in the script handlers redirected (`missions.inc` `Script_*_call`).
- Partner cutscene: `ms_mode` does not move on Android; `Loaded()` uses HAS_CUTSCENE_LOADED (0x06B9). Verified with the PC host: SWEET1A loads, starts and finishes on the phone. `TheCamera_m_bWideScreenBorder` was TheCamera+0, now +0x41 (`CCamera::SetWideScreenOn`).
- Self-test on the phone: touch `<coop dir>/selftest` (`device_smoke.py --selftest`). `abi_audit.py` flags member calls without `this`.
- E2E with the PC host (192.168.1.37): cars, passenger entry, cutscene and disconnect work. A cropped cutscene picture (black strip on the left) came from another installed mod, not SA:COOP.
- Offset audit (`android/PORT_AUDIT.md`): ~45 sync-critical fields proven against Android code. Two differed and are fixed under `#ifdef __ANDROID__`: plane gear +0xD54 (PC +0xD20; `CPlane::ManageLandingGear`, now `CVehicle::PlaneGear()`), die task group/anim +0x10/+0x14 (PC +0x1C/+0x20; `CTaskSimpleDie::StartAnim`). Camera source stays open (self-test `cam.source`, `cam.frustum`). `device_smoke.py` removes the mod menu's stale `libcoop.so.disabled` (it showed a second "coop" entry) and gives the pushed file the game's uid.
- Crash on the partner's tag spray (Sweet's "Tagging Up Turf" scene): PC's `CTagManager_ms_tagDesc` row points at entry 0's alpha (entity at -8), the Android row at the table start, so `TagEntity` read an alpha as a pointer (SIGSEGV in `HandleTag`). Row addend 8 (`CTagManager::GetAlpha`). Same pattern fixed in `CTheScripts_UsedObjectArray_model` (addend 0x18, the model field); no other data row has it.
- Garage door flicker while hosting (PC and Android, every garage): WorldObjects recorded the door as a pushed map object and `CatchUp` put it back where it first saw it each scan, against the garage sliding it. Proof on the phone: the garage table held still (state, door height `+0x38`) while the door jumped on screen; `Shared()` now leaves out objects with objectFlags `0x4000000` (Android `ProcessGarageDoorBehaviour` sets it next to the door's garage index `+0x1C3` and start position `+0x210`). Verified by the user: no flicker after the fix.
- `coop-bot`: reads the on-foot message past its `time` field and sends a full `OnFootState` 5 times a second (the phone spawns the bot's player from it).
- Partner locked out of every interior (PC and Android; not in 1.0): `CEntryExitManager::Update` gates on cutscene processing, `Pads[0]+0x30`, Players[1].ped and `ms_bDisabled` (all clear on the phone's partner, read live), then `CEntryExit::TransitionStarted` requires `CPlayerPed::CanPlayerStartMission()`, which the partner's hook answered false outside mission scripts. Callers on Android: TransitionStarted, the script command handler, and one more that objdump puts under `UKismetMathLibrary::execFTrunc64` (nearest symbol, unidentified). Verified by the user: in and out as the partner of a PC host.
- POSIX file helpers (`Util.cpp` Read/Write/Exists/EnsureDirectory, `Log.cpp`) turn `\` into `/`: the phone's hosted server had written `server-data\world\world.b` as one file name. Verified with `coop-server` on macOS (`server-data/invite.txt`, `server-data/server.log`).
- Animation packs: Android reads them from `Android/data/com.rockstargames.gtasa.de/coop/packs` (shipped in the Android zip). Verified: the Anims window lists them.
- "Connect hosts the game": the phone's join by code broadcast `SACOOP-DISCOVER` and took the first answer, a test `coop-server` on the Mac (`192.168.1.38`), where it was the only player, so the host. Fixed with the keyed request above. Verified: PC (v0.2.0) and Mac (new) both hosting, the phone joined the Mac's code and found `192.168.1.38`; `coop-server` answers its own key, stays silent for another, answers the bare request.

## Touch UI (Android)

- `Input_android.cpp`: hooks `FAndroidInputInterface::QueueTouchInput` (TouchInput stride 0x1C). A finger starting on a touch zone (or any finger while a co-op window holds the mouse) is kept from the game; the UI's mouse follows it.
- `pages/touch-bar/TouchBar_android.cpp`: a row at the top centre, ~96 px at 1080p. `SA:COOP` unfolds Menu (F9), Chat (T), Players (F2), Anims (U), Hide (F7); Ride (G), Yes/No and hold-to-Talk stay out while online, Ride for a quick tap by the partner's car. Each tap goes through `core::OnKeyDown` like the key.
- Text: TextBox and chat open our own Java text box, `android/java/net/sacoop/TextInput.java`. `android/build.sh` compiles it with javac + d8, the dex is linked into libcoop.so (`RcBlobs_android.S`) and loaded with `InMemoryDexClassLoader`. It builds an AlertDialog + EditText on the UI thread, so the phone's keyboard attaches to it (in landscape Gboard opens its full-screen typing view with Done). The answer comes back through a registered native (`onResult`). UE's own text dialog was dropped: it carried `ALT_FOCUSABLE_IM`, which kept the keyboard behind it and untouchable, and its thread rules left no clean way to fix that from native code. The game's pause on the lost focus (`UGameterface::StartPauseMenuFromFocusLoss`) is held back while the box is open and for 2 s after. Verified: typed with the phone keyboard, Done sent the chat, Back cancelled; no pause menu either way.
- Touch positions are in the render surface's pixels (`GSystemResolution`, 1600x720 on the Poco F6), not the display's.
- Animation Stop button on the touch bar while an emote runs (stands for PC's Space); the chat hint says so. A looping emote had ended itself at once: `CTaskSimpleRunNamedAnim` keeps the name at +0x19 on Android (PC +0x20). Verified: a dance loops, Stop ends it.
- Fixed: playing an animation crashed (Emotes.cpp read `GetAnimationBlockIndex` as a block pointer; Android returns the index). Verified: Wave plays.

## Proven engine facts (arm64 vs PC)

- Addresses come from `dlsym` on `libUE4.so` (274,728 exports) + addend: `A_ROW(Id, "mangled", addend)` in `src/client/shared/game/de/android/*.inc`, resolved by `Addr_android.cpp`.
- Itanium vtables have two destructor slots: virtual slot = PC slot + 1 (`VSLOT`).
- UE actor anim list head: actor+0x308 (PC +0x300), `CAnimManager::BlendAnimation` 0x5294dbc `ldr x10,[x0,#0x308]`.
- AAPCS64: `CVector` by value goes in s0..s2; MSVC passes it by pointer. Handled per call site.
- Script dispatch: `CRunningScript::ProcessOneCommand` 0x053B05AC, 27-entry handler table at `_ZTV9CPathFind+0x370`.
- `CPad` disable-controls flag: `Pads`(0x0AAC9F38)+0x30, pad stride 0x180. CPed size 0xB10 (`CPools::GetPedRef` divisor 177).
- Streaming info stride 0x10 (26,316 entries); model info table 20,000 entries; CEntryExit stride 0x40.
- Verified live on the phone: CJ position, health +0x76C, ped type +0x7E0, ped state +0x5FC, model index +0x3A, main script 265,257 bytes, `CGame::Process` hook fires every tick.

## Per-file

### .gitignore

- `.gitignore` (other): Ignore Android NDK build output directories /android/libs/ and /android/obj/ in .gitignore.

### android

- `android/Android.mk` (Android-only): Add Android.mk building libcoop.so AML mod: recursive src globbing excluding Windows-only dllmain/CrashHandler/Addr/Memory/Firewall, adds enet unix.c, in-process server, TurnRelay Digest_posix, links log/android/aaudio.
- `android/Application.mk` (Android-only): Add android/Application.mk targeting arm64-v8a, android-26 platform, static libc++ (c++_static), release optimization for NDK build.
- `android/build.sh` (Android-only): Add android/build.sh invoking ndk-build with Android.mk/Application.mk to produce libs/arm64-v8a/libcoop.so; ANDROID_NDK_HOME defaults to NDK 27.3.13750724.
- `android/cc.sh` (Android-only): Add android/cc.sh: runs NDK clang++ `-fsyntax-only` for aarch64-linux-android26, gnu++17, `-DCOOP_CLIENT` on given sources; nonzero exit on failure.
- `android/mod/amlmod.h` (Android-only): Add AML mod framework header amlmod.h: MYMOD/MYMODCFG/NEEDGAME macros, dependency lists, ON_MOD_LOAD hooks, ModInfoDependency/ModVersion, plus string/math/random/bit helpers.
- `android/mod/config.cpp` (Android-only): Adds AML config.cpp: Config/ConfigEntry wrappers over the ICFG "AMLConfig" interface, with typed Bind/Get (int, float, bool, rgba_t) and stb_sprintf formatting.
- `android/mod/config.h` (Android-only): Add AML config.h: Config/ConfigEntry INI bindings (Bind, GetInt/GetFloat/GetColor, HasSection/HasKey), rgba_t union, Clamp helpers, optional ICFG, KEY_SECTION_BUFFER_C=64, VALUE_BUFFER_C=384.
- `android/mod/iaml.h` (Android-only): Add vendored AML 1.4.1 `iaml.h` header defining the `IAML` interface (`Hook`, `PatternScan`, `HookInline`, MLS storage, JNI/asset helpers) and arm64 `GlossRegisters`.
- `android/mod/icfg.h` (Android-only): Add AML ICFG interface header (InitIniPointer, ParseInputStream, GetValueFrom, SetValueTo, HasSection/HasKey for AML 1.4.0) with global `icfg` and GetCFGInterface().
- `android/mod/il2cpp.h` (other): Add new android/mod/il2cpp.h with opaque forward declarations: IL2Assembly, IL2Object, IL2Class, IL2Domain, IL2Type, MethodInfo, FieldInfo, PropertyInfo, EventInfo, and others.
- `android/mod/interface.h` (POSIX shim): Add AML interface.h with GetInterface/RegisterInterface resolving "GetInterface"/"CreateInterface" via dlopen("libAML.so")/dlsym, or GetProcAddress on Windows; WRAP_INTERFACE macro.
- `android/mod/listitem.h` (other): Add listitem.h intrusive doubly-linked list macros (LIST_START/END, Push/Remove/InList, pLast/nCount tracking) plus LIST_FOR iteration variants, including reverse and FAST.
- `android/mod/localref.h` (Android-only): Add localref.h: move-only RAII template LocalRef<T> with std::function deleter, Release/Detach/Get, for JNI DeleteLocalRef, fclose, free, CloseAsset cleanup.
- `android/mod/logger.cpp` (POSIX shim): Add AML-style Logger (logger.cpp) using stb_sprintf vsnprintf and __android_log_write, with Info/Error/If/PrintTag variants, callbacks, and global `logger` instance.
- `android/mod/logger.h` (POSIX shim): Add android/mod/logger.h: Logger class with eLogPrio levels, Print/Info/Error/If variadic methods, tag/toggle/message callbacks, NOLOGGING compile-out, TMPBUF_SIZE 2048.
- `android/mod/scopeguard.h` (other): Add scopeguard.h with move-only ScopeGuard<F> template, Dismiss(), MakeScopeGuard, and DEFER(code) macro using __COUNTER__ for RAII cleanup like DeleteLocalRef.
- `android/mod/thirdparty/STB_LICENSE` (other): Add android/mod/thirdparty/STB_LICENSE: stb dual license text (MIT, Sean Barrett 2017, or Unlicense public domain), single line, no trailing newline.
- `android/mod/thirdparty/stb_sprintf.h` (other): Vendor stb_sprintf v1.10 single-header (stbsp_sprintf/snprintf/vsnprintf/vsprintfcb) into android/mod/thirdparty, with aarch64 uintptr and ASAN attribute support.

### src/client

- `src/client/app/diagnostics/Diag.cpp` (POSIX shim): Guard `<windows.h>` and replace `GetTickCount64` with `NowMs()` on `__ANDROID__` for Diag's 5-second `Report()` frame-counter throttle.
- `src/client/app/entry/entry_android.cpp` (Android-only): Add Android AML mod entry (libcoop.so): MYMOD/NEEDGAME for com.rockstargames.gtasa.de, OnModLoad calls coop::core::Init(nullptr).
- `src/client/app/patches/Patches.cpp` (engine rows): Android hooks: CreateCarForScript takes CVector by value (AAPCS64), ClearSpaceForMissionEntity gains float radius; logic extracted into EnsureCarModel/SkipClearSpace helpers.
- `src/client/entities/ped/Peds.cpp` (mixed): Peds.cpp: map _stricmp/_strnicmp to strcasecmp on Android, disable CControls_IsActionDown group-recruit ask (no symbol), wrap task vtable index with VSLOT(4).
- `src/client/entities/player/Players.cpp` (engine rows): Android Players.cpp: IsPurecall via dlsym __cxa_pure_virtual; CTask GetSubTask/GetTaskType use VSLOT(2)/VSLOT(4); skeleton at kAnimListHead (0x308); GetAnimationBlockIndex returns index.
- `src/client/entities/session/Flow.cpp` (POSIX shim): Android Flow.cpp: runs server in-process via coop::server::StartInProcess/StopInProcess/RunningInProcess, POSIX fopen/stat/usleep, forward-slash paths, drops Win32 process/firewall code.
- `src/client/features/anims/Anims.cpp` (mixed): Android: map `_stricmp`/`_strnicmp` to `strcasecmp`, `BlockIndex` returns index directly, drop `TASK_COMPLEX_IN_AIR_AND_LAND`, document task-manager/group offsets.
- `src/client/features/entrances/Entrances.cpp` (POSIX shim): Entrances.cpp: on non-Windows, include <strings.h> and alias _strnicmp to POSIX strncasecmp for the Android arm64 build.
- `src/client/features/population/Population.cpp` (engine rows): Android arm64 hooks: by-value CVector shims for PopulateInterior/GeneratePedsAtAttractors, void SetupHousePeds/SetupShopPeds, FindObjectsKindaColliding five-bool signature, Fade 0xAC4 note.
- `src/client/features/shots/Shots.cpp` (engine rows): Android: call CBulletTraces_AddTrace with (CVector* start, CVector* end, int weapon, CEntity*) signature in HookDoBulletImpact and Draw, dropping Windows' &weap-first, 1.0f-trailing args.
- `src/client/features/story/contest/Contest.cpp` (POSIX shim): Contest.cpp: Named() uses POSIX strncasecmp on __ANDROID__ instead of _strnicmp for 8-char case-insensitive kScriptName comparison.
- `src/client/features/story/courier/Courier.cpp` (POSIX shim): Courier.cpp: `Named()` uses POSIX `strncasecmp` on `__ANDROID__` instead of MSVC `_strnicmp` for 8-byte case-insensitive script-name comparison at `kScriptName`.
- `src/client/features/story/cutscene-clips/SceneMocap.cpp` (mixed): Android SceneMocap: map _stricmp→strcasecmp, CFile_Close takes handle only, GetAnimationBlockIndex checks int >=0, LoadAnimFile uses void(RwStream*, bool, char(*)[32]).
- `src/client/features/story/cutscene-partner/ScenePartner.cpp` (engine rows): Android: Finished() calls CCutsceneMgr_HasCutsceneFinished instead of unexported ms_finished; drop ms_numUeObjects/ms_ueObjects from required Ids; simplify E2E list logging.
- `src/client/features/story/cutscene-partner/SceneSpot.cpp` (mixed): Android: GetAnimationBlockIndex returns int index (-1 absent); VSLOT(4) for SetFace; skip UE ms_ueObjects/actor+0x130 paths; fopen(WideToUtf8) replaces _wfopen.
- `src/client/features/story/jobs/Jobs.cpp` (POSIX shim): Jobs.cpp: Named() uses strncasecmp instead of _strnicmp on __ANDROID__ for the case-insensitive 8-char kScriptName comparison.
- `src/client/features/story/pool/Pool.cpp` (engine rows): Pool.cpp: Android uses strncasecmp in Named() and CObject::CreateActor via new CreateActor() wrapper instead of CEntity_CreateRwObject; install check/log use kActorId/kActorName.
- `src/client/features/voice/Voice.cpp` (POSIX shim): Voice.cpp: Android path replaces WinMM with AAudio Mic/Speaker, mixes remote streams into one output, adds touch push-to-talk via voice::SetTalking and RECORD_AUDIO checks.
- `src/client/features/voice/Voice.h` (Android-only): Adds Android-only `coop::voice::SetTalking(bool)` declaration to Voice.h for the touch push-to-talk button press/release state.
- `src/client/features/voice/VoiceDevice_android.h` (Android-only): Add VoiceDevice_android.h: AAudio Mic/Speaker at 16 kHz mono int16 with lock-free SPSC Ring, linear Resampler, dlsym'd API-28 presets, JNI RECORD_AUDIO check.
- `src/client/shared/api/net-client/NetClient.cpp` (POSIX shim): NetClient.cpp: on non-Win32, include Util.h and macro-map GetTickCount64() to NowMs() so Windows timing code compiles unchanged.
- `src/client/shared/config/Config.cpp` (POSIX shim): Guard windows.h/shellapi.h with _WIN32; on Android, ClientConfig::Load sets coopDir/iniPath from aml->GetAndroidDataRootPath() and aml->GetConfigPath(), skipping SACOOP_CONFIG override.
- `src/client/shared/game/Anim.h` (engine rows): Anim.h: add kAnimListHead constant for First(): clump+0x308 on Android (per CAnimManager::BlendAnimation 0x5294dbc), 0x300 elsewhere.
- `src/client/shared/game/Game.cpp` (POSIX shim): Android window stubs: GameWindow() returns null, BackBufferSize uses aml->GetDisplaySize, ScreenWidth/Height read RsGlobal_VirtualScreenWidth(+4), IsForeground true; TestWindow skips HWND check.
- `src/client/shared/game/Script.cpp` (engine rows): Android ProcessOneCommand: read 16-byte {handler, this-adjust} CTheScripts_OpcodeHandlerTable entries, apply adjust>>1; ops ≥ kFirstFlatOpcode call CommandGroupAbove2699 directly.
- `src/client/shared/game/de/Addr.h` (engine rows): Adds Android-only `Id` enum entries via `A_NEW` rows from `android/all.inc`, plus `VSLOT(n)` macro offsetting vtable slots +1 for Itanium dual destructors.
- `src/client/shared/game/de/Addr_android.cpp` (engine rows): Add Android arm64 address resolver: `Resolve()` dlopens libUE4.so with RTLD_NOLOAD, dlsyms mangled symbols from android/all.inc, applies addends into `g_addr`.
- `src/client/shared/game/de/android/all.inc` (engine rows): Add android/all.inc aggregating 22 per-subsystem Android address tables (camera, core, ped, vehicles, s4a–s5b, worlda/b…), included with A_ROW/A_NEW macros defined.
- `src/client/shared/game/de/android/camera.inc` (engine rows): Add Android arm64 camera.inc mapping CCam/CCamera/CDraw/CStats symbols and TheCamera field offsets (0x5A–0x6F0); CPad_GetTarget left TODO.
- `src/client/shared/game/de/android/core.inc` (engine rows): Add Android arm64 core.inc mapping CGame_Process (_ZN5CGame7ProcessEv) and Render2dStuff (_Z13Render2dStuffv) A_ROWs for libUE4.so 1.87.0.
- `src/client/shared/game/de/android/cutscenes.inc` (engine rows): Add arm64 cutscenes.inc mapping CCutsceneMgr/CAnimManager/CFileMgr symbols (ms_cutscenePlayStatus, HasCutsceneFinished stand-in); TODO for ms_finished, ms_ueObjects, FName_FromString/NamePool.
- `src/client/shared/game/de/android/game.inc` (engine rows): Add Android arm64 libUE4.so 1.87.0 game.inc: A_ROW symbol mappings, Pads+0x30 for DisablePlayerControls, CommandGroupAbove2699 mapped to ProcessCommands2600To2699.
- `src/client/shared/game/de/android/missions.inc` (engine rows): Add Android arm64 missions.inc mapping symbols (C3dMarkers, CMessages, CRunningScript::Process+0x170 blr, ProcessCommands300To399/600To699), with TODOs for unresolved globals/callsites.
- `src/client/shared/game/de/android/patches.inc` (engine rows): Add Android arm64 patches.inc mapping CCarCtrl::CreateCarForScript, CGameLogic::IsCoopGameGoingOn, CTheScripts::ClearSpaceForMissionEntity mangled libUE4.so 1.87.0 symbols, addend 0.
- `src/client/shared/game/de/android/ped.inc` (engine rows): Add android/ped.inc mapping CAnimBlendAssociation::SetCurrentTime, CAnimManager::BlendAnimation variants, GetAnimationBlockIndex to arm64 symbols; TODOs for AddAnimation, CCheat rows.
- `src/client/shared/game/de/android/peds.inc` (engine rows): Add Android arm64 peds.inc mapping CCarCtrl, CPopulation, CPed, InteriorGroup_c symbols; hook CPopulation::PopulateInterior directly since its only caller is a tail B.
- `src/client/shared/game/de/android/players.inc` (engine rows): Add Android arm64 players.inc mapping CPad getters, CWeapon_Fire, CBulletTraces_AddTrace, CPedIntelligence tasks, and RemoveThisPed callsite (+0x10C4); many CPad TODOs remain.
- `src/client/shared/game/de/android/s2c.inc` (engine rows): Add Android arm64 s2c.inc mapping six mangled libUE4.so 1.87.0 symbols (CGameLogic, CGangWars, CPed, CPlayerPed, CPopulation); CControls_IsActionDown remains TODO.
- `src/client/shared/game/de/android/s4a.inc` (engine rows): Add s4a.inc mapping CGarages::IsPointWithinHideOutGarage, CPhysical::GetHasCollidedWith, CVehicleModelInfo::ms_compsToUse; CTrain NumTrackNodes/pTrackNodes left TODO.
- `src/client/shared/game/de/android/s4b.inc` (engine rows): Add Android arm64 s4b.inc mapping 11 CGangWars/CTheZones symbols (EndGangWar, State, pZoneToFightOver, NavigationZoneArray); GangRatingWithWhat, m_fProvocation, crime_call callsite remain TODO.
- `src/client/shared/game/de/android/s4c.inc` (engine rows): Add Android arm64 s4c.inc symbol map: CGarage door/distance, CPopulation callsite offsets (0x980, 0x590, 0x684), CTask::operator new; TODO CEventScriptCommand_vtable, TakePhotograph.
- `src/client/shared/game/de/android/s5a.inc` (engine rows): Add s5a.inc Android rows: CVehicle_CanVehicleBeDamaged mangled symbol and InteriorManager_c_m_ObjectCount at g_interiorMan+0x4F0C (records +0x4F10, stride 0x20).
- `src/client/shared/game/de/android/s5b_minigames.inc` (engine rows): Add s5b_minigames.inc Android rows: GetBeatInfo→GetTrackPlayTime callsite (addend 0x5D8, bl at 0x052b107c) and CAEAudioHardware::GetTrackPlayTime symbol.
- `src/client/shared/game/de/android/s5b_pool.inc` (engine rows): Add Android s5b_pool.inc mapping CObject_CreateActor to `_ZN7CObject11CreateActorEv` (0x055838E0), replacing CEntity_CreateRwObject; base CEntity::CreateActor at 0x05437310.
- `src/client/shared/game/de/android/scriptsave.inc` (engine rows): Add Android arm64 scriptsave.inc symbol rows; OpcodeHandlerTable resolved as _ZTV9CPathFind+0x370 (16-byte entries), ScriptParams unmangled, StartNewScript(unsigned char*) overload.
- `src/client/shared/game/de/android/session.inc` (engine rows): Add Android session.inc mapping GTASerialize, CheckSlotDataValid, LastSlotNum, TArray::ResizeGrow, plus new InitialiseWhenRestarting and gMobileMenu+0x6d load flag rows.
- `src/client/shared/game/de/android/ui.inc` (engine rows): Add Android arm64 ui.inc mapping CFont, CSprite2d_DrawRect, FMemory_Free, UPlayerInput_InputTouch symbols, plus an unproven RsGlobal+8 width; seven rows TODO.
- `src/client/shared/game/de/android/vehicles.inc` (engine rows): Add Android arm64 vehicles.inc A_ROW symbol map; 9 resolved; TODOs for PlayHorn, SetCreatedBy, SetTowLink, SpecialHydraulicWheels0, and ambiguous CSkidmarks::RegisterOne.
- `src/client/shared/game/de/android/worlda.inc` (engine rows): Add worlda.inc mapping arm64 libUE4.so 1.87.0 symbols (CPickups, CGarages, CClock, CWeather, CTagManager) via A_ROW; callsites and CModelInfo globals remain TODO.
- `src/client/shared/game/de/android/worldb.inc` (engine rows): Add Android arm64 worldb.inc mapping 37 A_ROW symbols (CFireManager_StartFire, gaProjectileInfo+0x24, CExplosion_AddExplosion by-value CVector); CAnimSkeleton_GetBoneMatrix left TODO.
- `src/client/shared/lib/memory/Memory_android.cpp` (Android-only): Add arm64 Android coop::mem backend over AML: Write, PlaceNOP4, Redirect jumps, PlaceRET, B/BL decoding, HookBL call redirects, Hook, read-only vtable swaps.
- `src/client/shared/ui/input/Input.h` (POSIX shim): Input.h: define Windows VK_* key codes (VK_BACK–VK_F9) for Android; add m_installed flag so Installed() works without an HWND.

### src/common

- `src/common/api/nat-traversal/NatTransport.h` (POSIX shim): Add NatTransport.h declaring per-platform coop::nat::transport Request() and Abort()-able streaming Stream class (Start/Read), with 8s connect, 60s idle, 256KB body cap.
- `src/common/api/nat-traversal/NatTraversal.cpp` (POSIX shim): NatTraversal.cpp: POSIX socket shims (SOCKET, SockLen, closesocket, SelectNfds, MSG_NOSIGNAL), WinHTTP moved behind transport::Request/Stream, SignalSubscriber uses std::thread off Windows.
- `src/common/api/nat-traversal/NatTraversal.h` (POSIX shim): NatTraversal.h: add POSIX `std::thread` path alongside Win32 `ThreadProc`, swap `atomic<void*> m_request` for mutex-guarded `transport::Stream* m_stream`, and update HttpRequest backend docs.
- `src/common/lib/log/Log.cpp` (POSIX shim): Port Log.cpp to POSIX: rename/fopen via WideToUtf8, clock_gettime+localtime_r timestamps, and mirror messages to logcat via __android_log_write tag "SACOOP".
- `src/common/lib/util/Util.cpp` (POSIX shim): Add POSIX Util.cpp impls: manual UTF-8↔UTF-32 Utf8ToWide/WideToUtf8, clock_gettime NowMs, dladdr ModuleDir, fsync+rename WriteFileBytes, mkdir EnsureDirectory, ASCII/Cyrillic ToLower.

### src/server

- `src/server/app/entry/main.cpp` (other): Wrapped coop-server.exe relay server entry (`wmain`) in main.cpp with `#ifdef _WIN32` guards, excluding it from Android arm64 builds.
- `src/server/app/entry/main_posix.cpp` (POSIX shim): Add POSIX coop-server entry main: parses --data dir, opens server.log, calls StartInProcess, handles SIGINT/SIGTERM, stdin thread feeds QueueInProcessCommand.
- `src/server/app/server/InProcess.cpp` (Android-only): Add InProcess.cpp: StartInProcess/StopInProcess run Server on std::thread, parse server.ini plus CLI args via ConfigFromArgs, write default config, and expose QueueInProcessCommand.
- `src/server/app/server/InProcess.h` (Android-only): Add InProcess.h declaring coop::server StartInProcess, StopInProcess, RunningInProcess, QueueInProcessCommand for hosting the server inside the player's process using the existing logger.
- `src/server/app/server/Server.cpp` (POSIX shim): Server.cpp: `#ifdef _WIN32` guards; non-Windows uses `posix::RemoveFile`, `LocalStamp`, `MoveBins`, `SleepMs` replacing `DeleteFileW`, `GetLocalTime` profile archiving, and `Sleep`.
- `src/server/features/internet/Internet.cpp` (POSIX shim): Replaced Win32 `Sleep` with `posix::SleepMs` on non-Windows in `Internet::Worker` STUN wait, TURN relay polling, and UPnP lease renewal loops.
- `src/server/shared/api/turn-relay/Digest_posix.cpp` (POSIX shim): Add Digest_posix.cpp: self-contained Md5, Sha1, HmacSha1 in coop::server::digest for non-Win32 TURN relay, replacing Windows crypto APIs.
- `src/server/shared/api/turn-relay/Digest_posix.h` (POSIX shim): Add Digest_posix.h declaring coop::server::digest Md5, Sha1, and HmacSha1 for the TURN client, replacing Windows BCrypt on POSIX builds.
- `src/server/shared/api/turn-relay/TurnRelay.cpp` (POSIX shim): TurnRelay.cpp POSIX port: swaps bcrypt Digest for digest::Md5/Sha1/HmacSha1, maps closesocket→close, and computes select() nfds from m_sock/peer.local.
- `src/server/shared/api/turn-relay/TurnRelay.h` (POSIX shim): Guard winsock2.h behind _WIN32 in TurnRelay.h; on non-Windows, include POSIX socket headers, alias SOCKET to int, and define INVALID_SOCKET as -1.
- `src/server/shared/posix/Posix.h` (POSIX shim): Add Posix.h with POSIX replacements for Win32 server calls: NativePath (wide→UTF-8, slashes), SleepMs, RemoveFile, LocalStamp (localtime_r), MoveBins (opendir/mkdir -p/rename).

### third_party

- `third_party/enet/include/enet/unix.h` (other): Reorder ENetBuffer fields in enet unix.h to {dataLength, data}, matching win32.h so existing brace-initializers compile correctly on Android.
- `third_party/enet/unix.c` (POSIX shim): Add enet_iov() converting ENetBuffer {dataLength,data} to iovec {base,len} in enet_socket_send/receive, fixing sendmsg/recvmsg EINVAL; reject bufferCount > ENET_BUFFER_MAXIMUM.

### tools

- `tools/android/abi_audit.py` (Android-only): Add abi_audit.py: checks Call<>/HookFn(DE(X)) argc and by-value struct params against demangled Android symbols from de/android/*.inc rows; flags TODO rows.
- `tools/android/device_smoke.py` (Android-only): Add tools/android/device_smoke.py: adb-pushes libcoop.so to mods/, auto-taps through sign-in and Resume, waits for "Game started", and reports SELFTEST results, hook failures and fatal signals.
- `tools/posix/bot/bot.cpp` (Android-only): Add coop-bot headless ENet test client: sends C_HELLO, C_STATUS INGAME, C_CHAT, five G_PLAYER_ONFOOT updates; logs S_WELCOME/JOIN/LEAVE/CHAT/REJECT; range-coder compression.
- `tools/posix/build.sh` (Android-only): Add tools/posix/build.sh: clang builds coop-server (main_posix.cpp, Digest_posix.cpp, ENet without win32) and coop-bot into build/posix with -DHAS_SOCKLEN_T.

## Open

- Unresolved `// TODO` rows in `missions.inc`, `players.inc`, `worlda.inc`, `worldb.inc`, `vehicles.inc`, `session.inc`.
- Model-info type getter vtable slot, CEntryExit field offsets, `RsGlobal` virtual screen offsets: not proven.
- `Missions.cpp` remaining x64-specific sites (HUD help message signature, DrawSphere/ClearArea callsites) depend on RE rows.
- Device test with `coop-bot`: done (phone host, bot joins, chats, spawns as a remote player).
- Cutscene skip vote (ESC on PC) has no touch button yet; the game's own skip is untouched.
