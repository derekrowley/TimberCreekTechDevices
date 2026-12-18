//
// CoopRestApi provides REST API endpoints for the TimberCreek Coop Hub, including status reporting and provisioning.
//
#pragma once
#include "esphome.h"
#include "esphome/components/web_server_base/web_server_base.h"
#include "solar_photoperiod.h"
#include "espnow_hub.h"
#include <esp_event.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <cinttypes>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <algorithm>
#include <utility>
#include <vector>

bool coop_start_wifi_scan();
std::string coop_wifi_networks_json();

class CoopRestHandler : public AsyncWebHandler {
 public:
  bool canHandle(AsyncWebServerRequest* request) const override {
    char url_buf[AsyncWebServerRequest::URL_BUF_SIZE];
    auto url = request->url_to(url_buf);
    return url.starts_with("/api/") || request->method() == HTTP_OPTIONS;
  }

  void handleRequest(AsyncWebServerRequest* request) override {
    if (request->method() == HTTP_OPTIONS) {
      auto* resp = request->beginResponse(204, "text/plain");
      add_cors(resp);
      request->send(resp);
      return;
    }

    char url_buf[AsyncWebServerRequest::URL_BUF_SIZE];
    auto url = request->url_to(url_buf);

    if (url == "/api/status" || url == "/api/v1/status") {
      auto& solar = CoopSolar::instance();
      auto& hub = CoopEspNowHub::instance();
      char fixed[13][16];
      if (!format_fixed(fixed[0], sizeof(fixed[0]), solar.get_target_hours(), 2) ||
          !format_fixed(fixed[1], sizeof(fixed[1]), solar.get_fall_start_hours(), 2) ||
          !format_fixed(fixed[2], sizeof(fixed[2]), solar.get_spring_stop_hours(), 2) ||
          !format_fixed(fixed[3], sizeof(fixed[3]), solar.get_natural_daylight_hours(), 2) ||
          !format_fixed(fixed[4], sizeof(fixed[4]), solar.get_sunrise_utc_hours(), 2) ||
          !format_fixed(fixed[5], sizeof(fixed[5]), solar.get_sunset_utc_hours(), 2) ||
          !format_fixed(fixed[6], sizeof(fixed[6]), solar.get_supplemental_hours(), 2) ||
          !format_fixed(fixed[7], sizeof(fixed[7]), solar.get_scheduled_on_utc_hours(), 2) ||
          !format_fixed(fixed[8], sizeof(fixed[8]), solar.get_scheduled_off_utc_hours(), 2) ||
          !format_fixed(fixed[9], sizeof(fixed[9]), solar.get_latest_lux(), 2) ||
          !format_fixed(fixed[10], sizeof(fixed[10]), solar.get_brightness_percent(), 1) ||
          !format_fixed(fixed[11], sizeof(fixed[11]), solar.get_latitude(), 6) ||
          !format_fixed(fixed[12], sizeof(fixed[12]), solar.get_longitude(), 6)) {
        ESP_LOGE("coop_rest", "Unable to format status response values");
        send_json(request, 500, "{\"error\":\"invalid_status_value\"}");
        return;
      }
      char buf[1024];
      snprintf(buf, sizeof(buf),
               "{\"api_version\":1,\"state\":\"%s\",\"fault\":\"%s\",\"sync_needed\":%s,"
               "\"last_sync\":%" PRIu32 ",\"paired_nodes\":%u,\"pairing_open\":%s,"
               "\"configured\":%s,\"latitude\":%s,\"longitude\":%s,"
               "\"manual_off\":%s,\"molt_paused\":%s,"
               "\"manual_override\":%s,\"manual_override_remaining_sec\":%" PRIu32 ","
               "\"active_preset\":\"%s\",\"target_photoperiod_hrs\":%s,"
               "\"fall_start_daylight_hrs\":%s,\"spring_stop_daylight_hrs\":%s,"
               "\"daily_increment_min\":%u,\"dawn_fade_min\":%u,"
               "\"sunrise_overlap_min\":%u,\"custom_start_date\":\"%s\","
               "\"natural_daylight_hrs\":%s,\"sunrise_utc_hr\":%s,"
               "\"sunset_utc_hr\":%s,\"supplemental_hrs\":%s,"
               "\"scheduled_on_utc_hr\":%s,\"scheduled_off_utc_hr\":%s,"
               "\"scheduled_active\":%s,\"lux_sensor_present\":%s,"
               "\"latest_lux\":%s,\"brightness_percent\":%s}",
               solar.get_state_string().c_str(),
               solar.get_fault_string().c_str(),
               solar.is_time_sync_needed() ? "true" : "false",
               solar.get_last_sync_epoch(),
               static_cast<unsigned>(hub.paired_peer_count()),
               hub.is_pairing_open() ? "true" : "false",
               solar.is_configured() ? "true" : "false",
               fixed[11],
               fixed[12],
               solar.is_manual_off() ? "true" : "false",
               solar.is_molt_paused() ? "true" : "false",
               solar.is_manual_override_active() ? "true" : "false",
               solar.get_manual_override_remaining_seconds(),
               solar.get_active_preset_name().c_str(),
               fixed[0],
               fixed[1],
               fixed[2],
               static_cast<unsigned>(solar.get_daily_increment_minutes()),
               static_cast<unsigned>(solar.get_dawn_fade_minutes()),
               static_cast<unsigned>(solar.get_sunrise_overlap_minutes()),
               solar.get_custom_start_date().c_str(),
               fixed[3],
               fixed[4],
               fixed[5],
               fixed[6],
               fixed[7],
               fixed[8],
               solar.is_scheduled_active() ? "true" : "false",
               solar.is_lux_sensor_present() ? "true" : "false",
               fixed[9],
               fixed[10]);
      send_json(request, 200, buf);
      return;
    }

    if ((url == "/api/provision" || url == "/api/v1/provision") &&
        request->hasParam("lat") && request->hasParam("lon") && request->hasParam("utc")) {
      if (!is_authorized(request)) {
        send_json(request, 401, "{\"error\":\"unauthorized\"}");
        return;
      }
      float lat = 0.0f, lon = 0.0f;
      uint32_t utc = 0;
      if (!parse_float(request->getParam("lat")->value(), lat) ||
          !parse_float(request->getParam("lon")->value(), lon) ||
          !parse_epoch(request->getParam("utc")->value(), utc)) {
        send_json(request, 400, "{\"error\":\"invalid_input\"}");
        return;
      }
      bool lit = request->hasParam("lit") && (request->getParam("lit")->value() == "1");
      float current_photoperiod = 0.0f;
      if (lit && (!request->hasParam("current_hours") ||
                  !parse_float(request->getParam("current_hours")->value(), current_photoperiod))) {
        send_json(request, 400, "{\"error\":\"invalid_current_photoperiod\"}");
        return;
      }
      if (!CoopSolar::instance().provision(lat, lon, utc, lit, current_photoperiod)) {
        send_json(request, 400, "{\"error\":\"invalid_provision\"}");
        return;
      }
      send_json(request, 200, "{\"ok\":true}");
      return;
    }

    if ((url == "/api/sync" || url == "/api/v1/sync") && request->hasParam("utc")) {
      if (!is_authorized(request)) {
        send_json(request, 401, "{\"error\":\"unauthorized\"}");
        return;
      }
      uint32_t utc = 0;
      if (!parse_epoch(request->getParam("utc")->value(), utc) ||
          !CoopSolar::instance().sync_utc_clock(utc, "REST_AUTO_SYNC")) {
        send_json(request, 400, "{\"error\":\"invalid_epoch\"}");
        return;
      }
      send_json(request, 200, "{\"ok\":true}");
      return;
    }

    if (url == "/api/manual-light" || url == "/api/v1/manual-light") {
      if (!is_authorized(request)) {
        send_json(request, 401, "{\"error\":\"unauthorized\"}");
        return;
      }
      if (request->hasParam("resume")) {
        CoopSolar::instance().resume_schedule();
        send_json(request, 200, "{\"ok\":true}");
        return;
      }
      if (!request->hasParam("on")) {
        send_json(request, 400, "{\"error\":\"invalid_input\"}");
        return;
      }
      const auto& on_value = request->getParam("on")->value();
      if (on_value == "0") {
        CoopSolar::instance().set_manual_off(true);
        send_json(request, 200, "{\"ok\":true}");
        return;
      }
      if (on_value != "1" || !request->hasParam("duration_sec") ||
          !request->hasParam("r") || !request->hasParam("g") ||
          !request->hasParam("b") || !request->hasParam("cw") ||
          !request->hasParam("ww")) {
        send_json(request, 400, "{\"error\":\"invalid_input\"}");
        return;
      }
      uint32_t duration_sec = 0;
      float r = 0.0f, g = 0.0f, b = 0.0f, cw = 0.0f, ww = 0.0f;
      if (!parse_uint32(request->getParam("duration_sec")->value(), duration_sec) ||
          !parse_float(request->getParam("r")->value(), r) ||
          !parse_float(request->getParam("g")->value(), g) ||
          !parse_float(request->getParam("b")->value(), b) ||
          !parse_float(request->getParam("cw")->value(), cw) ||
          !parse_float(request->getParam("ww")->value(), ww) ||
          !CoopSolar::instance().activate_manual_override(r, g, b, cw, ww, duration_sec)) {
        send_json(request, 400, "{\"error\":\"invalid_manual_light\"}");
        return;
      }
      send_json(request, 200, "{\"ok\":true}");
      return;
    }

    if ((url == "/api/preset" || url == "/api/v1/preset") && request->hasParam("name")) {
      if (!is_authorized(request)) {
        send_json(request, 401, "{\"error\":\"unauthorized\"}");
        return;
      }
      uint32_t duration_sec = 0;
      if (request->hasParam("duration_sec") &&
          (!parse_uint32(request->getParam("duration_sec")->value(), duration_sec) ||
           duration_sec < 60 || duration_sec > 28800)) {
        send_json(request, 400, "{\"error\":\"invalid_duration\"}");
        return;
      }
      if (request->getParam("name")->value() != "AUTO_SCHEDULE" &&
          !request->hasParam("duration_sec")) {
        send_json(request, 400, "{\"error\":\"invalid_duration\"}");
        return;
      }
      if (!CoopSolar::instance().set_preset_by_name(
              request->getParam("name")->value(), duration_sec)) {
        send_json(request, 400, "{\"error\":\"invalid_preset\"}");
        return;
      }
      send_json(request, 200, "{\"ok\":true}");
      return;
    }

    if (url == "/api/pair" || url == "/api/v1/pair") {
      if (!is_authorized(request)) {
        send_json(request, 401, "{\"error\":\"unauthorized\"}");
        return;
      }
      CoopEspNowHub::instance().open_pairing_window(600);
      send_json(request, 200, "{\"ok\":true,\"pairing_window_sec\":600}");
      return;
    }

    if (url == "/api/v1/config") {
      if (!is_authorized(request)) {
        send_json(request, 401, "{\"error\":\"unauthorized\"}");
        return;
      }
      if (!apply_config(request)) {
        send_json(request, 400, "{\"error\":\"invalid_config\"}");
        return;
      }
      send_json(request, 200, "{\"ok\":true}");
      return;
    }

    if (url == "/api/v1/wifi/scan" && request->method() == HTTP_POST) {
      if (!is_authorized(request)) {
        send_json(request, 401, "{\"error\":\"unauthorized\"}");
        return;
      }
      if (!coop_start_wifi_scan()) {
        send_json(request, 409, "{\"error\":\"wifi_scan_unavailable\"}");
        return;
      }
      send_json(request, 202, "{\"ok\":true,\"scanning\":true}");
      return;
    }

    if (url == "/api/v1/wifi/networks" && request->method() == HTTP_GET) {
      if (!is_authorized(request)) {
        send_json(request, 401, "{\"error\":\"unauthorized\"}");
        return;
      }
      const auto json = coop_wifi_networks_json();
      send_json(request, 200, json.c_str());
      return;
    }

    send_json(request, 400, "{\"error\":\"invalid_request\"}");
  }

