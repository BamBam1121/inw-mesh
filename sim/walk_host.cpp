// Crash and hang reporting for the walk. A crash prints where the walk was and the code
// addresses on the stack; sim/walk.py turns those into function names.
#include <windows.h>
#include <stdio.h>
#include "walk_host.h"

static const char* s_where = "";
static FILE* s_report = nullptr;
static volatile LONG s_beat = 0;
static HANDLE s_main = nullptr;
static constexpr DWORD HANG_S = 25;

double host_us() {
  static LARGE_INTEGER f = {};
  if (!f.QuadPart) QueryPerformanceFrequency(&f);
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return (double)t.QuadPart * 1e6 / (double)f.QuadPart;
}
void host_alive() { InterlockedIncrement(&s_beat); }

extern "C" char __ImageBase;
// The program's own code range, from its PE header.
static bool isCode(DWORD a) {
  const BYTE* b = (const BYTE*)&__ImageBase;
  const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(b + ((const IMAGE_DOS_HEADER*)b)->e_lfanew);
  const DWORD t = (DWORD)b + nt->OptionalHeader.BaseOfCode;
  return a >= t && a < t + nt->OptionalHeader.SizeOfCode;
}
static void tell(const char* kind, DWORD code, const CONTEXT& c) {
  FILE* out = s_report ? s_report : stdout;
  fprintf(out, "%s\t%s\tcode=%08lx at", kind, s_where, code);
  fprintf(out, " %lx", c.Eip);
  int n = 0;
  for (DWORD p = c.Esp & ~3u; n < 24 && !IsBadReadPtr((void*)p, 4) && p < c.Esp + 16384; p += 4)
    if (isCode(*(DWORD*)p)) { fprintf(out, " %lx", *(DWORD*)p); n++; }
  fprintf(out, "\n");
  fflush(out);
}
static LONG WINAPI onCrash(EXCEPTION_POINTERS* e) {
  tell("CRASH", e->ExceptionRecord->ExceptionCode, *e->ContextRecord);
  TerminateProcess(GetCurrentProcess(), 3);
  return EXCEPTION_EXECUTE_HANDLER;
}
static DWORD WINAPI watch(LPVOID) {
  LONG last = -1;
  for (DWORD still = 0;; ) {
    Sleep(1000);
    if (s_beat != last) { last = s_beat; still = 0; continue; }
    if (++still < HANG_S) continue;
    CONTEXT c;
    c.ContextFlags = CONTEXT_FULL;
    SuspendThread(s_main);
    GetThreadContext(s_main, &c);
    tell("HANG", 0, c);
    TerminateProcess(GetCurrentProcess(), 4);
  }
}
void host_guard(const char* where, FILE* report) {
  s_where = where; s_report = report;
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  SetUnhandledExceptionFilter(onCrash);
  DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &s_main, 0, FALSE, DUPLICATE_SAME_ACCESS);
  CreateThread(nullptr, 0, watch, nullptr, 0, nullptr);
}
