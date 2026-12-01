#ifdef __ANDROID__
// libcoop.so: the SA:COOP game client as an AML mod (loaded from mods/ right after libUE4.so).
#include <mod/amlmod.h>

#include "shared/lib/core/Core.h"

MYMOD(net.sacoop.de, SACOOP, 0.2.2, RAZORRZR0)
NEEDGAME(com.rockstargames.gtasa.de)

ON_MOD_LOAD() { coop::core::Init(nullptr); }
#endif