 private:
  static bool format_fixed(char* output, size_t output_size, float value, uint8_t decimals) {
    if (!std::isfinite(value) || decimals == 0 || decimals > 6) return false;

    uint32_t scale = 1U;
    for (uint8_t i = 0; i < decimals; i++) scale *= 10U;
    const double rounded = std::floor(std::fabs(static_cast<double>(value)) * scale + 0.5);
    if (rounded > std::numeric_limits<uint32_t>::max()) return false;

    const uint32_t scaled = static_cast<uint32_t>(rounded);
    const uint32_t whole = scaled / scale;
    const uint32_t fraction = scaled % scale;
    char reversed[10];
    size_t whole_length = 0;
    uint32_t remaining = whole;
    do {
      reversed[whole_length++] = static_cast<char>('0' + remaining % 10U);
      remaining /= 10U;
    } while (remaining > 0);

    const bool negative = std::signbit(value) && scaled != 0;
    const size_t required = static_cast<size_t>(negative) + whole_length + 1 + decimals + 1;
    if (required > output_size) return false;
    size_t position = 0;
    if (negative) output[position++] = '-';
    while (whole_length > 0) output[position++] = reversed[--whole_length];
    output[position++] = '.';

    uint32_t divisor = scale / 10U;
    for (uint8_t i = 0; i < decimals; i++) {
      output[position++] = static_cast<char>('0' + (fraction / divisor) % 10U);
      divisor /= 10U;
    }
    output[position] = '\0';
    return true;
  }

