// Android (arm64 libUE4.so 1.87.0) rows of docs/de/map_ped.tsv: A_ROW(Id, mangled symbol, addend).
// A TODO line is a row not resolved yet: the Id stays 0 and its module switches off.
A_ROW(CAnimBlendAssociation_SetCurrentTime, "_ZN21CAnimBlendAssociation14SetCurrentTimeEf", 0)  // auto: CAnimBlendAssociation::SetCurrentTime(float)
// TODO CAnimManager_AddAnimation_group_id [fn] ambiguous. PC name: CAnimManager::AddAnimation(group,id). candidates: _ZN12CAnimManager12AddAnimationEP11AGTASKActor12AssocGroupId11AnimationId = CAnimManager::AddAnimation(AGTASKActor*, AssocGroupId, AnimationId); _ZN12CAnimManager12AddAnimationEP11AGTASKActorP19CAnimBlendHierarchyib = CAnimManager::AddAnimation(AGTASKActor*, CAnimBlendHierarchy*, int, bool)
A_ROW(CAnimManager_BlendAnimation, "_ZN12CAnimManager14BlendAnimationEP11AGTASKActor12AssocGroupId11AnimationIdf", 0)  // CAnimManager::BlendAnimation(AGTASKActor*, AssocGroupId, AnimationId, float)
A_ROW(CAnimManager_BlendAnimation_hier, "_ZN12CAnimManager14BlendAnimationEP11AGTASKActorP19CAnimBlendHierarchyif", 0)  // CAnimManager::BlendAnimation(AGTASKActor*, CAnimBlendHierarchy*, int, float)
A_ROW(CAnimManager_GetAnimationBlockIndex, "_ZN12CAnimManager22GetAnimationBlockIndexEPKc", 0)  // auto: CAnimManager::GetAnimationBlockIndex(char const*)
// TODO CCheat_AddToCheatString_call [callsite] callsite/insn: needs the arm64 site. PC name: CCheat::AddToCheatString.call. candidates: _ZN6CCheat16AddToCheatStringEcb = CCheat::AddToCheatString(char, bool)
// TODO CCheat_ApplyCheat [fn] no symbol of that name. PC name: CCheat::ApplyCheat
