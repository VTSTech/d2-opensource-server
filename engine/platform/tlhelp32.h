// [d2linux P3.4c] the tool-help snapshot surface (d2_hangwatch.cpp's thread
// walk). The typedefs/functions live in the forced-include chain
// (d2_linux_api.h's THREADENTRY32 + vp_host_api.h's CreateToolhelp32Snapshot,
// backed by the /proc-walking shims) — this header only exists so the PE
// line's #include <tlhelp32.h> compiles.
#pragma once
#include "windows.h"
