// Android (arm64 libUE4.so 1.87.0) CPad getter mappings: A_ROW(Id, mangled symbol, addend).
// Mapped by flag offsets, source order, caller contexts, return types, and parameter kinds.

A_ROW(CPad_Getter_1155970, "_ZN4CPad20GetSteeringLeftRightEv", 0)  // 0546d678; evidence: flag +0x30 / source order (first stick getter) / return WIDE (short) / args A0 none
A_ROW(CPad_Getter_1155D40, "_ZN4CPad17GetSteeringUpDownEv", 0)  // 0546dab0; evidence: flag +0x30 / source order (pairs with SteeringLR) / return WIDE (short) / args A0 none
A_ROW(CPad_Getter_1155F00, "_ZN4CPad18GetCarGunLeftRightEv", 0)  // 0546dcc4; evidence: flag +0x30 (reads right stick X +0x36) / source order / return WIDE (short) / args A0 none
A_ROW(CPad_Getter_1155FF0, "_ZN4CPad15GetCarGunUpDownEv", 0)  // 0546dcd8; evidence: flag +0x30 (reads right stick Y +0x38, negates) / source order (pairs with CarGunLR) / return WIDE (short) / args A0 none
A_ROW(CPad_Getter_1156B00, "_ZN4CPad13GetTurretLeftEv", 0)  // 0546ea98; evidence: flag +0x30 / source order (follows GetLookRight) / vehicle turret caller 13B05C7 / return W1 (bool) / args A0 none
A_ROW(CPad_Getter_1156C20, "_ZN4CPad14GetTurretRightEv", 0)  // 0546eb00; evidence: flag +0x30 / source order (pairs with TurretLeft) / vehicle turret caller 13B05D3 / return W1 (bool) / args A0 none
A_ROW(CPad_Getter_1156D40, "_ZN4CPad15GetJetpackHoverEv", 0)  // 0546ec68; evidence: flag +0x169 (matches PC +0x16D via 4-byte shift) / return W1 (bool) / args A0 none
A_ROW(CPad_Getter_1156FB0, "_ZN4CPad19GetLookBehindForCarEv", 0)  // 0546eeec; evidence: flag +0x30 / source order (precedes LookBehindForPed) / return W1 (bool) / args A0 none
A_ROW(CPad_Getter_1157130, "_ZN4CPad19GetLookBehindForPedEv", 0)  // 0546f150; evidence: shared camera caller with LookLeft/Right at 1103D27 / return W1 (bool) / args A0 none
A_ROW(CPad_Getter_1157420, "_ZN4CPad12HornJustDownEv", 0)  // 0546f2fc; evidence: flag +0x148 (matches PC +0x14C via 4-byte shift) / horn flag check / return W1 (bool) / args A0 none
A_ROW(CPad_Getter_11579D0, "_ZN4CPad16GetHydraulicJumpEv", 0)  // 0546f840; evidence: flag +0x30 / vehicle action order after CarGunFired / return WIDE (short) / args A0 none
A_ROW(CPad_Getter_1157A50, "_ZN4CPad12GetHandBrakeEv", 0)  // 054703b0; evidence: flag +0x30 / vehicle control order before brake / return WIDE (short) / args A0 none
A_ROW(CPad_Getter_1157BB0, "_ZN4CPad7UseBombEv", 0)  // 0547030c; evidence: flag +0x30 / source order (adjacent to UseRocket at +0x20 bytes) / return W1 (bool) / args A0 none
A_ROW(CPad_Getter_1157BE0, "_ZN4CPad9UseRocketEv", 0)  // 0547032c; evidence: flag +0x30 / source order (pairs with UseBomb) / return W1 (bool) / args A0 none
A_ROW(CPad_Getter_1157F50, "_ZN4CPad8GetBrakeEv", 0)  // 05470ad4; evidence: proven match in CAEVehicleAudioEntity::Service (writes +0x2A on both) / return WIDE (short) / args A0 none
// TODO CPad_Getter_11584C0: CPad::DropItemJustDown (054710fc) / CPad::GetMeleeAttack (054711ac); contains aim action read at 11585AB; no distinctive prologue match on Android
// TODO CPad_Getter_1158760: CPad::GetMeleeAttack (054711ac) / CPad::MeleeAttackJustDown (054712a4); between vehicle exit and accelerate; multiple melee candidates in block
A_ROW(CPad_Getter_1158830, "_ZN4CPad13GetAccelerateEv", 0)  // 0547070c; evidence: proven match in CAEVehicleAudioEntity::Service (writes +0x28 on both) / return WIDE (short) / args A0 none
// TODO CPad_Getter_1158B80: CPad::MeleeAttackJustDown (054712a4) / CPad::GetBlock (05471924); generic prologue before weapon cycle; ambiguous candidate in melee/combat block
A_ROW(CPad_Getter_1158BE0, "_ZN4CPad23CycleWeaponLeftJustDownEv", 0)  // 05471580; evidence: flag +0x15D (matches PC +0x161 via 4-byte shift) / return W1 (bool) / args A0 none
A_ROW(CPad_Getter_1158C50, "_ZN4CPad24CycleWeaponRightJustDownEv", 0)  // 05471730; evidence: flag +0x15D (matches PC +0x161 via 4-byte shift) / return W1 (bool) / args A0 none
A_ROW(CPad_Getter_1158E30, "_ZN4CPad12GetAutoClimbEv", 0)  // 054725a4; evidence: identical prologue (0x30 stack frame, mov rbx/rcx, xor ecx/ecx) / return W1 (bool) / args A0 none
A_ROW(CPad_Getter_1158F30, "_ZN4CPad15GetBunnyHopDownEv", 0)  // 05472910; evidence: leaf function with no stack frame / flag +0x15E (matches PC +0x162 via 4-byte shift) / return W1 (bool) / args A0 none
A_ROW(CPad_Getter_1158F80, "_ZN4CPad7GetJumpEv", 0)  // 05472a88; evidence: flag +0x15E (matches PC +0x162 via 4-byte shift) / 0x20 stack frame match / return W1 (bool) / args A0 none
A_ROW(CPad_Getter_11590B0, "_ZN4CPad12JumpJustDownEv", 0)  // 05472bcc; evidence: flag +0x15E (matches PC +0x162 via 4-byte shift) / 0x28 stack frame match / return W1 (bool) / args A0 none
A_ROW(CPad_Getter_1159180, "_ZN4CPad9GetSprintEib", 0)  // 05472f94; evidence: unique parameter types (int, bool) matching (AD, AB) / source order after jump / return W1 (bool)
A_ROW(CPad_Getter_1159640, "_ZN4CPad13SniperZoomOutEv", 0)  // 05473558; evidence: shared caller ManageWeaponZoom at 110C22E (second zoom arg) / return W1 (bool) / args A0 none
A_ROW(CPad_Getter_1159720, "_ZN4CPad12SniperZoomInEv", 0)  // 05473428; evidence: shared caller ManageWeaponZoom at 110C21F (first zoom arg) / return W1 (bool) / args A0 none
A_ROW(CPad_Getter_1159800, "_ZN4CPad18AimWeaponLeftRightEP4CPedfbb15SensitivityType", 0)  // 05473764; evidence: matches 6-arg aim/look detour signature (CPed*, float, bool, bool, SensitivityType) / return float / args A0
A_ROW(CPad_GetTarget, "_ZN4CPad17GetEnterTargetingEv", 0)  // 05474ed8; evidence: flag +0x30 / source order immediately after WeaponJustDown / aim action check / return W1 (bool) / args A0 none
A_ROW(CPad_Getter_115B2D0, "_ZN4CPad16GetExitTargetingEv", 0)  // 05475108; evidence: distinctive imul by 0x1C0 (448) player stride / flag +0x30 / return W1 (bool) / args A0 none
// TODO CPad_Getter_115BCA0: tests DisablePlayerControls & 0x100; no matching CPad method exported after GetExitTargeting in libUE4.so
