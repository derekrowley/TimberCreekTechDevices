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
      nvs_flash_erase();
      nvs_flash_init();
    }
    return nvs_open(ns_name, read_only ? NVS_READONLY : NVS_READWRITE, &handle_) == ESP_OK;
  }

  bool getBool(const char* k, bool def = false) {
    uint8_t v = def ? 1 : 0;
    nvs_get_u8(handle_, k, &v);
    return v != 0;
  }
  void putBool(const char* k, bool v) { nvs_set_u8(handle_, k, v ? 1 : 0); nvs_commit(handle_); }

  uint8_t getUChar(const char* k, uint8_t def = 0) {
    uint8_t v = def;
    nvs_get_u8(handle_, k, &v);
    return v;
  }
  void putUChar(const char* k, uint8_t v) { nvs_set_u8(handle_, k, v); nvs_commit(handle_); }

  uint16_t getUShort(const char* k, uint16_t def = 0) {
    uint16_t v = def;
    nvs_get_u16(handle_, k, &v);
    return v;
  }
  void putUShort(const char* k, uint16_t v) { nvs_set_u16(handle_, k, v); nvs_commit(handle_); }

  uint32_t getUInt(const char* k, uint32_t def = 0) {
    uint32_t v = def;
    nvs_get_u32(handle_, k, &v);
    return v;
  }
  void putUInt(const char* k, uint32_t v) { nvs_set_u32(handle_, k, v); nvs_commit(handle_); }

  float getFloat(const char* k, float def = 0.0f) {
    uint32_t raw = 0;
    if (nvs_get_u32(handle_, k, &raw) != ESP_OK) return def;
    float f = def;
    std::memcpy(&f, &raw, sizeof(float));
    return f;
  }
  void putFloat(const char* k, float v) {
    uint32_t raw = 0;
    std::memcpy(&raw, &v, sizeof(float));
    nvs_set_u32(handle_, k, raw);
    nvs_commit(handle_);
  }

  size_t getBytesLength(const char* k) {
    size_t len = 0;
    return (nvs_get_blob(handle_, k, nullptr, &len) == ESP_OK) ? len : 0;
  }
  size_t getBytes(const char* k, void* buf, size_t max_len) {
    size_t len = max_len;
    return (nvs_get_blob(handle_, k, buf, &len) == ESP_OK) ? len : 0;
  }
  void putBytes(const char* k, const void* buf, size_t len) {
    nvs_set_blob(handle_, k, buf, len);
    nvs_commit(handle_);
  }

 private:
  nvs_handle_t handle_ = 0;
};
