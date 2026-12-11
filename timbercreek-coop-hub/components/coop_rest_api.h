#pragma once
#include "esphome.h"
#include "esphome/components/web_server_base/web_server_base.h"
#include "solar_photoperiod.h"
#include "espnow_hub.h"
#include <cinttypes>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>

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

    if (url == "/api/status") {
      auto& solar = CoopSolar::instance();
      auto& hub = CoopEspNowHub::instance();
      char buf[256];
      snprintf(buf, sizeof(buf),
               "{\"state\":\"%s\",\"fault\":\"%s\",\"sync_needed\":%s,\"last_sync\":%" PRIu32
               ",\"paired_nodes\":%u,\"pairing_open\":%s}",
               solar.get_state_string().c_str(),
               solar.get_fault_string().c_str(),
               solar.is_time_sync_needed() ? "true" : "false",
               solar.get_last_sync_epoch(),
               hub.paired_peer_count(),
               hub.is_pairing_open() ? "true" : "false");
      send_json(request, 200, buf);
      return;
    }

    if (url == "/api/provision" && request->hasParam("lat") && request->hasParam("lon") && request->hasParam("utc")) {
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
      if (!CoopSolar::instance().provision(lat, lon, utc, lit)) {
        send_json(request, 400, "{\"error\":\"invalid_provision\"}");
        return;
      }
      send_json(request, 200, "{\"ok\":true}");
      return;
    }

    if (url == "/api/sync" && request->hasParam("utc")) {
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

    if (url == "/api/preset" && request->hasParam("name")) {
      if (!is_authorized(request)) {
        send_json(request, 401, "{\"error\":\"unauthorized\"}");
        return;
      }
      if (!CoopSolar::instance().set_preset_by_name(request->getParam("name")->value())) {
        send_json(request, 400, "{\"error\":\"invalid_preset\"}");
        return;
      }
      send_json(request, 200, "{\"ok\":true}");
      return;
    }

    if (url == "/api/pair") {
      if (!is_authorized(request)) {
        send_json(request, 401, "{\"error\":\"unauthorized\"}");
        return;
      }
      CoopEspNowHub::instance().open_pairing_window(600);
      send_json(request, 200, "{\"ok\":true,\"pairing_window_sec\":600}");
      return;
    }

    send_json(request, 400, "{\"error\":\"invalid_request\"}");
  }

 private:
  static bool is_authorized(AsyncWebServerRequest* request) {
    const std::string& key = id(coop_api_key);
    if (key.empty() || !request->hasHeader("X-Coop-Api-Key")) return false;
    const auto header = request->get_header("X-Coop-Api-Key");
    return header.has_value() && *header == key;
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

  static void add_cors(AsyncWebServerResponse* resp) {
    resp->addHeader("Access-Control-Allow-Origin", "*");
    resp->addHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
    resp->addHeader("Access-Control-Allow-Headers", "Content-Type, X-Coop-Api-Key");
  }

  static void send_json(AsyncWebServerRequest* request, int code, const char* json) {
    auto* resp = request->beginResponse(code, "application/json", json);
    add_cors(resp);
    request->send(resp);
  }
};

class CoopRestApi {
 public:
  static CoopRestApi& instance() {
    static CoopRestApi inst;
    return inst;
  }

  void begin() {
    if (esphome::web_server_base::global_web_server_base != nullptr) {
      esphome::web_server_base::global_web_server_base->add_handler(new CoopRestHandler());
    } else {
      ESP_LOGE("coop_rest", "Web server base is unavailable");
    }
  }
};
