// Force-included in every Android translation unit (Android.mk, cc.sh): POSIX names of the few MSVC CRT calls the code uses.
#pragma once
#include <strings.h>
#define _stricmp strcasecmp
#define _strnicmp strncasecmp
