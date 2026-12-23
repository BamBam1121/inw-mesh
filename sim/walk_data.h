#pragma once
namespace walkdata {
enum Set { NORMAL, EMPTY, HEAVY };
void fill(Set s);              // contacts, channels, messages and what the radio has heard
void discover(int n);          // n repeaters answer a "discover repeaters nearby"
}
