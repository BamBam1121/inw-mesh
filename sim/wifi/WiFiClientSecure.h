#pragma once
#include <WiFi.h>
struct FakeSsl { int socket; };
class WiFiClientSecure : public WiFiClient { public: FakeSsl _s; FakeSsl* sslclient = &_s; void setInsecure() {} void stop() override {} };
