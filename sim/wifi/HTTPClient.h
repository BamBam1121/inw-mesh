// Asks through the access point joined: an answer, or none after the time it was given.
#pragma once
#include <WiFi.h>
#define HTTP_CODE_OK 200
#define HTTPC_ERROR_CONNECTION_REFUSED (-1)
#define HTTPC_ERROR_CONNECTION_LOST (-5)
#define HTTPC_ERROR_TOO_LESS_RAM (-8)
extern int g_httpCode;                    // what a site says when it is reached
extern bool g_httpCut;                    // it begins, and then nothing more comes
extern std::function<void()> g_whileAsking;
class HTTPClient {
public:
  void setConnectTimeout(int) {}
  void setTimeout(int) {}
  bool begin(WiFiClient& c, const char*) { _c = &c; return true; }
  void addHeader(const char*, const char*) {}
  int GET() {
    if (g_whileAsking) g_whileAsking();
    if (!WiFi.carries()) return HTTPC_ERROR_CONNECTION_REFUSED;
    _c->body = std::string("\x89PNG") + std::string(196, 'x'); if (g_httpCut) _c->body.resize(50);
    return g_httpCode;
  }
  int getSize() { return 200; }
  WiFiClient* getStreamPtr() { return _c; }
  void end() {}
private:
  WiFiClient* _c = nullptr;
};
