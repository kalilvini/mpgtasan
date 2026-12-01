// Android (arm64 libUE4.so 1.87.0) rows of docs/de/map_peds.tsv: A_ROW(Id, mangled symbol, addend).
// A TODO line is a row not resolved yet: the Id stays 0 and its module switches off.
A_ROW(CCarCtrl_CountDownToCarsAtStart, "_ZN8CCarCtrl22CountDownToCarsAtStartE", 0)  // auto: CCarCtrl::CountDownToCarsAtStart
A_ROW(CCarCtrl_GenerateRandomCars, "_ZN8CCarCtrl18GenerateRandomCarsEv", 0)  // auto: CCarCtrl::GenerateRandomCars()
A_ROW(CCarCtrl_PossiblyRemoveVehicle, "_ZN8CCarCtrl21PossiblyRemoveVehicleEP8CVehicle", 0)  // auto: CCarCtrl::PossiblyRemoveVehicle(CVehicle*)
A_ROW(CCarGenerator_Process, "_ZN13CCarGenerator7ProcessEv", 0)  // auto: CCarGenerator::Process()
A_ROW(CEntity_GetIsOnScreen, "_ZN7CEntity13GetIsOnScreenEv", 0)  // auto: CEntity::GetIsOnScreen()
A_ROW(CPed_CanBeDeleted, "_ZN4CPed12CanBeDeletedEv", 0)  // auto: CPed::CanBeDeleted()
A_ROW(CPed_SetMoveAnim, "_ZN4CPed11SetMoveAnimEv", 0)  // auto: CPed::SetMoveAnim()
A_ROW(CPopulation_AddToPopulation, "_ZN11CPopulation15AddToPopulationEffff", 0)  // auto: CPopulation::AddToPopulation(float, float, float, float)
A_ROW(CPopulation_ManagePed, "_ZN11CPopulation9ManagePedEP4CPedRK7CVector", 0)  // auto: CPopulation::ManagePed(CPed*, CVector const&)
// TODO CPopulation_PopulateInterior_call [callsite] unused on Android: PopulateInterior is hooked as a function (CPopulation_PopulateInterior), its only caller is a tail B with no BL site. PC name: CPopulation::PopulateInterior.call
A_NEW(CPopulation_PopulateInterior, "_ZN11CPopulation16PopulateInteriorEi7CVector", 0)  // by value (s0..s2); its only caller is a tail B (CEntryExit::GenerateAmbientPeds), so the function itself is hooked
A_ROW(CPopulation_m_CountDownToPedsAtStart, "_ZN11CPopulation24m_CountDownToPedsAtStartE", 0)  // auto: CPopulation::m_CountDownToPedsAtStart
A_ROW(CStreaming_RequestSpecialModel, "_ZN10CStreaming19RequestSpecialModelEiPKci", 0)  // auto: CStreaming::RequestSpecialModel(int, char const*, int)
A_ROW(CTaskManager_FindActiveTaskByType, "_ZNK12CTaskManager20FindActiveTaskByTypeEi", 0)  // auto: CTaskManager::FindActiveTaskByType(int) const
A_ROW(InteriorGroup_c_SetupPeds0, "_ZN15InteriorGroup_c14SetupHousePedsEv", 0)  // SetupPeds dispatch: type 0 -> SetupHousePeds [INFERENCE: from InteriorGroup_c::SetupPeds's dispatch on +0x1A]
A_ROW(InteriorGroup_c_SetupPeds1, "_ZN15InteriorGroup_c13SetupShopPedsEv", 0)  // SetupPeds dispatch: type 1 -> SetupShopPeds [INFERENCE: same dispatch]
