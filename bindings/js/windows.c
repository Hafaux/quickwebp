/* SPDX-License-Identifier: Apache-2.0
 * The import library calls the runtime node.exe. Resolve its Node-API
 * functions from the running executable so Bun can load this module too. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <delayimp.h>
#include <string.h>

static FARPROC WINAPI runtime(unsigned event, PDelayLoadInfo info) {
  if (event != dliNotePreLoadLibrary || _stricmp(info->szDll, "node.exe"))
    return NULL;
  return (FARPROC)GetModuleHandleW(NULL);
}

#if defined(_MSC_VER)
const PfnDliHook __pfnDliNotifyHook2 = runtime;
#else
PfnDliHook __pfnDliNotifyHook2 = runtime;
#endif