  static bool is_authorized(AsyncWebServerRequest* request) {
    const std::string& key = id(coop_api_key);
    if (key.empty()) return false;
    if (request->hasHeader("X-Coop-Api-Key")) {
      const auto header = request->get_header("X-Coop-Api-Key");
      if (header.has_value() && *header == key) return true;
    }
    if (request->hasParam("api_key")) {
      return request->getParam("api_key")->value() == key;
    }
    return false;
  }

  static bool parse_float(const std::string& input, float& value) {
    errno = 0;
    char* end = nullptr;
    value = std::strtof(input.c_str(), &end);
    return errno == 0 && end != input.c_str() && *end == '\0' && std::isfinite(value);
  }

  static bool parse_epoch(const std::string& input, uint32_t& value) {
    if (input.empty() || input.front() == '-') return false;
    errno = 0;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(input.c_str(), &end, 10);
    if (errno != 0 || end == input.c_str() || *end != '\0' ||
        parsed > std::numeric_limits<uint32_t>::max()) {
      return false;
    }
    value = static_cast<uint32_t>(parsed);
    return true;
  }

  static bool apply_config(AsyncWebServerRequest* request) {
      auto& solar = CoopSolar::instance();
      float target = solar.get_target_hours();
      float fall = solar.get_fall_start_hours();
      float spring = solar.get_spring_stop_hours();
      uint16_t increment = solar.get_daily_increment_minutes();
      uint16_t dawn_fade = solar.get_dawn_fade_minutes();
      uint16_t overlap = solar.get_sunrise_overlap_minutes();
      bool molt_pause = solar.is_molt_paused();
      bool manual_off = solar.is_manual_off();

      if (request->hasParam("target_photoperiod_hrs") &&
          !parse_float(request->getParam("target_photoperiod_hrs")->value(), target)) return false;
      if (request->hasParam("fall_start_daylight_hrs") &&
          !parse_float(request->getParam("fall_start_daylight_hrs")->value(), fall)) return false;
      if (request->hasParam("spring_stop_daylight_hrs") &&
          !parse_float(request->getParam("spring_stop_daylight_hrs")->value(), spring)) return false;
      if (request->hasParam("daily_increment_min") &&
          !parse_uint16(request->getParam("daily_increment_min")->value(), increment)) return false;
      if (request->hasParam("dawn_fade_min") &&
          !parse_uint16(request->getParam("dawn_fade_min")->value(), dawn_fade)) return false;
      if (request->hasParam("sunrise_overlap_min") &&
          !parse_uint16(request->getParam("sunrise_overlap_min")->value(), overlap)) return false;
      if (request->hasParam("molt_pause")) {
        const auto& value = request->getParam("molt_pause")->value();
        if (value != "0" && value != "1") return false;
        molt_pause = value == "1";
      }
      if (request->hasParam("manual_off")) {
        const auto& value = request->getParam("manual_off")->value();
        if (value != "0" && value != "1") return false;
        manual_off = value == "1";
      }
      if (request->hasParam("custom_start_date") &&
          !solar.is_valid_custom_start_date(request->getParam("custom_start_date")->value())) {
        return false;
      }
      if (target < 12.0f || target > 14.0f ||
          fall < 9.0f || fall > 13.0f ||
          spring < 11.0f || spring > 14.0f ||
          increment < 5 || increment > 30 ||
          dawn_fade > 30 || overlap > 30) {
        return false;
      }

      if (!solar.set_target_hours(target) ||
          !solar.set_fall_start_hours(fall) ||
          !solar.set_spring_stop_hours(spring) ||
          !solar.set_daily_increment(increment) ||
          !solar.set_dawn_fade_minutes(dawn_fade) ||
          !solar.set_sunrise_overlap_minutes(overlap) ||
          !solar.set_molt_pause(molt_pause)) {
        return false;
      }
      solar.set_manual_off(manual_off);

      if (request->hasParam("custom_start_date") &&
          !solar.set_custom_start_date(request->getParam("custom_start_date")->value())) {
        return false;
      }
      return true;
  }

