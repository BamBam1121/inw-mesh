// The PC's own files, for the simulated flash, SD card and settings storage. The only
// file that touches the PC's disk on their behalf is hw_host.cpp, and it works inside
// one folder: the code under test deletes whole trees, so every path is checked here
// and anything that would leave the folder is refused.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>

namespace host {
// Where everything lives. Created if missing, with a marker file; a folder that is
// already there without the marker is refused, and so is any name but "simdata".
bool setRoot(const char* dir, std::string& err);
const std::string& root();

// All paths below are relative to the root, with '/' between names, each name already
// made safe by enc(). False or nullptr for one that would leave it.
bool safe(const std::string& rel);
std::string enc(const std::string& name);     // any name as one harmless file name
std::string dec(const std::string& name);

enum Kind { NONE, IS_FILE, IS_DIR };
Kind kind(const std::string& rel);
long size(const std::string& rel);
FILE* open(const std::string& rel, const char* mode);
bool truncate(const std::string& rel, long size);
bool remove(const std::string& rel);          // a file
bool rename(const std::string& a, const std::string& b);
bool mkdir(const std::string& rel);
bool mkdirs(const std::string& rel);
bool rmdir(const std::string& rel);           // empty
bool list(const std::string& rel, std::vector<std::string>& names);   // sorted
bool removeTree(const std::string& rel);      // never the root itself
bool copyTree(const std::string& from, const std::string& to);
uint64_t treeBytes(const std::string& rel);
bool readAll(const std::string& rel, std::string& out);
bool writeAll(const std::string& rel, const std::string& data);

// This program again, with these arguments; waits for it and returns its exit code.
int runSelf(const std::vector<std::string>& args, const std::string& logRel);
void watchdog(uint32_t ms, int code);         // ends THIS process if it is still going then
uint32_t trueRandom();
}
