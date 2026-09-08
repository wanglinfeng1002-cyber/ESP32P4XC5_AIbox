// -*- coding: utf-8 -*-
#pragma once

#include <cstdint>
#include <string>

#include "nvs.h"

namespace xiaozhi {

class Settings {
 public:
  Settings(const char *ns, bool read_write);
  ~Settings();

  Settings(const Settings &) = delete;
  Settings &operator=(const Settings &) = delete;

  bool IsOpen() const { return handle_ != 0; }
  std::string GetString(const char *key,
                        const std::string &default_value = "") const;
  int32_t GetInt(const char *key, int32_t default_value = 0) const;
  bool GetBool(const char *key, bool default_value = false) const;
  void SetString(const char *key, const std::string &value);
  void SetInt(const char *key, int32_t value);
  void SetBool(const char *key, bool value);
  void EraseKey(const char *key);

 private:
  const char *ns_;
  bool read_write_;
  bool dirty_ = false;
  nvs_handle_t handle_ = 0;
};

}  // namespace xiaozhi
