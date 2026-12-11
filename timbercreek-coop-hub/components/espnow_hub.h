// CoopEspNowHub manages ESP-NOW communication for the TimberCreek Coop Hub, including peer discovery, pairing, and telemetry handling.

#pragma once
#include "esphome.h"
#include "solar_photoperiod.h"
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_random.h>
#include "coop_nvs.h"
#include <algorithm>
#include <cstring>

enum class CoopMsgType : uint8_t {
  DISCOVERY_REQ = 0x01,
  PAIR_OFFER    = 0x02,
  TELEMETRY_LUX = 0x10,
  TELEMETRY_GPS = 0x11,
  TELEMETRY_ENV = 0x12
};

enum class CoopNodeType : uint8_t {
  LUX_BH1750 = 2,
  GPS_NEO6M  = 3,
  ENV_BME680 = 4
};

#pragma pack(push, 1)
struct CoopPacket {
  uint8_t magic[4];       // {'C','O','O','P'}
  uint8_t msg_type;
  uint8_t node_type;
  uint8_t wifi_channel;
  uint8_t lmk[16];
  float val1;             // lux / lat / temp_c
  float val2;             // lon / humidity
  uint32_t utc_epoch;     // Phase 3 GPS atomic UTC
};
#pragma pack(pop)

// Shared 16-byte Factory Discovery Key ("COOP_DISCOVERY_1")
static constexpr uint8_t FACTORY_DISCOVERY_KEY[16] = {
  'C','O','O','P','_','D','I','S','C','O','V','E','R','Y','_','1'
};

class CoopEspNowHub {
 public:
  static constexpr uint8_t MAX_PAIRED_PEERS = 20;

  static CoopEspNowHub& instance() {
    static CoopEspNowHub inst;
    return inst;
  }

  void begin() {
    if (!prefs_.begin("coop_espnow", false)) {
      ESP_LOGE("coop_espnow", "NVS initialization failed");
      return;
    }
    if (prefs_.getBytesLength("lmk") == 16) {
      if (prefs_.getBytes("lmk", local_master_key_, 16) != 16) {
        ESP_LOGE("coop_espnow", "Failed to read local master key");
        return;
      }
    } else {
      esp_fill_random(local_master_key_, 16);
      if (!prefs_.putBytes("lmk", local_master_key_, 16)) {
        ESP_LOGE("coop_espnow", "Failed to persist local master key");
        return;
      }
    }

    if (esp_now_init() != ESP_OK) {
      ESP_LOGE("coop_espnow", "esp_now_init failed");
      return;
    }

    if (esp_now_set_pmk(FACTORY_DISCOVERY_KEY) != ESP_OK ||
        esp_now_register_recv_cb(&CoopEspNowHub::on_recv_static) != ESP_OK) {
      ESP_LOGE("coop_espnow", "Failed to configure ESP-NOW");
      return;
    }

    // Keep pairing open for the first 24 hours out-of-the-box
    pairing_until_ms_ = millis() + 86400000UL;
    restore_saved_peers();
    ESP_LOGI("coop_espnow", "Pure C++ ESP-NOW Hub active");
  }

  void open_pairing_window(uint32_t seconds) {
    pairing_until_ms_ = millis() + (seconds * 1000UL);
  }

  bool is_pairing_open() const {
    return millis() < pairing_until_ms_;
  }

  uint8_t paired_peer_count() const {
    return peer_count_;
  }

  void tick_1s() {
    if (pending_offer_) {
      pending_offer_ = false;
      send_pair_offer(pending_mac_);
    }
  }

 private:
  CoopNvs prefs_;
  uint8_t local_master_key_[16]{};
  uint32_t pairing_until_ms_ = 0;
  uint8_t peer_count_ = 0;

  volatile bool pending_offer_ = false;
  uint8_t pending_mac_[6]{};

  static void on_recv_static(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
    if (!info || !data || len != (int)sizeof(CoopPacket)) return;
    CoopPacket pkt{};
    std::memcpy(&pkt, data, sizeof(CoopPacket));
    if (std::memcmp(pkt.magic, "COOP", 4) != 0) return;
    instance().handle_packet(info->src_addr, pkt);
  }

