// Compiled only by Setup, together with the translation of the verified disc.
// No CRT, global constructors or SDK imports are needed.
#include "setup/module.h"
#include "functions.h"

extern "C" int _fltused = 0;

extern "C" __declspec(dllexport) void new_moon_load(p3fes::setup::Module* out) {
    *out = {guest::kFunctionTable, guest::kFunctionTableSize, guest::f_00100008};
}
