// MeshCore's text commands for this device's own settings (GitHub issue #15), typed in
// Tools > console: this device. InwNode::selfCli and cliAppend live in selfcli.cpp.
#pragma once
#include <Arduino.h>

namespace selfcli {
// A command that could take this device off the mesh, or put it to work for others: what to
// ask before it is run. False: it can just run (or it is wrong, and will only say so).
bool question(const char* cmd, String& ask, String& detail);
// The settings, for the list of commands: what each is now. nullptr past the last.
const char* name(int i);
bool canSet(int i);
String now(int i);
}