  void handle_packet(const uint8_t* mac, const CoopPacket& pkt) {
    auto type = static_cast<CoopMsgType>(pkt.msg_type);

    if (type == CoopMsgType::DISCOVERY_REQ) {
      if (!is_pairing_open()) return;
      std::memcpy(pending_mac_, mac, 6);
      pending_offer_ = true;
      return;
    }

    if (type == CoopMsgType::TELEMETRY_LUX) {
      if (pkt.node_type != static_cast<uint8_t>(CoopNodeType::LUX_BH1750) ||
          !is_registered_peer(mac)) {
        return;
      }
      if (!CoopSolar::instance().report_wireless_lux(pkt.val1)) {
        ESP_LOGW("coop_espnow", "Rejected invalid lux telemetry");
      }
    } else if (type == CoopMsgType::TELEMETRY_GPS && pkt.utc_epoch > 1700000000UL) {
      if (pkt.node_type != static_cast<uint8_t>(CoopNodeType::GPS_NEO6M) ||
          !is_registered_peer(mac)) {
        return;
      }
      if (!CoopSolar::instance().update_location_and_time(pkt.val1, pkt.val2, pkt.utc_epoch)) {
        ESP_LOGW("coop_espnow", "Rejected invalid GPS telemetry");
      }
    }
  }

  void send_pair_offer(const uint8_t* mac) {
    uint8_t primary_ch = 1;
    wifi_second_chan_t second_ch;
    esp_wifi_get_channel(&primary_ch, &second_ch);

    // Temporarily add unencrypted peer on current channel to deliver LMK + channel
    esp_now_peer_info_t peer{};
    std::memcpy(peer.peer_addr, mac, 6);
    peer.channel = primary_ch;
    peer.encrypt = false;
    esp_now_del_peer(mac);
    if (esp_now_add_peer(&peer) != ESP_OK) return;

    CoopPacket offer{};
    std::memcpy(offer.magic, "COOP", 4);
    offer.msg_type = static_cast<uint8_t>(CoopMsgType::PAIR_OFFER);
    offer.wifi_channel = primary_ch;
    std::memcpy(offer.lmk, local_master_key_, 16);

    if (esp_now_send(mac, reinterpret_cast<const uint8_t*>(&offer), sizeof(offer)) != ESP_OK) {
      esp_now_del_peer(mac);
      return;
    }

    // Upgrade peer to encrypted LMK session & persist in NVS
    esp_now_del_peer(mac);
    peer.encrypt = true;
    std::memcpy(peer.lmk, local_master_key_, 16);
    if (esp_now_add_peer(&peer) == ESP_OK) {
      if (!save_peer_mac(mac)) {
        esp_now_del_peer(mac);
        return;
      }
      ESP_LOGI("coop_espnow", "Paired encrypted satellite node on Ch %u", primary_ch);
    }
  }

  bool save_peer_mac(const uint8_t* mac) {
    uint8_t count = std::min<uint8_t>(prefs_.getUChar("p_cnt", 0), MAX_PAIRED_PEERS);
    for (uint8_t i = 0; i < count; i++) {
      uint8_t existing[6]{};
      char key[12];
      snprintf(key, sizeof(key), "mac_%u", i);
      prefs_.getBytes(key, existing, 6);
      if (std::memcmp(existing, mac, 6) == 0) return true;
    }
    if (count >= MAX_PAIRED_PEERS) return false;
    char key[12];
    snprintf(key, sizeof(key), "mac_%u", count);
    if (!prefs_.putBytes(key, mac, 6) || !prefs_.putUChar("p_cnt", count + 1)) {
      ESP_LOGE("coop_espnow", "Failed to persist paired peer");
      return false;
    }
    peer_count_ = count + 1;
    return true;
  }

  void restore_saved_peers() {
    const uint8_t stored_count = prefs_.getUChar("p_cnt", 0);
    const uint8_t count = std::min<uint8_t>(stored_count, MAX_PAIRED_PEERS);
    peer_count_ = 0;
    uint8_t primary_ch = 1;
    wifi_second_chan_t second_ch;
    esp_wifi_get_channel(&primary_ch, &second_ch);

    for (uint8_t i = 0; i < count; i++) {
      uint8_t mac[6]{};
      char key[12];
      snprintf(key, sizeof(key), "mac_%u", i);
      if (prefs_.getBytes(key, mac, 6) == 6) {
        esp_now_peer_info_t peer{};
        std::memcpy(peer.peer_addr, mac, 6);
        peer.channel = primary_ch;
        peer.encrypt = true;
        std::memcpy(peer.lmk, local_master_key_, 16);
        if (esp_now_add_peer(&peer) == ESP_OK) peer_count_++;
      }
    }
  }

  bool is_registered_peer(const uint8_t* mac) {
    for (uint8_t i = 0; i < peer_count_; i++) {
      uint8_t existing[6]{};
      char key[12];
      snprintf(key, sizeof(key), "mac_%u", i);
      if (prefs_.getBytes(key, existing, 6) == 6 &&
          std::memcmp(existing, mac, 6) == 0) {
        return true;
      }
    }
    return false;
  }
};
