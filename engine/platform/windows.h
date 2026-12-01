// [d2linux P3] PE-line game TUs (VanillaPlusStash.cpp and friends) include
// <windows.h> directly. On the linux build every declaration the forced-include
// chain (d2_linux_compat.h -> platform-shadow d2_platform.h -> vp_host_api.h ->
// d2_linux_api.h) provides is already in scope before the TU body runs, so this
// header only has to exist and re-pull the shim surface for safety.
#pragma once
#include "platform/linux/d2_linux_compat.h"
#include "platform/linux/d2_linux_api.h"

// [d2linux P3.4c] d2_hangwatch.cpp needs the full _CONTEXT body (Fog/Debug.h's
// x86 shape) plus the three win32 conveniences below.
#include "Source/Fog/Debug.h"
#ifndef CONTEXT_FULL
#define CONTEXT_FULL 0x10007u  // CONTEXT_i386 | CONTROL | INTEGER | SEGMENTS
#endif
#ifndef TH32CS_SNAPTHREAD
#define TH32CS_SNAPTHREAD 0x4u
#endif
#ifndef ZeroMemory
#define ZeroMemory(Destination, Length) memset((Destination), 0, (Length))
#endif
