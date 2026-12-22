// The chip's two "ipc" tasks get 1024 bytes of stack from the prebuilt SDK (ESP-IDF's own
// default for this chip is 1280). Field reports show ipc1 stopped by the end-of-stack
// watchpoint a second or two after boot (cause 65 = 64 + debug exception, in
// vTaskSwitchContext): an interrupt landing while it runs does not fit. The size is baked
// into the SDK, so the linker sends every xTaskCreatePinnedToCore through here
// (-Wl,--wrap in platformio.ini) and those two get room.
#include <string.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

BaseType_t __real_xTaskCreatePinnedToCore(TaskFunction_t fn, const char* const name, const uint32_t stack, void* const arg,
                                          UBaseType_t prio, TaskHandle_t* const out, const BaseType_t core);
BaseType_t __wrap_xTaskCreatePinnedToCore(TaskFunction_t fn, const char* const name, const uint32_t stack, void* const arg,
                                          UBaseType_t prio, TaskHandle_t* const out, const BaseType_t core) {
  const uint32_t size = name && !strncmp(name, "ipc", 3) && stack < 2048 ? 2048 : stack;
  return __real_xTaskCreatePinnedToCore(fn, name, size, arg, prio, out, core);
}
