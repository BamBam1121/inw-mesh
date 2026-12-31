// Only what audio_jingle.h, the M9's buzzer and bootguard.cpp ask for: sim/core0_test.cpp.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include "esp_timer.h"
using std::max; using std::min;
#ifndef PI
#define PI 3.1415926535897932384626433832795
#endif
#define RTC_NOINIT_ATTR
#define OUTPUT 1
#define LOW 0
#define HIGH 1
#define pdPASS 1
#define pdMS_TO_TICKS(ms) (ms)
typedef void* TaskHandle_t;
typedef void (*TaskFunction_t)(void*);
uint32_t millis();
void vTaskDelay(uint32_t ms);
void vTaskDelete(void*);
int xTaskCreatePinnedToCore(TaskFunction_t fn, const char* name, uint32_t stack, void* arg, int prio, TaskHandle_t* out, int core);
void pinMode(int, int);
void digitalWrite(int, int);
uint32_t ledcSetup(uint8_t, uint32_t hz, uint8_t bits);
uint32_t ledcChangeFrequency(uint8_t, uint32_t hz, uint8_t bits);
void ledcWrite(uint8_t, uint32_t duty);
void ledcAttachPin(uint8_t, uint8_t);
void ledcDetachPin(uint8_t);
struct SerialStub {
  void begin(int) {}
  void flush() {}
  template <class... A> void printf(const char*, A...) {}
  template <class... A> void println(A...) {}
};
extern SerialStub Serial;
