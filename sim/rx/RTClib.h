#pragma once
#include <time.h>
class DateTime {
  struct tm _t;
public:
  DateTime(uint32_t s) { time_t t = s; _t = *gmtime(&t); }
  int year() const { return _t.tm_year + 1900; } int month() const { return _t.tm_mon + 1; } int day() const { return _t.tm_mday; }
  int hour() const { return _t.tm_hour; } int minute() const { return _t.tm_min; } int second() const { return _t.tm_sec; }
};