  static bool parse_uint16(const std::string& input, uint16_t& value) {
      if (input.empty() || input.front() == '-') return false;
      errno = 0;
      char* end = nullptr;
      const unsigned long long parsed = std::strtoull(input.c_str(), &end, 10);
      if (errno != 0 || end == input.c_str() || *end != '\0' ||
          parsed > std::numeric_limits<uint16_t>::max()) {
        return false;
      }
      value = static_cast<uint16_t>(parsed);
      return true;
  }

  static bool parse_uint32(const std::string& input, uint32_t& value) {
      if (input.empty() || input.front() == '-') return false;
      errno = 0;
      char* end = nullptr;
      const unsigned long long parsed = std::strtoull(input.c_str(), &end, 10);
      if (errno != 0 || end == input.c_str() || *end != '\0' ||
          parsed > std::numeric_limits<uint32_t>::max()) {
        return false;
      }
      value = static_cast<uint32_t>(parsed);
      return true;
  }

  static void add_cors(AsyncWebServerResponse* resp) {
    resp->addHeader("Access-Control-Allow-Origin", "*");
    resp->addHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
    resp->addHeader("Access-Control-Allow-Headers", "Content-Type, X-Coop-Api-Key");
    resp->addHeader("Access-Control-Allow-Private-Network", "true");
    resp->addHeader("Access-Control-Max-Age", "600");
  }

