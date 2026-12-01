// Android (arm64 libUE4.so 1.87.0) rows of docs/de/map_camera.tsv: A_ROW(Id, mangled symbol, addend).
// A TODO line is a row not resolved yet: the Id stays 0 and its module switches off.
A_ROW(CCam_Process_AimWeapon, "_ZN4CCam17Process_AimWeaponERK7CVectorfff", 0)  // auto: CCam::Process_AimWeapon(CVector const&, float, float, float)
A_ROW(CCamera_CamShake, "_ZN7CCamera8CamShakeEffff", 0)  // auto: CCamera::CamShake(float, float, float, float)
A_ROW(CCamera_Find3rdPersonCamTargetVector, "_ZN7CCamera28Find3rdPersonCamTargetVectorEf7CVectorRS0_S1_", 0)  // auto: CCamera::Find3rdPersonCamTargetVector(float, CVector, CVector&, CVector&)
A_ROW(CDraw_ms_fAspectRatio, "_ZN5CDraw15ms_fAspectRatioE", 0)  // auto: CDraw::ms_fAspectRatio
A_ROW(CDraw_ms_fFOV, "_ZN5CDraw7ms_fFOVE", 0)  // auto: CDraw::ms_fFOV
// TODO CPad_GetTarget [fn] no symbol of that name. PC name: CPad::GetTarget
A_ROW(CPad_GetWeapon, "_ZN4CPad9GetWeaponEP4CPedi", 0)  // auto: CPad::GetWeapon(CPed*, int)
A_ROW(CStats_IncrementStat, "_ZN6CStats13IncrementStatEtf", 0)  // auto: CStats::IncrementStat(unsigned short, float)
A_ROW(CStats_StatTypesFloat, "_ZN6CStats14StatTypesFloatE", 0)  // auto: CStats::StatTypesFloat
A_ROW(CStats_StatTypesInt, "_ZN6CStats12StatTypesIntE", 0)  // auto: CStats::StatTypesInt
A_ROW(TheCamera, "TheCamera", 0)  // auto: TheCamera global base 0xaac6700
A_ROW(TheCamera_m_PlayerWeaponMode, "TheCamera", 0x6CC)  // proven: CCamera::SetNewPlayerWeaponMode 0x542ca48 strh [x0,#0x6cc] mode, str [x0,#0x6d0] duration, strh [x0,#0x6d4]/[x0,#0x6d6] zoom; CCamera::ClearPlayerWeaponMode 0x541b4bc strh [x0,#0x6cc]
A_ROW(TheCamera_m_aCams_0_m_nMode, "TheCamera", 0x1B0)  // proven: CCamera::CamShake 0x5423c28 cam base = this+0x1B0+idx*0x1B8
A_ROW(TheCamera_m_bUseMouse3rdPerson, "TheCamera", 0x5A)  // proven: CCam::Process_AimWeapon 0x540be58 ldrb [x26,#0x5a], x26 = TheCamera
A_ROW(TheCamera_m_fCamShakeForce, "TheCamera", 0x13C)  // proven: CCamera::CamShake ldr s2,[x0,#0x13c]
A_ROW(TheCamera_m_fOrientation, "TheCamera", 0x160)  // proven: CCamera::Process 0x5426668 str s0,[x19,#0x160] (x19 = this; same base reads bFading [x19,#0x55])
A_ROW(TheCamera_m_nActiveCam, "TheCamera", 0x5B)  // proven: CCamera::CamShake ldrb [x0,#0x5b]
A_ROW(TheCamera_m_uiCamShakeStart, "TheCamera", 0x5C)  // proven: CCamera::CamShake ldr w10,[x0,#0x5c]
A_ROW(TheCamera_m_vecAimingTargetCoors, "TheCamera", 0x6F0)  // proven: CCamera::UpdateAimingCoors 0x542cfdc str x9,[x0,#0x6f0] (x,y) and str w8,[x0,#0x6f8] (z)
