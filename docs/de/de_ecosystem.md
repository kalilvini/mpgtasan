# DE ecosystem for SA:COOP port (sections 1–5)

## 1. Prior art: multiplayer on GTA SA
- Native 2P co-op existed only on PS2/Xbox and PS3 port; not PC or DE. Source: GTA Base, https://www.gtabase.com/gta-san-andreas/multiplayer/ (local split-screen-like, shared view, no pause for P2, separate vehicles disallowed).
- PC network mods: SA-MP and MTA (GTA Base, same page). SA-MP download: https://samp-sc.com/download.php. No DE build found [INFERENCE: not verified on a DE build].
- DE 2P script: GTAinside "SA Definitive Edition Two Players", https://www.gtainside.com/sanandreas/mods/171775-sa-definitive-edition-two-players (14 Nov 2021). Author states "Two-Player CO-OP's script is disabled by default in the game" and the mod enables it. Conflicts with GTA Base ("not even in The Definitive Edition"). Local check (byte grep, `SanAndreas_current.exe`): strings `2player.killfrenzy` and `2plyr.clothes` at file offset 70286152 (0x4300C48); `COOPKIL` at 70277152 (0x42FE8E0). Interpretation [INFERENCE]: leftover 2P script data in DE; not netcode.
- Steam 2P guide (local-split, CLEO/modloader stack on 1.0 US): https://steamcommunity.com/sharedfiles/filedetails?id=2759628903 (Johny-Lukes). Points to CoopAndreas (GitHub Tornamic/CoopAndreas) as an active network co-op project on 1.0 US, unfinished per comments [INFERENCE: uncertain status].
- Conclusion: no prior network co-op mod on DE found. SA:COOP would be the first DE netcode port [INFERENCE].

## 2. Native DE modding: ASI, hooks, DRM, patch churn
- Loader: Ultimate ASI Loader (ThirteenAG), proxy DLL `version.dll`/`dinput8.dll`, drop in game dir; latest release v9.7.4 (2026-08-16). Source: https://github.com/ThirteenAG/Ultimate-ASI-Loader. Repo's DE mods already use it (`Gameface\Binaries\Win64`, SkyGfxDE/README.md line 26).
- Hooks: MinHook + signature scanning, x64 ASI DLLs (`/MD /EHsc /std:c++20`): SkyGfxDE/build.bat, IplActorsDE/src/sigscan.h, VehDeformDE/src/main.cpp (sig table ~lines 871–950; CEventVehicleDied vtable, GDynamicRHI, GMalloc, unique-match requirement).
- Two DE builds confirmed locally (raw PE parse, Python struct):
  - `SanAndreas_current.exe` sha256 ed7545eb…ac1f0, 89,492,464 B, TimeDateStamp 1727807680 (2024-10-01), EP RVA 0x5CA3000 (in `.rkstr`).
  - `SanAndreas_Day1_edition.exe` sha256 abe3d6b6…a406a, 87,546,672 B, TimeDateStamp 1636578913 (2021-11-10), EP 0x5ADF000 (in `.rkstr`).
  - Sig scanning is mandatory: addresses differ between builds. IplActorsDE README cites a third hash cf677214… [INFERENCE: not checked locally].
