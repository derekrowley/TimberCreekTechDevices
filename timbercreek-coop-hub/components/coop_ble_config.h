// CoopBleConfig handles BLE commands for the TimberCreek Coop Hub, including WiFi provisioning and scanning.

#pragma once
#include "esphome.h"
#include "esphome/components/wifi/wifi_component.h"
#include "solar_photoperiod.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

class CoopBleConfig {
 public:
  enum Command : uint8_t {
    STATUS = 0x01,
    START_SCAN = 0x02,
    READ_SCAN = 0x03,
    SET_WIFI = 0x04,
    PROVISION = 0x05
  };

  static CoopBleConfig& instance() {
    static CoopBleConfig inst;
    return inst;
  }

  void begin() {
    authorized_until_ms_ = 0;
    response_ = {0x01, 0x00, 0x00, 0x00, 0x00};
  }

  void authorize(uint32_t seconds) {
    authorized_until_ms_ = millis() + seconds * 1000UL;
  }

  bool is_authorized() const {
    return millis() < authorized_until_ms_;
  }

  const std::vector<uint8_t>& response() const {
    return response_;
  }

  void handle_command(const std::vector<uint8_t>& data,
                      esphome::wifi::WiFiComponent* wifi) {
    if (data.empty()) {
      response_ = {0xFF, 0x00};
      return;
    }
    if (data[0] != STATUS && !is_authorized()) {
      response_ = {0xFF, 0x01};
      return;
    }

    switch (data[0]) {
      case STATUS:
        set_status_response(wifi);
        break;
      case START_SCAN:
        start_scan(wifi);
        break;
      case READ_SCAN:
        set_scan_response(wifi);
        break;
      case SET_WIFI:
        set_wifi(data, wifi);
        break;
      case PROVISION:
        provision(data);
        break;
      default:
        response_ = {0xFF, 0x02};
        break;
    }
  }

  void tick_1s(esphome::wifi::WiFiComponent* wifi) {
    if (pending_wifi_ && wifi != nullptr) {
      if (wifi->is_connected()) {
        const auto ap = wifi->get_ap();
        if (std::string(ap.get_ssid()) == pending_ssid_) {
          wifi->save_wifi_sta(pending_ssid_, pending_password_);
          pending_wifi_ = false;
          pending_ssid_.clear();
          pending_password_.clear();
        }
      } else if ((millis() - pending_wifi_started_ms_) > 30000UL) {
        pending_wifi_ = false;
        pending_ssid_.clear();
        pending_password_.clear();
      }
    }

    if (!scan_pending_ || wifi == nullptr) return;
    if ((millis() - scan_started_ms_) < 3000UL) return;
    scan_ready_ = true;
    scan_pending_ = false;
    scan_results_.clear();
    for (const auto& result : wifi->get_scan_result()) {
      scan_results_.push_back(result);
    }
  }

 private:
  uint32_t authorized_until_ms_ = 0;
  uint32_t scan_started_ms_ = 0;
  bool scan_pending_ = false;
  bool scan_ready_ = false;
  bool pending_wifi_ = false;
  uint32_t pending_wifi_started_ms_ = 0;
  std::string pending_ssid_;
  std::string pending_password_;
  std::vector<uint8_t> response_;
  std::vector<esphome::wifi::WiFiScanResult> scan_results_;

  void set_status_response(esphome::wifi::WiFiComponent* wifi) {
    const auto& key = id(coop_api_key);
    response_.clear();
    response_.push_back(STATUS);
    response_.push_back(is_authorized() ? 1 : 0);
    response_.push_back(CoopSolar::instance().is_configured() ? 1 : 0);
    response_.push_back(wifi != nullptr && wifi->is_connected() ? 1 : 0);
    response_.push_back(static_cast<uint8_t>(std::min<size_t>(key.size(), 255)));
    response_.insert(response_.end(), key.begin(), key.begin() + response_[4]);
  }

  void start_scan(esphome::wifi::WiFiComponent* wifi) {
    if (wifi == nullptr) {
      response_ = {START_SCAN, 0x00};
      return;
    }
    scan_ready_ = false;
    scan_pending_ = true;
    scan_started_ms_ = millis();
    wifi->start_scanning();
    response_ = {START_SCAN, 0x01};
  }

  void set_scan_response(esphome::wifi::WiFiComponent* wifi) {
    response_ = {READ_SCAN, 0x00, 0x00};
    if (!scan_ready_) return;

    const auto& results = scan_results_.empty() && wifi != nullptr
        ? wifi->get_scan_result()
        : scan_results_;
    response_[1] = 1;
    uint8_t count = 0;
    for (const auto& result : results) {
      const auto ssid = result.get_ssid();
      if (ssid.empty() || ssid.size() > 32 || count >= 8) continue;
      response_.push_back(static_cast<uint8_t>(ssid.size()));
      response_.insert(response_.end(), ssid.begin(), ssid.end());
      response_.push_back(static_cast<uint8_t>(result.get_rssi()));
      response_.push_back(result.get_with_auth() ? 1 : 0);
      count++;
    }
    response_[2] = count;
  }

  void set_wifi(const std::vector<uint8_t>& data,
                esphome::wifi::WiFiComponent* wifi) {
    if (wifi == nullptr || data.size() < 3) {
      response_ = {SET_WIFI, 0x00};
      return;
    }
    const uint8_t ssid_len = data[1];
    if (ssid_len == 0 || 2U + ssid_len >= data.size()) {
      response_ = {SET_WIFI, 0x00};
      return;
    }
    const uint8_t pass_len = data[2 + ssid_len];
    const size_t expected = 3U + ssid_len + pass_len;
    if (expected != data.size() || pass_len > 63) {
      response_ = {SET_WIFI, 0x00};
      return;
    }

    std::string ssid(reinterpret_cast<const char*>(data.data() + 2), ssid_len);
    std::string password(reinterpret_cast<const char*>(data.data() + 3 + ssid_len),
                          pass_len);
    esphome::wifi::WiFiAP ap{};
    ap.set_ssid(ssid);
    ap.set_password(password);
    pending_ssid_ = ssid;
    pending_password_ = password;
    pending_wifi_started_ms_ = millis();
    pending_wifi_ = true;
    wifi->start_connecting(ap);
    response_ = {SET_WIFI, 0x01};
  }

  void provision(const std::vector<uint8_t>& data) {
    if (data.size() != 18) {
      response_ = {PROVISION, 0x00};
      return;
    }
    float lat = 0.0f, lon = 0.0f, current_hours = 0.0f;
    uint32_t epoch = 0;
    std::memcpy(&lat, data.data() + 1, sizeof(float));
    std::memcpy(&lon, data.data() + 5, sizeof(float));
    std::memcpy(&epoch, data.data() + 9, sizeof(uint32_t));
    const bool already_lit = data[13] != 0;
    std::memcpy(&current_hours, data.data() + 14, sizeof(float));
    const bool ok = CoopSolar::instance().provision(
        lat, lon, epoch, already_lit, already_lit ? current_hours : 0.0f);
    response_ = {PROVISION, ok ? static_cast<uint8_t>(1) : static_cast<uint8_t>(0)};
  }
};
