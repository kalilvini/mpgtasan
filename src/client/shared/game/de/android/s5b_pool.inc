// Android (arm64 libUE4.so 1.87.0) rows of docs/de/map_s5b_pool.tsv: A_ROW(Id, mangled symbol, addend).
// A TODO line is a row not resolved yet: the Id stays 0 and its module switches off.
// CEntity_CreateRwObject has no Android row: Pool calls the CObject override below (its base is CEntity::CreateActor).
A_NEW(CObject_CreateActor, "_ZN7CObject11CreateActorEv", 0)  // Android: CObject::CreateActor() 0x055838E0; calls the base CEntity::CreateActor() 0x05437310 (stores the actor at +0x20, returns it), then CObject setup