  static void send_json(AsyncWebServerRequest* request, int code, const char* json) {
    auto* resp = request->beginResponse(code, "application/json", json);
    add_cors(resp);
    request->send(resp);
  }
};

class CoopRestApi {
 public:
  struct WifiNetwork {
    std::string ssid;
    int8_t rssi;
    uint8_t auth_mode;
  };

  static CoopRestApi& instance() {
    static CoopRestApi inst;
    return inst;
  }

  void begin() {
    ESP_LOGI("coop_rest", "We made it to CoopRestApi::begin!");
    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_SCAN_DONE,
                               &CoopRestApi::on_wifi_scan_done, nullptr);
    if (esphome::web_server_base::global_web_server_base != nullptr) {
      esphome::web_server_base::global_web_server_base->add_handler(new CoopRestHandler());
    } else {
      ESP_LOGE("coop_rest", "Web server base is unavailable");
    }
  }

  bool start_wifi_scan() {
    portENTER_CRITICAL(&scan_mux_);
    const bool already_running = scan_running_;
    if (!already_running) {
      scan_running_ = true;
      scan_error_ = false;
      networks_.clear();
      scan_started_ms_ = millis();
    }
    portEXIT_CRITICAL(&scan_mux_);
    if (already_running) return true;

    wifi_scan_config_t config{};
    config.show_hidden = false;
    config.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    config.scan_time.active.min = 100;
    config.scan_time.active.max = 300;
    if (esp_wifi_scan_start(&config, false) != ESP_OK) {
      portENTER_CRITICAL(&scan_mux_);
      scan_running_ = false;
      scan_error_ = true;
      portEXIT_CRITICAL(&scan_mux_);
      return false;
    }
    return true;
  }

  std::string wifi_networks_json() {
    portENTER_CRITICAL(&scan_mux_);
    if (scan_running_ && (millis() - scan_started_ms_) > 15000UL) {
      scan_running_ = false;
      scan_error_ = true;
    }
    const bool scanning = scan_running_;
    const bool error = scan_error_;
    const std::vector<WifiNetwork> snapshot = networks_;
    portEXIT_CRITICAL(&scan_mux_);

    std::string json = "{\"scanning\":";
    json += scanning ? "true" : "false";
    json += ",\"error\":";
    json += error ? "true" : "false";
    json += ",\"networks\":[";
    for (size_t i = 0; i < snapshot.size(); i++) {
      if (i > 0) json += ',';
      json += "{\"ssid\":\"";
      json += json_escape(snapshot[i].ssid);
      json += "\",\"rssi\":";
      json += std::to_string(snapshot[i].rssi);
      json += ",\"auth_mode\":";
      json += std::to_string(snapshot[i].auth_mode);
      json += '}';
    }
    json += "]}";
    return json;
  }

 private:
  bool scan_running_ = false;
  bool scan_error_ = false;
  uint32_t scan_started_ms_ = 0;
  std::vector<WifiNetwork> networks_;
  portMUX_TYPE scan_mux_ = portMUX_INITIALIZER_UNLOCKED;

  static void on_wifi_scan_done(void* arg, esp_event_base_t event_base,
                                int32_t event_id, void* event_data) {
    (void)arg;
    (void)event_base;
    (void)event_id;
    (void)event_data;
    instance().finish_wifi_scan();
  }

  void finish_wifi_scan() {
    portENTER_CRITICAL(&scan_mux_);
    if (!scan_running_) {
      portEXIT_CRITICAL(&scan_mux_);
      return;
    }
    portEXIT_CRITICAL(&scan_mux_);

    uint16_t count = 0;
    if (esp_wifi_scan_get_ap_num(&count) != ESP_OK) {
      portENTER_CRITICAL(&scan_mux_);
      scan_error_ = true;
      scan_running_ = false;
      portEXIT_CRITICAL(&scan_mux_);
      return;
    }
    uint16_t record_count = std::min<uint16_t>(count, 20);
    std::vector<wifi_ap_record_t> records(record_count);
    if (record_count > 0 &&
        esp_wifi_scan_get_ap_records(&record_count, records.data()) != ESP_OK) {
      portENTER_CRITICAL(&scan_mux_);
      scan_error_ = true;
      scan_running_ = false;
      portEXIT_CRITICAL(&scan_mux_);
      return;
    }

    std::vector<WifiNetwork> discovered;
    for (const auto& record : records) {
      const uint8_t length = std::min<uint8_t>(record.ssid[0] == '\0'
          ? 0
          : static_cast<uint8_t>(strnlen(reinterpret_cast<const char*>(record.ssid), 32)),
          32);
      if (length == 0) continue;
      const std::string ssid(reinterpret_cast<const char*>(record.ssid), length);
      const auto duplicate = std::find_if(discovered.begin(), discovered.end(),
          [&](const WifiNetwork& network) { return network.ssid == ssid; });
      if (duplicate != networks_.end()) {
        if (record.rssi > duplicate->rssi) {
          duplicate->rssi = record.rssi;
          duplicate->auth_mode = record.authmode;
        }
        continue;
      }
      discovered.push_back({ssid, record.rssi, record.authmode});
    }
    std::sort(discovered.begin(), discovered.end(),
              [](const WifiNetwork& left, const WifiNetwork& right) {
                return left.rssi > right.rssi;
              });
    portENTER_CRITICAL(&scan_mux_);
    networks_ = std::move(discovered);
    scan_running_ = false;
    portEXIT_CRITICAL(&scan_mux_);
  }

  static std::string json_escape(const std::string& value) {
    std::string escaped;
    escaped.reserve(value.size());
    for (const unsigned char ch : value) {
      switch (ch) {
        case '"': escaped += "\\\""; break;
        case '\\': escaped += "\\\\"; break;
        case '\b': escaped += "\\b"; break;
        case '\f': escaped += "\\f"; break;
        case '\n': escaped += "\\n"; break;
        case '\r': escaped += "\\r"; break;
        case '\t': escaped += "\\t"; break;
        default:
          if (ch < 0x20) {
            char hex[7];
            snprintf(hex, sizeof(hex), "\\u%04x", ch);
            escaped += hex;
          } else {
            escaped += static_cast<char>(ch);
          }
      }
    }
    return escaped;
  }
};

bool coop_start_wifi_scan() {
  return CoopRestApi::instance().start_wifi_scan();
}

std::string coop_wifi_networks_json() {
  return CoopRestApi::instance().wifi_networks_json();
}