- Entry stub: `.rkstr` section (RWX, raw 0x400, size 0x2A2) holds the EP in both builds. Prologue `55 53 48 8B EC 48 81 EC 00 04 00 00 0F 31` (RDTSC + TEB/PEB via gs:[0x30]) [INFERENCE: anti-debug/integrity stub; not decompiled].
- DRM: IAT has no steam_api64.dll; the strings `steam_api64.dll` and `SteamAPI_RestartAppIfNecessary` appear once each → likely dynamic load [INFERENCE]. Rockstar launcher URL strings present (`https://%s.%s.rockstargames.com/launcher`). Impact on hooks: no Steam hook needed; launcher/online auth not verified.
- Patch churn: TU 1.112 on 12 Nov 2024 (Steam news https://store.steampowered.com/news/app/1547000/view/4465975733984952596; SteamDB build 16391096 dated 13 Nov 2024, https://steamdb.info/patchnotes/16391096). Changelog covers Classic Lighting toggle and bug fixes. Total patch count not established (SteamDB list fetch blocked: 403). Exe timestamp 2024-10-01 predates 1.112, so `current` may be pre-1.112 [INFERENCE: build version unverified; check version string].

## 3. Saves
- DE save format: `GTASAsf#.sav` (not `.b`), folder `Documents\Rockstar Games\GTA San Andreas Definitive Edition\Profiles\<8-char>\`. Source: GTASnP, https://gtasnp.com/help/games/gtasa.
- Two save families: 1.0x (before 12 Nov 2024) and 1.1x (on/after 1.112). 1.0x cannot load 1.1x saves; 1.1x loads 1.0x and rewrites them as 1.1x (GTASnP, same page).
- Impact on SA:COOP: host save transfer (ARCHITECTURE.md) must pin both sides to the same family, or the port needs its own save reader. The 1.0 US format is not DE's; a save-level port needs the DE save reader.

## 4. Networking, legal, ToS
- Rockstar Mod Guidelines (dated 10 Sep 2026, https://www.rockstargames.com/community-resources/mod-guidelines; page fetched, body not extracted). Secondary reporting (Tech Insider, https://tech-insider.org/rockstar-gta-6-mod-policy-8-rules-2026/, quoting Eurogamer/MSN): (a) no expanding official storylines/missions/characters; (b) no crossover from one Rockstar title into another; (c) multiplayer mods limited to Rockstar's licensed Creator Platform (FiveM/RedM) or direct license; (d) no unauthorized ports to platforms; (e) paid mods only via approved storefronts. Single-player mods not touching those are reported as still allowed.
- Implication: SA:COOP, a network multiplayer mod for a Rockstar title, falls under (c). Creator Platform (FiveM/RedM) is the licensed route. Direct license needed for an independent network release [INFERENCE: policy text not fully read].
- Take-Two DMCA history: re3/reVC removed 2021 (GitHub takedowns; Torrentfreak 2021-10-04, https://torrentfreak.com/github-removes-gta-fan-projects-re3-revc-following-new-take-two-dmca-notice-211004); Take-Two lawsuit dismissed for named defendants 4 Apr 2023 (IGN, https://in.ign.com/grand-theft-auto-3-the-definitive-edition/181760/news/grand-theft-auto-take-two-finally-settles-its-lawsuit-against-gta-modders-all-we-know). Take-Two subpoenas in 2026 (courtlistener docket 74679284) indicate continued enforcement.
- Rockstar support policy on copyrighted materials: https://support.rockstargames.com/articles/7bNaeoMFTV0iUDGhStTXvz/policy-on-posting-copyrighted-rockstar-games-material (non-commercial use tolerated; summary from search snippet).
- Legal risk for SA:COOP: high if distributed. Local-only, non-commercial, no DE binaries shipped is the only lower-risk form [INFERENCE: not legal advice].

## 5. Gameface UI / ImGui over D3D11 / D3D12
- DE engine: Unreal 4.26 "Gameface" over the classic gameplay core (PROJECT_CONTEXT_DATABASE.md). D3D11 and D3D12 both present (dxgi/d3d11/d3d9 in IAT).
- Overlay: SkyGfxDE/src/overlay.cpp — D3D11 default on DE's device; D3D12 via `D3D11On12CreateDevice` on DE's direct queue with `-dx12` launch flag; per-buffer wrapping; ImGui_ImplDX11 backend.
- D3D12 AMD issues (DX12AMDFix/README.md): `RHISetShadingRate` 4x4 invalid on RDNA; idle stutter from `r.SceneRenderTargetResizeMethod` (set to 2); `ProcessRainOnVehicle` rate-limit; parked engine-sound loop fix. Relevant to any overlay on the D3D12 path.
- Co-op UI/chat/voice (ARCHITECTURE.md) can reuse the SkyGfxDE overlay pattern; D3D12 needs the fixes above.

## Verdict (feasibility)
- Technical: feasible as an ASI + MinHook + signature-scanned port, with per-build sigs (≥2 builds) and an entry-stub check. Co-op netcode can be reimplemented against DE's UE actors/classic core; no existing DE netcode mod to copy.
- Save: needs a DE 1.1x save reader (1.0x is incompatible).
- Legal/ToS: Rockstar guidelines restrict network multiplayer mods to Creator Platform or direct license; distribution is high risk. Local/private use is the only low-risk path [INFERENCE].
- Unknowns: DE build version (1.112 or not); DE 2P script enable path; full Rockstar guideline text; SteamDB patch count.
