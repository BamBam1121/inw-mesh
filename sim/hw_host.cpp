// See hw_host.h. On its own so Windows' headers stay out of the firmware's code.
#include <windows.h>
#include <ctype.h>
#include <fcntl.h>
#include <io.h>
#include <string.h>
#include <algorithm>
#include "hw_host.h"

namespace host {
static std::string s_root;
static const char* MARK = ".squatch-sim-data";

const std::string& root() { return s_root; }

static DWORD attrs(const std::string& p) { return GetFileAttributesA(p.c_str()); }

bool setRoot(const char* dir, std::string& err) {
  char full[MAX_PATH];
  const DWORD n = GetFullPathNameA(dir, sizeof(full), full, nullptr);
  if (!n || n >= sizeof(full)) { err = "bad path"; return false; }
  std::string p = full;
  while (!p.empty() && (p.back() == '\\' || p.back() == '/')) p.pop_back();
  const size_t sl = p.find_last_of('\\');
  if (sl == std::string::npos || p.substr(sl + 1) != "simdata") { err = "the data folder must be called simdata"; return false; }
  const std::string mark = p + "\\" + MARK;
  const DWORD a = attrs(p);
  if (a == INVALID_FILE_ATTRIBUTES) {
    if (!CreateDirectoryA(p.c_str(), nullptr)) { err = "can't create " + p; return false; }
    FILE* f = fopen(mark.c_str(), "wb");
    if (!f) { err = "can't mark " + p; return false; }
    fputs("simulated device storage: sim/hw_host.cpp deletes things in here\n", f);
    fclose(f);
  } else if (!(a & FILE_ATTRIBUTE_DIRECTORY) || (a & FILE_ATTRIBUTE_REPARSE_POINT) || attrs(mark) == INVALID_FILE_ATTRIBUTES) {
    err = p + " is there already and is not a simulator data folder";
    return false;
  }
  s_root = p;
  return true;
}

// Every name plain, and nothing on the way a link to somewhere else.
bool safe(const std::string& rel) {
  if (s_root.empty() || rel.empty()) return false;
  std::string at = s_root;
  size_t i = 0;
  while (i <= rel.size()) {
    size_t j = rel.find('/', i);
    if (j == std::string::npos) j = rel.size();
    const std::string name = rel.substr(i, j - i);
    if (name.empty() || name == "." || name == ".." || name.back() == '.' || name.back() == ' ') return false;
    for (char c : name) if ((unsigned char)c < 32 || strchr("\\/:*?\"<>|", c)) return false;
    at += "\\" + name;
    if (at.size() >= MAX_PATH - 2) return false;
    const DWORD a = attrs(at);
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    i = j + 1;
  }
  return true;
}

static bool path(const std::string& rel, std::string& out) {
  if (!safe(rel)) { fprintf(stderr, "[host] REFUSED: %s\n", rel.c_str()); return false; }
  out = s_root;
  out += '\\';
  for (char c : rel) out += c == '/' ? '\\' : c;
  return true;
}

std::string enc(const std::string& n) {
  static const char H[] = "0123456789ABCDEF";
  // Windows' device names, with or without an extension: con, nul, com1...
  static const char* const DEV[] = {"con", "prn", "aux", "nul", "com", "lpt"};
  std::string stem;
  for (char c : n.substr(0, n.find('.'))) stem += (char)tolower((unsigned char)c);
  bool dev = false;
  for (const char* d : DEV) {
    const bool port = !strcmp(d, "com") || !strcmp(d, "lpt");
    if (port ? stem.size() == 4 && !stem.compare(0, 3, d) && isdigit((unsigned char)stem[3]) : stem == d) dev = true;
  }
  std::string o;
  for (size_t i = 0; i < n.size(); i++) {
    const unsigned char c = (unsigned char)n[i];
    const bool edge = i == 0 || i + 1 == n.size();
    const bool plain = isalnum(c) || c == '_' || c == '-' || ((c == '.' || c == ' ') && !edge);
    if (plain && !(dev && i == 0)) o += (char)c;
    else { o += '%'; o += H[c >> 4]; o += H[c & 15]; }
  }
  return o;
}

std::string dec(const std::string& n) {
  std::string o;
  for (size_t i = 0; i < n.size(); i++) {
    if (n[i] == '%' && i + 2 < n.size()) { o += (char)strtol(n.substr(i + 1, 2).c_str(), nullptr, 16); i += 2; }
    else o += n[i];
  }
  return o;
}

Kind kind(const std::string& rel) {
  std::string p;
  if (!path(rel, p)) return NONE;
  const DWORD a = attrs(p);
  return a == INVALID_FILE_ATTRIBUTES ? NONE : (a & FILE_ATTRIBUTE_DIRECTORY) ? IS_DIR : IS_FILE;
}

long size(const std::string& rel) {
  FILE* f = open(rel, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  const long n = ftell(f);
  fclose(f);
  return n;
}

FILE* open(const std::string& rel, const char* mode) {
  std::string p;
  return path(rel, p) ? fopen(p.c_str(), mode) : nullptr;
}

bool truncate(const std::string& rel, long n) {
  FILE* f = open(rel, "r+b");
  if (!f) return false;
  const bool ok = _chsize(_fileno(f), n) == 0;
  fclose(f);
  return ok;
}

bool remove(const std::string& rel) { std::string p; return path(rel, p) && DeleteFileA(p.c_str()); }
bool rename(const std::string& a, const std::string& b) {
  std::string p, q;
  return path(a, p) && path(b, q) && MoveFileExA(p.c_str(), q.c_str(), 0);
}
bool mkdir(const std::string& rel) { std::string p; return path(rel, p) && CreateDirectoryA(p.c_str(), nullptr); }
bool mkdirs(const std::string& rel) {
  for (size_t i = 0; i <= rel.size(); i++)
    if (i == rel.size() || rel[i] == '/') { const std::string d = rel.substr(0, i); if (kind(d) == NONE && !mkdir(d)) return false; }
  return kind(rel) == IS_DIR;
}
bool rmdir(const std::string& rel) { std::string p; return path(rel, p) && RemoveDirectoryA(p.c_str()); }

bool list(const std::string& rel, std::vector<std::string>& names) {
  names.clear();
  std::string p;
  if (!path(rel, p)) return false;
  WIN32_FIND_DATAA d;
  HANDLE h = FindFirstFileA((p + "\\*").c_str(), &d);
  if (h == INVALID_HANDLE_VALUE) return false;
  do {
    const std::string n = d.cFileName;
    if (n != "." && n != "..") names.push_back(n);
  } while (FindNextFileA(h, &d));
  FindClose(h);
  std::sort(names.begin(), names.end());
  return true;
}

bool removeTree(const std::string& rel) {
  const Kind k = kind(rel);              // refuses a link anywhere on the way
  if (k == NONE) return true;
  if (k == IS_FILE) return remove(rel);
  std::vector<std::string> names;
  list(rel, names);
  bool ok = true;
  for (auto& n : names) ok = removeTree(rel + "/" + n) && ok;
  return rmdir(rel) && ok;
}

bool readAll(const std::string& rel, std::string& out) {
  out.clear();
  FILE* f = open(rel, "rb");
  if (!f) return false;
  char b[4096];
  size_t n;
  while ((n = fread(b, 1, sizeof(b), f)) > 0) out.append(b, n);
  fclose(f);
  return true;
}

bool writeAll(const std::string& rel, const std::string& d) {
  FILE* f = open(rel, "wb");
  if (!f) return false;
  const bool ok = fwrite(d.data(), 1, d.size(), f) == d.size();
  return fclose(f) == 0 && ok;
}

bool copyTree(const std::string& from, const std::string& to) {
  const Kind k = kind(from);
  if (k == NONE) return false;
  if (k == IS_FILE) { std::string d; return readAll(from, d) && writeAll(to, d); }
  if (!mkdirs(to)) return false;
  std::vector<std::string> names;
  list(from, names);
  for (auto& n : names) if (!copyTree(from + "/" + n, to + "/" + n)) return false;
  return true;
}

uint64_t treeBytes(const std::string& rel) {
  const Kind k = kind(rel);
  if (k == IS_FILE) return (uint64_t)size(rel);
  uint64_t t = 0;
  std::vector<std::string> names;
  if (k == IS_DIR && list(rel, names)) for (auto& n : names) t += treeBytes(rel + "/" + n);
  return t;
}

int runSelf(const std::vector<std::string>& args, const std::string& logRel) {
  char exe[MAX_PATH];
  GetModuleFileNameA(nullptr, exe, sizeof(exe));
  std::string cmd = std::string("\"") + exe + "\"";
  for (auto& a : args) cmd += " \"" + a + "\"";       // our own arguments: no quotes in them
  std::string lp;
  SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, TRUE};
  HANDLE log = INVALID_HANDLE_VALUE;
  if (path(logRel, lp))
    log = CreateFileA(lp.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, &sa, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  STARTUPINFOA si = {};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = si.hStdError = log;
  si.hStdInput = INVALID_HANDLE_VALUE;
  PROCESS_INFORMATION pi = {};
  std::vector<char> buf(cmd.begin(), cmd.end());
  buf.push_back(0);
  const BOOL ok = CreateProcessA(exe, buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
  if (!ok) return -1;
  WaitForSingleObject(pi.hProcess, INFINITE);         // it ends itself: watchdog()
  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  return (int)code;
}

static uint32_t s_wdMs;
static int s_wdCode;
static DWORD WINAPI wd(void*) { Sleep(s_wdMs); fprintf(stderr, "[host] still running: stopped\n"); _exit(s_wdCode); return 0; }
void watchdog(uint32_t ms, int code) {
  s_wdMs = ms; s_wdCode = code;
  CloseHandle(CreateThread(nullptr, 0, wd, nullptr, 0, nullptr));
}

uint32_t trueRandom() {
  LARGE_INTEGER c;
  QueryPerformanceCounter(&c);
  static uint32_t x = 0;
  x = (x ^ (uint32_t)c.QuadPart ^ (GetCurrentProcessId() << 16)) * 2654435761u + 0x9E3779B9u;
  return x ^ (x >> 15);
}
}  // namespace host
