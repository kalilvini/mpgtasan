// Android (arm64 libUE4.so 1.87.0) rows of docs/de/map_ui.tsv: A_ROW(Id, mangled symbol, addend).
// A TODO line is a row not resolved yet: the Id stays 0 and its module switches off.
A_ROW(CFont_GetStringWidth, "_ZN5CFont14GetStringWidthEPthh", 0)  // auto: CFont::GetStringWidth(unsigned short*, unsigned char, unsigned char)
A_ROW(CFont_PrintString, "_ZN5CFont11PrintStringEffPt", 0)  // auto: CFont::PrintString(float, float, unsigned short*)
A_ROW(CFont_RenderFontBuffer, "_ZN5CFont16RenderFontBufferEv", 0)  // auto: CFont::RenderFontBuffer()
A_ROW(CFont_SetColor, "_ZN5CFont8SetColorE5CRGBA", 0)  // auto: CFont::SetColor(CRGBA)
A_ROW(CFont_SetDropColor, "_ZN5CFont12SetDropColorE5CRGBA", 0)  // auto: CFont::SetDropColor(CRGBA)
A_ROW(CFont_SetFontStyle, "_ZN5CFont12SetFontStyleEh", 0)  // auto: CFont::SetFontStyle(unsigned char)
A_ROW(CFont_State, "_ZN5CFont7DetailsE", 0)  // 64 bytes; same offsets as PC: SetScale +4/+8, SetJustify +0x18, SetOrientation +0x19, SetBackground +0x1B/+0x1C, SetProportional +0x1D, SetWrapx +0x28, SetEdge +0x36/+0x3B/+0x3C
// TODO CSprite2d_CurrentSprite [global_ref] no symbol of that name. PC name: CSprite2d::CurrentSprite
// TODO CSprite2d_DrawTexturedQuad [fn] no symbol of that name. PC name: CSprite2d::DrawTexturedQuad
// TODO CSprite2d_FillRectVertices [fn] no symbol of that name. PC name: CSprite2d::FillRectVertices
// TODO CSprite2d_QuadVertices [global_ref] no symbol of that name. PC name: CSprite2d::QuadVertices
// TODO CSprite2d_SubmitQuad [fn] no symbol of that name. PC name: CSprite2d::SubmitQuad
// TODO CWeaponIcon_GetTextureName [fn] no symbol of that name. PC name: CWeaponIcon::GetTextureName
A_NEW(CSprite2d_DrawRect, "_ZN9CSprite2d8DrawRectERK5CRectRK5CRGBA", 0)  // static, no this, 208 bytes, verified by disassembly
A_ROW(FMemory_Free, "_ZN7FMemory4FreeEPv", 0)  // auto: FMemory::Free(void*)
// Android: RsGlobal is the 72-byte object (0x0ae25ba8); PC's RsGlobal::VirtualScreenWidth is RsGlobal+8 (maxW, +0xC maxH).
// UNPROVEN: layout inferred from the PC struct, not disassembled. Device check: ui::ScreenWidth() equals the screen width.
A_ROW(RsGlobal_VirtualScreenWidth, "RsGlobal", 8)  // unproven: RsGlobal+8 (maxW), see above
A_NEW(UPlayerInput_InputTouch, "_ZN12UPlayerInput10InputTouchEjN10ETouchType4TypeERK9FVector2Df9FDateTimej", 0)  // 0x09623c18; prologue: this x0, handle w1, type w2, FVector2D* x3. Return type not in mangling (assumed void).
// Touch (UE4.26 Android launch): QueueTouchInput is static, x0 = TArray<TouchInput>*, element stride 0x1C (`mov w10,#0x1c; mul`).
A_NEW(FAndroidInputInterface_QueueTouchInput, "_ZN22FAndroidInputInterface15QueueTouchInputERK6TArrayI10TouchInput22TSizedDefaultAllocatorILi32EEE", 0)  // 0x06855ad8
A_NEW(GSystemResolution, "GSystemResolution", 0)  // {u32 ResX, ResY, ...}: the render surface, the space of TouchInput positions (a tap at 1356,66 of the 2712x1220 display arrived as 800,39)
// The text box (TextInput.java) takes the window's focus, and the game opens its pause menu on that:
// UGameterface::StartPauseMenuFromFocusLoss(FViewport*) -> bool (reached by a tail `b` from 0x564ffb8) is held back meanwhile.
A_NEW(UGameterface_StartPauseMenuFromFocusLoss, "_ZN12UGameterface27StartPauseMenuFromFocusLossEP9FViewport", 0)  // 0x04b1cd70
