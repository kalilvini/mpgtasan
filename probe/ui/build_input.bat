@echo off
:: Builds probe\ui\bin\SACoopInputGate.asi (x64, llvm-mingw): the production ui::Input + mem layer + a test driver.
cd /d "%~dp0\..\.."
set TC=toolchain\llvm-mingw\bin
if not exist probe\ui\bin mkdir probe\ui\bin
if not exist probe\ui\obj mkdir probe\ui\obj
for %%f in (buffer hook trampoline) do %TC%\x86_64-w64-mingw32-clang.exe -c -w -O2 -Ithird_party/minhook/include -o probe/ui/obj/%%f.o third_party/minhook/src/%%f.c || exit /b 1
%TC%\x86_64-w64-mingw32-clang.exe -c -w -O2 -Ithird_party/minhook/include -o probe/ui/obj/hde64.o third_party/minhook/src/hde/hde64.c || exit /b 1
%TC%\x86_64-w64-mingw32-clang++.exe -shared -O2 -std=c++20 -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_WIN32_WINNT=0x0601 -Isrc -Isrc/client -Ithird_party/minhook/include -o probe/ui/bin/SACoopInputGate.asi probe/ui/InputGate.cpp src/client/shared/ui/input/Input.cpp src/client/shared/lib/memory/Memory.cpp src/common/lib/log/Log.cpp probe/ui/obj/buffer.o probe/ui/obj/hook.o probe/ui/obj/trampoline.o probe/ui/obj/hde64.o -luser32 -lkernel32 -static-libgcc -static-libstdc++ -Wl,-Bstatic -lwinpthread -Wl,-Bdynamic || exit /b 1
echo Built probe\ui\bin\SACoopInputGate.asi
