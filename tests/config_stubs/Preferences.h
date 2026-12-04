#pragma once

#include "Arduino.h"
#include <cstring>
#include <map>

// Model the blob operations used by config_store.cpp, not ESP32 flash behavior.
class Preferences {
 public:
  bool isKey(const char* key) const { return values_.count(key) != 0; }
  size_t getBytesLength(const char* key) const {
    const auto found = values_.find(key);
    return found == values_.end() ? 0 : found->second.size();
  }
  size_t getBytes(const char* key, void* destination, size_t capacity) const {
    const auto found = values_.find(key);
    if (found == values_.end() || found->second.size() > capacity) return 0;
    std::memcpy(destination, found->second.data(), found->second.size());
    return found->second.size();
  }
  size_t putBytes(const char* key, const void* data, size_t size) {
    values_[key] = std::string(static_cast<const char*>(data), size);
    return size;
  }

 private:
  std::map<std::string, std::string> values_;
};
