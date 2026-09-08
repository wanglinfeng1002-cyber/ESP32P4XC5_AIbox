// -*- coding: utf-8 -*-
#pragma once

#include <string>

#include "cJSON.h"
#include "esp_err.h"

namespace xiaozhi {

struct OtaCheckResult {
  bool mqtt_config = false;
  bool websocket_config = false;
  bool activation_code = false;
  bool activation_challenge = false;
  std::string code;
  std::string message;
  std::string challenge;
  int activation_timeout_ms = 30000;
};

class OtaClient {
 public:
  esp_err_t CheckVersion(OtaCheckResult *out);
  esp_err_t Activate(const OtaCheckResult &result);
  std::string CheckUrl();

 private:
  esp_err_t Request(const char *method, const std::string &url,
                    const std::string &body, std::string *response,
                    int *status_code);
  void SaveConfigObject(const char *ns, const cJSON *object);
};

}  // namespace xiaozhi
