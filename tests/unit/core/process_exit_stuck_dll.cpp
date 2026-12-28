/**
 * @file        tests/unit/core/process_exit_stuck_dll.cpp
 * @brief       For process_exit_test.cpp: a DLL whose exit code never returns, as a
 *              graphics driver's may when a thread ended inside it.
 *
 * @license     BSD 3-Clause License
 */

#include <windows.h>

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_DETACH) {
    Sleep(INFINITE);
  }
  return TRUE;
}
