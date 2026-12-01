// Android (arm64 libUE4.so 1.87.0) rows of docs/de/map_s4c.tsv: A_ROW(Id, mangled symbol, addend).
// A TODO line is a row not resolved yet: the Id stays 0 and its module switches off.
A_ROW(CEventGroup_Add, "_ZN11CEventGroup3AddER6CEventb", 0)  // auto: CEventGroup::Add(CEvent&, bool)
// TODO CEventScriptCommand_vtable [global_ref] no symbol of that name. PC name: CEventScriptCommand::vtable
A_ROW(CGarage_CalcDistToGarageRectangleSquared, "_ZN7CGarage32CalcDistToGarageRectangleSquaredEff", 0)  // auto: CGarage::CalcDistToGarageRectangleSquared(float, float)
A_ROW(CGarage_SlideDoorClosed, "_ZN7CGarage15SlideDoorClosedEv", 0)  // auto: CGarage::SlideDoorClosed()
A_ROW(CGarage_SlideDoorOpen, "_ZN7CGarage13SlideDoorOpenEv", 0)  // auto: CGarage::SlideDoorOpen()
A_ROW(CPopulation_AddToPopulation_IsPositionClearForPed_call, "_ZN11CPopulation15AddToPopulationEffff", 0x980)  // BL 0x55f6380 = FindObjectsKindaColliding call (IsPositionClearForPed), verified by disassembly
A_ROW(CPopulation_GeneratePedsAtAttractors_call, "_ZN11CPopulation6UpdateEb", 0x590)  // BL 0x55f50f4 in CPopulation::Update; x0 unused after it
A_ROW(CPopulation_RemoveAllRandomPeds_call, "_ZN10CEntryExit18TransitionFinishedEP4CPed", 0x684)  // BL 0x536bc7c in CEntryExit::TransitionFinished
A_ROW(CTagManager_SetAlphaInArea, "_ZN11CTagManager14SetAlphaInAreaER5CRecth", 0)  // auto: CTagManager::SetAlphaInArea(CRect&, unsigned char)
// TODO CTaskComplexGoPickUpEntity_ctor [fn] no symbol of that name. PC name: CTaskComplexGoPickUpEntity::ctor
A_ROW(CTask_operator_new, "_ZN5CTasknwEm", 0)  // auto: CTask::operator new(unsigned long)
// TODO CWeapon_TakePhotograph_call [callsite] callsite/insn: needs the arm64 site. PC name: CWeapon::TakePhotograph.call. candidates: _ZN7CWeapon14TakePhotographEP7CEntityP7CVector = CWeapon::TakePhotograph(CEntity*, CVector*)
