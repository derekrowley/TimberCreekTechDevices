// CoopNvs provides a wrapper around the ESP32 NVS (Non-Volatile Storage) API for easy storage and retrieval of various data types.

#pragma once
#include <nvs_flash.h>
#include <nvs.h>
#include <cstring>
#include <cstdint>

class CoopNvs {
 public:
  bool begin(const char* ns_name, bool read_only = false) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
      return false;
    } else if (err != ESP_OK) {
      return false;
    }
    return nvs_open(ns_name, read_only ? NVS_READONLY : NVS_READWRITE, &handle_) == ESP_OK;
  }

  bool getBool(const char* k, bool def = false) {
    uint8_t v = def ? 1 : 0;
    nvs_get_u8(handle_, k, &v);
    return v != 0;
  }
  bool putBool(const char* k, bool v) {
    return nvs_set_u8(handle_, k, v ? 1 : 0) == ESP_OK && nvs_commit(handle_) == ESP_OK;
  }

  uint8_t getUChar(const char* k, uint8_t def = 0) {
    uint8_t v = def;
    nvs_get_u8(handle_, k, &v);
    return v;
  }
  bool putUChar(const char* k, uint8_t v) {
    return nvs_set_u8(handle_, k, v) == ESP_OK && nvs_commit(handle_) == ESP_OK;
  }

  uint16_t getUShort(const char* k, uint16_t def = 0) {
    uint16_t v = def;
    nvs_get_u16(handle_, k, &v);
    return v;
  }
  bool putUShort(const char* k, uint16_t v) {
    return nvs_set_u16(handle_, k, v) == ESP_OK && nvs_commit(handle_) == ESP_OK;
  }

  uint32_t getUInt(const char* k, uint32_t def = 0) {
    uint32_t v = def;
    nvs_get_u32(handle_, k, &v);
    return v;
  }
  bool putUInt(const char* k, uint32_t v) {
    return nvs_set_u32(handle_, k, v) == ESP_OK && nvs_commit(handle_) == ESP_OK;
  }

  float getFloat(const char* k, float def = 0.0f) {
    uint32_t raw = 0;
    if (nvs_get_u32(handle_, k, &raw) != ESP_OK) return def;
    float f = def;
    std::memcpy(&f, &raw, sizeof(float));
    return f;
  }
  bool putFloat(const char* k, float v) {
    uint32_t raw = 0;
    std::memcpy(&raw, &v, sizeof(float));
    return nvs_set_u32(handle_, k, raw) == ESP_OK && nvs_commit(handle_) == ESP_OK;
  }

  size_t getBytesLength(const char* k) {
    size_t len = 0;
    return (nvs_get_blob(handle_, k, nullptr, &len) == ESP_OK) ? len : 0;
  }
  size_t getBytes(const char* k, void* buf, size_t max_len) {
    size_t len = max_len;
    return (nvs_get_blob(handle_, k, buf, &len) == ESP_OK) ? len : 0;
  }
  bool putBytes(const char* k, const void* buf, size_t len) {
    return nvs_set_blob(handle_, k, buf, len) == ESP_OK && nvs_commit(handle_) == ESP_OK;
  }

 private:
  nvs_handle_t handle_ = 0;
};
