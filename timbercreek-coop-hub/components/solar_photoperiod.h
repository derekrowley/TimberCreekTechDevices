// CoopSolar manages the solar photoperiod calculations and state for the TimberCreek Coop Hub, including provisioning, outage recovery, and daily light cycle management.

#pragma once
#include "esphome.h"
#include "coop_nvs.h"
#include <cmath>
#include <ctime>
#include <cstring>

enum class CycleState : uint8_t {
  UNCONFIGURED = 0,
  IDLE = 1,
  RAMPING = 2,
  ACTIVE = 3,
  MOLT_PAUSED = 4
};

enum class AvianPreset : uint8_t {
  AUTO_SCHEDULE = 0,
  LAYING_DEFAULT = 1,
  ANTI_PECK_RED = 2,
  COMFORT_CALM = 3,
  SHELL_GROWTH = 4,
  INSPECTION = 5,
  NIGHT_CHECK = 6
};

struct IrKeyMapping {
  uint16_t command;
  const char* action;
};

// 24-Key IR Remote WITH Music Buttons (ESPHome 16-bit NEC x.command values)
static constexpr IrKeyMapping IR_KEY_TABLE[] = {
  {0xFC03, "POWER_TOGGLE"},       // ON button
  {0xFD02, "POWER_OFF"},          // OFF button -> Return to AUTO_SCHEDULE
  {0xFF00, "BRIGHT_UP"},          // Brightness +
  {0xFE01, "BRIGHT_DOWN"},        // Brightness -
  {0xFB04, "PRESET_ANTI_PECK"},   // Red (R) -> Deep Red Anti-Peck (daytime only)
  {0xFA05, "PRESET_SHELL"},       // Green (G) -> Shell & Pullet Growth mix
  {0xF906, "PRESET_NIGHT_CHECK"}, // Blue (B) -> Dim Blue Night Check (15m auto-off)
  {0xF807, "PRESET_INSPECTION"},  // White (W) -> 50/50 WW+CW Inspection (30m auto-off)
  {0xF708, "PRESET_LAYING"},      // Warm Orange -> Laying Default mix
  {0xF20D, "PRESET_CALM"},        // Cyan / Light Blue -> Comfort & Calm (1h)
  {0xE718, "PAIR_OR_PAUSE"},      // Music 1 button -> 10m ESP-NOW Pairing Window
  {0xE619, "TOGGLE_MOLT_PAUSE"}   // Music 2 button -> Toggle Molt / Flock Rest Pause
};

class CoopSolar {
 public:
  static constexpr uint8_t NVS_SCHEMA_VERSION = 1;
  static constexpr uint32_t MIN_VALID_EPOCH = 1700000000UL;
  static constexpr uint32_t MAX_VALID_EPOCH = 4102444800UL;

  static CoopSolar& instance() {
    static CoopSolar inst;
    return inst;
  }

  void begin() {
    if (!prefs_.begin("coop_solar", false)) {
      ESP_LOGE("coop_solar", "NVS initialization failed");
      return;
    }
    lat_ = prefs_.getFloat("lat", 0.0f);
    lon_ = prefs_.getFloat("lon", 0.0f);
    configured_ = prefs_.getBool("cfg", false);
    state_ = static_cast<CycleState>(prefs_.getUChar("state", 0));
    step_idx_ = prefs_.getUShort("step_n", 0);
    last_completed_day_ = prefs_.getUInt("last_day", 0);
    last_completed_epoch_ = prefs_.getUInt("last_epoch", 0);
    outage_recovery_epoch_ = prefs_.getUInt("recovery_ep", 0);
    last_sync_epoch_ = prefs_.getUInt("sync_ep", 0);
    boot_epoch_ = prefs_.getUInt("last_ep", 0);
    boot_millis_ = millis();

    target_hrs_ = prefs_.getFloat("t_hrs", 14.0f);
    fall_start_hrs_ = prefs_.getFloat("f_hrs", 11.0f);
    spring_stop_hrs_ = prefs_.getFloat("s_hrs", 12.0f);
    daily_inc_min_ = prefs_.getUShort("inc_m", 15);
    dawn_fade_min_ = prefs_.getUShort("fade_m", 15);
    overlap_min_ = prefs_.getUShort("ovlp_m", 15);
    molt_paused_ = prefs_.getBool("molt", false);
    manual_off_ = prefs_.getBool("manual_off", false);
    target_steps_ = prefs_.getUShort("t_steps", 0);
    accumulated_on_seconds_today_ = prefs_.getUInt("on_secs", 0);
    lux_paired_ = prefs_.getBool("lux_present", false);
    missed_window_alert_ = prefs_.getBool("missed_fault", false);
    custom_start_day_ = prefs_.getUInt("start_day", 0);

    if (last_completed_epoch_ == 0 && last_completed_day_ > 0) {
      last_completed_epoch_ = last_completed_day_ * 86400UL;
    }

    const uint8_t schema = prefs_.getUChar("schema", 0);
    if (schema < NVS_SCHEMA_VERSION) {
      if (state_ == CycleState::RAMPING && step_idx_ > 0) step_idx_--;
      save_state();
      ESP_LOGI("coop_solar", "Migrated NVS state to schema v%u", NVS_SCHEMA_VERSION);
    }

    if (configured_ && boot_epoch_ > MIN_VALID_EPOCH) {
      evaluate_outage_recovery(boot_epoch_);
    }
  }

  // Called via REST /api/provision, BLE/HA service, or Phase 3 GPS ESP-NOW packet
  bool provision(float lat, float lon, uint32_t utc_epoch, bool already_lit,
                 float current_photoperiod_hrs = 0.0f) {
    if (!is_valid_location(lat, lon) || !is_valid_epoch(utc_epoch)) {
      ESP_LOGE("coop_solar", "Rejected invalid provision data");
      return false;
    }
    if (already_lit && (!std::isfinite(current_photoperiod_hrs) ||
                        current_photoperiod_hrs < 12.0f ||
                        current_photoperiod_hrs > 14.0f)) {
      ESP_LOGE("coop_solar", "Rejected invalid existing photoperiod");
      return false;
    }

    lat_ = lat;
    lon_ = lon;
    configured_ = true;
    if (!sync_utc_clock(utc_epoch, "PROVISION")) return false;

    double day_len = 0.0, sr_utc = 0.0, ss_utc = 0.0;
    compute_solar_utc(utc_epoch, lat_, lon_, day_len, sr_utc, ss_utc);

    if (already_lit) {
      const double existing_supplemental_min =
          std::max(0.0, (current_photoperiod_hrs - day_len) * 60.0);
      const uint16_t existing_steps =
          (uint16_t)std::ceil(existing_supplemental_min / (double)daily_inc_min_);
      const uint16_t target_steps =
          (uint16_t)std::ceil(std::max(0.0, (target_hrs_ - day_len) * 60.0) /
                              (double)daily_inc_min_);
      step_idx_ = existing_steps > 0 ? existing_steps - 1 : 0;
      target_steps_ = target_steps;
      state_ = existing_steps >= target_steps ? CycleState::ACTIVE : CycleState::RAMPING;
    } else {
      step_idx_ = 0;
      state_ = should_start_ramp(utc_epoch / 86400UL, day_len) ? CycleState::RAMPING : CycleState::IDLE;
      target_steps_ = (state_ == CycleState::RAMPING)
          ? (uint16_t)std::ceil(std::max(0.0, (target_hrs_ - day_len) * 60.0) / daily_inc_min_)
          : 0;
    }

    if (!prefs_.putFloat("lat", lat_) || !prefs_.putFloat("lon", lon_) ||
        !prefs_.putBool("cfg", true)) {
      ESP_LOGE("coop_solar", "Failed to persist provision data");
      return false;
    }
    return save_state();
  }

  bool update_location_and_time(float lat, float lon, uint32_t utc_epoch) {
    if (!is_valid_location(lat, lon) || !is_valid_epoch(utc_epoch)) return false;
    lat_ = lat;
    lon_ = lon;
    configured_ = true;
    if (!sync_utc_clock(utc_epoch, "GPS")) return false;
    if (!prefs_.putFloat("lat", lat_) || !prefs_.putFloat("lon", lon_) ||
        !prefs_.putBool("cfg", true)) {
      ESP_LOGE("coop_solar", "Failed to persist GPS location");
      return false;
    }
    return true;
  }

  bool set_location(float lat, float lon) {
    if (!is_valid_location(lat, lon)) return false;
    lat_ = lat;
    lon_ = lon;
    configured_ = true;
    return prefs_.putFloat("lat", lat_) &&
           prefs_.putFloat("lon", lon_) &&
           prefs_.putBool("cfg", true);
  }

  bool sync_utc_clock(uint32_t utc_epoch, const char* source) {
    if (!is_valid_epoch(utc_epoch)) return false;
    boot_epoch_ = utc_epoch;
    boot_millis_ = millis();
    last_sync_epoch_ = utc_epoch;
    time_sync_needed_ = false;
    if (!prefs_.putUInt("sync_ep", last_sync_epoch_) || !prefs_.putUInt("last_ep", utc_epoch)) {
      ESP_LOGE("coop_solar", "Failed to persist UTC clock");
      return false;
    }
    ESP_LOGI("coop_solar", "UTC clock synced (%lu) via %s", (unsigned long)utc_epoch, source);
    return true;
  }

  uint32_t current_utc() const {
    if (boot_epoch_ == 0) return 0;
    return boot_epoch_ + ((millis() - boot_millis_) / 1000UL);
  }

  bool set_target_hours(float h) {
    if (!std::isfinite(h) || h < 12.0f || h > 14.0f) return false;
    target_hrs_ = h;
    target_steps_ = 0;
    return prefs_.putFloat("t_hrs", target_hrs_);
  }
  bool set_fall_start_hours(float h) {
    if (!std::isfinite(h) || h < 9.0f || h > 13.0f) return false;
    fall_start_hrs_ = h;
    return prefs_.putFloat("f_hrs", h);
  }
  bool set_spring_stop_hours(float h) {
    if (!std::isfinite(h) || h < 11.0f || h > 14.0f) return false;
    spring_stop_hrs_ = h;
    return prefs_.putFloat("s_hrs", h);
  }
  bool set_daily_increment(uint16_t m) {
    if (m < 5 || m > 30) return false;
    daily_inc_min_ = m;
    target_steps_ = 0;
    return prefs_.putUShort("inc_m", m);
  }
  bool set_dawn_fade_minutes(uint16_t m) {
    if (m > 30) return false;
    dawn_fade_min_ = m;
    return prefs_.putUShort("fade_m", m);
  }
  bool set_sunrise_overlap_minutes(uint16_t m) {
    if (m > 30) return false;
    overlap_min_ = m;
    return prefs_.putUShort("ovlp_m", m);
  }
  bool set_custom_start_date(const std::string& date) {
    uint32_t day = 0;
    if (!date.empty() && !parse_date_to_day(date, day)) return false;
    custom_start_day_ = day;
    return prefs_.putUInt("start_day", day);
  }
  bool is_valid_custom_start_date(const std::string& date) const {
    uint32_t day = 0;
    return date.empty() || parse_date_to_day(date, day);
  }
  bool set_molt_pause(bool p) {
    molt_paused_ = p;
    return prefs_.putBool("molt", p);
  }
  void set_manual_off(bool off) {
    if (off) {
      manual_preset_ = AvianPreset::AUTO_SCHEDULE;
      manual_expiry_ms_ = 0;
      manual_override_active_ = false;
      manual_override_expiry_ms_ = 0;
      manual_off_ = true;
    } else {
      manual_off_ = false;
    }
    save_state();
  }

  void resume_schedule() {
    manual_off_ = false;
    manual_preset_ = AvianPreset::AUTO_SCHEDULE;
    manual_expiry_ms_ = 0;
    manual_override_active_ = false;
    manual_override_expiry_ms_ = 0;
    save_state();
  }

  bool set_preset_by_name(const std::string& name, uint32_t timeout_sec = 0) {
    bool valid = true;
    if (name == "AUTO_SCHEDULE") {
      resume_schedule();
    } else if (name == "LAYING_DEFAULT") activate_manual_preset(AvianPreset::LAYING_DEFAULT, timeout_sec);
    else if (name == "ANTI_PECK_RED") activate_manual_preset(AvianPreset::ANTI_PECK_RED, timeout_sec);
    else if (name == "COMFORT_CALM") activate_manual_preset(AvianPreset::COMFORT_CALM, timeout_sec);
    else if (name == "SHELL_GROWTH") activate_manual_preset(AvianPreset::SHELL_GROWTH, timeout_sec);
    else if (name == "INSPECTION") activate_manual_preset(AvianPreset::INSPECTION, timeout_sec);
    else if (name == "NIGHT_CHECK") activate_manual_preset(AvianPreset::NIGHT_CHECK, timeout_sec);
    else {
      manual_preset_ = AvianPreset::AUTO_SCHEDULE;
      manual_expiry_ms_ = 0;
      valid = false;
    }
    if (valid) manual_off_ = false;
    save_state();
    return valid;
  }

  void activate_manual_preset(AvianPreset preset, uint32_t timeout_sec) {
    // Safety guardrail: ANTI_PECK_RED stimulates reproductive hormones; restrict to morning/daytime
    if (preset == AvianPreset::ANTI_PECK_RED && !is_morning_daytime()) {
      ESP_LOGW("coop_solar", "Blocked ANTI_PECK_RED at night; falling back to NIGHT_CHECK");
      preset = AvianPreset::NIGHT_CHECK;
      timeout_sec = 900;
    }
    manual_off_ = false;
    manual_preset_ = preset;
    manual_expiry_ms_ = (timeout_sec > 0) ? (millis() + timeout_sec * 1000UL) : 0;
    manual_override_active_ = false;
    manual_override_expiry_ms_ = 0;
    save_state();
  }

  bool activate_manual_override(float r, float g, float b, float cw, float ww,
                                uint32_t timeout_sec) {
    if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b) ||
        !std::isfinite(cw) || !std::isfinite(ww) ||
        r < 0.0f || r > 1.0f || g < 0.0f || g > 1.0f ||
        b < 0.0f || b > 1.0f || cw < 0.0f || cw > 1.0f ||
        ww < 0.0f || ww > 1.0f || timeout_sec < 60 || timeout_sec > 28800) {
      return false;
    }
    manual_off_ = false;
    manual_preset_ = AvianPreset::AUTO_SCHEDULE;
    manual_expiry_ms_ = 0;
    manual_override_active_ = true;
    manual_override_expiry_ms_ = millis() + timeout_sec * 1000UL;
    manual_override_r_ = r;
    manual_override_g_ = g;
    manual_override_b_ = b;
    manual_override_cw_ = cw;
    manual_override_ww_ = ww;
    save_state();
    return true;
  }

  void cycle_manual_preset() {
    manual_off_ = false;
    uint8_t next = (static_cast<uint8_t>(manual_preset_) + 1) % 7;
    AvianPreset p = static_cast<AvianPreset>(next);
    uint32_t to = (p == AvianPreset::INSPECTION) ? 1800 : (p == AvianPreset::NIGHT_CHECK ? 900 : 0);
    activate_manual_preset(p, to);
  }

    void handle_ir_nec(uint16_t addr, uint16_t cmd) {
    ESP_LOGI("coop_ir", "NEC Received -> Address: 0x%04X, Command: 0x%04X", addr, cmd);
    for (const auto& entry : IR_KEY_TABLE) {
      if (entry.command == cmd) {
        std::string act = entry.action;
        if (act == "POWER_TOGGLE") {
          if (manual_off_) set_manual_off(false);
          else if (manual_preset_ == AvianPreset::AUTO_SCHEDULE) activate_manual_preset(AvianPreset::INSPECTION, 1800);
          else activate_manual_preset(AvianPreset::AUTO_SCHEDULE, 0);
        } else if (act == "POWER_OFF") {
          set_manual_off(true);
        } else if (act == "BRIGHT_UP") {
          brightness_scale_ = std::min(1.0f, brightness_scale_ + 0.1f);
        } else if (act == "BRIGHT_DOWN") {
          brightness_scale_ = std::max(0.1f, brightness_scale_ - 0.1f);
        } else if (act == "PRESET_LAYING") {
          activate_manual_preset(AvianPreset::LAYING_DEFAULT, 0);
        } else if (act == "PRESET_CALM") {
          activate_manual_preset(AvianPreset::COMFORT_CALM, 3600);
        } else if (act == "PRESET_ANTI_PECK") {
          activate_manual_preset(AvianPreset::ANTI_PECK_RED, 0);
        } else if (act == "PRESET_SHELL") {
          activate_manual_preset(AvianPreset::SHELL_GROWTH, 0);
        } else if (act == "PRESET_INSPECTION") {
          activate_manual_preset(AvianPreset::INSPECTION, 1800);
        } else if (act == "PRESET_NIGHT_CHECK") {
          activate_manual_preset(AvianPreset::NIGHT_CHECK, 900);
        } else if (act == "PAIR_OR_PAUSE") {
          ir_pair_requested_ = true;
          ESP_LOGI("coop_ir", "10-minute ESP-NOW pairing window requested via IR");
        } else if (act == "TOGGLE_MOLT_PAUSE") {
          set_molt_pause(!molt_paused_);
          ESP_LOGI("coop_ir", "Molt pause toggled: %s", molt_paused_ ? "ON" : "OFF");
        }
        return;
      }
    }
  }

  bool consume_ir_pair_request() {
    if (!ir_pair_requested_) return false;
    ir_pair_requested_ = false;
    return true;
  }

  // Called by Phase 2 Wireless Lux Sensor over ESP-NOW
  bool report_wireless_lux(float lux) {
    if (!std::isfinite(lux) || lux < 0.0f || lux > 65535.0f) return false;
    latest_lux_ = lux;
    last_lux_ms_ = millis();
    if (!lux_paired_) {
      lux_paired_ = true;
      if (!prefs_.putBool("lux_present", true)) {
        ESP_LOGE("coop_solar", "Failed to persist lux sensor state");
        return false;
      }
    }
    return true;
  }

  void tick_1s() {
    uint32_t now = current_utc();

    // Persist epoch every 15 minutes for outage recovery
    if (now > MIN_VALID_EPOCH && (now - last_persisted_ep_) >= 900) {
      if (!prefs_.putUInt("last_ep", now)) {
        ESP_LOGE("coop_solar", "Failed to persist RTC epoch");
      }
      last_persisted_ep_ = now;
    }

    // 30-day off-grid RTC drift check (2,592,000 seconds)
    if (configured_ && last_sync_epoch_ > 0 && now > last_sync_epoch_) {
      time_sync_needed_ = ((now - last_sync_epoch_) > 2592000UL);
    }

    // Handle timed manual preset auto-revert
    if (manual_preset_ != AvianPreset::AUTO_SCHEDULE && manual_expiry_ms_ > 0 && millis() >= manual_expiry_ms_) {
      manual_preset_ = AvianPreset::AUTO_SCHEDULE;
      manual_expiry_ms_ = 0;
    }

    if (manual_override_active_ && manual_override_expiry_ms_ > 0 &&
        millis() >= manual_override_expiry_ms_) {
      manual_override_active_ = false;
      manual_override_expiry_ms_ = 0;
      save_state();
      auto_reverting_manual_override_ = true;
      esphome::light::LightColorValues off;
      off.set_state(false);
      id(coop_light).set_external_state(off);
      auto_reverting_manual_override_ = false;
      scheduled_light_state_ = false;
    }

    if (manual_override_active_) {
      apply_raw_pwm(manual_override_r_, manual_override_g_, manual_override_b_,
                    manual_override_cw_, manual_override_ww_);
      verify_closed_loop_lux(true, AvianPreset::LAYING_DEFAULT,
                             maximum_output_level(AvianPreset::LAYING_DEFAULT, 1.0f));
      update_status_led();
      return;
    }

    // Manual override active
    if (manual_preset_ != AvianPreset::AUTO_SCHEDULE) {
      apply_preset_pwm(manual_preset_, brightness_scale_);
      verify_closed_loop_lux(true, manual_preset_, maximum_output_level(manual_preset_, brightness_scale_));
      update_status_led();
      return;
    }

    // Unconfigured, paused, manually off, or invalid clock -> lights off
    if (!configured_ || molt_paused_ || manual_off_ || now < MIN_VALID_EPOCH) {
      scheduled_active_ = false;
      sync_schedule_light_state(false, "schedule unavailable");
      if (!configured_ && now < MIN_VALID_EPOCH) {
        const bool blue_on = (millis() / 500UL) % 2UL == 0;
        apply_raw_pwm(0, 0, blue_on ? 0.08f : 0.0f, 0, 0);
      } else {
        apply_raw_pwm(0, 0, 0, 0, 0);
      }
      verify_closed_loop_lux(false, AvianPreset::AUTO_SCHEDULE);
      update_status_led();
      return;
    }

    double day_len_hrs = 0.0, sunrise_hr_utc = 0.0, sunset_hr_utc = 0.0;
    compute_solar_utc(now, lat_, lon_, day_len_hrs, sunrise_hr_utc, sunset_hr_utc);
    current_daylight_hrs_ = (float)day_len_hrs;
    current_sunrise_hr_ = (float)sunrise_hr_utc;
    current_sunset_hr_ = (float)sunset_hr_utc;

    uint32_t today_day_num = now / 86400UL;
    double sec_of_day = (double)(now % 86400UL);
    double now_hr_utc = sec_of_day / 3600.0;

    // Seasonal transitions
    if (day_len_hrs >= spring_stop_hrs_ && (state_ == CycleState::ACTIVE || state_ == CycleState::RAMPING)) {
      state_ = CycleState::IDLE;
      step_idx_ = 0;
      target_steps_ = 0;
      save_state();
    } else if (state_ == CycleState::IDLE && should_start_ramp(today_day_num, day_len_hrs)) {
      state_ = CycleState::RAMPING;
      step_idx_ = 0;
      target_steps_ = (uint16_t)std::ceil(max_deficit_steps(day_len_hrs));
      save_state();
    }

    if (state_ == CycleState::IDLE || day_len_hrs >= target_hrs_) {
      scheduled_active_ = false;
      sync_schedule_light_state(false, "cycle inactive");
      apply_raw_pwm(0, 0, 0, 0, 0);
      verify_closed_loop_lux(false, AvianPreset::AUTO_SCHEDULE);
      update_status_led();
      return;
    }

    if (state_ == CycleState::RAMPING && target_steps_ == 0) {
      target_steps_ = (uint16_t)std::ceil(max_deficit_steps(day_len_hrs));
      save_state();
    }

    // Morning-only window calculation (never adds evening light)
    double max_deficit_hrs = std::max(0.0, (double)target_hrs_ - day_len_hrs);
    double supp_hrs = (state_ == CycleState::RAMPING)
        ? std::min(((step_idx_ + 1) * (double)daily_inc_min_) / 60.0, max_deficit_hrs)
        : max_deficit_hrs;

    double active_target_hrs = day_len_hrs + supp_hrs;
    double t_on = sunset_hr_utc - active_target_hrs;
    double t_off = sunrise_hr_utc + ((double)overlap_min_ / 60.0);
    current_supplemental_hrs_ = (float)supp_hrs;
    scheduled_on_hr_ = (float)t_on;
    scheduled_off_hr_ = (float)t_off;

    // Handle UTC midnight wrap cleanly
    double rel_now = now_hr_utc;
    if (t_on < 0.0) { t_on += 24.0; if (rel_now < 12.0) rel_now += 24.0; }
    if (t_off < t_on) t_off += 24.0;

    if (rel_now >= t_on && rel_now < t_off && supp_hrs > 0.01) {
      scheduled_active_ = true;
      sync_schedule_light_state(true, "schedule window");
      window_seen_today_ = true;
      accumulated_on_seconds_today_++;

      // Smooth dawn fade-in
      double elapsed_min = (rel_now - t_on) * 60.0;
      float fade = (dawn_fade_min_ > 0) ? std::min(1.0f, (float)(elapsed_min / dawn_fade_min_)) : 1.0f;
      apply_preset_pwm(AvianPreset::LAYING_DEFAULT, fade * brightness_scale_);
      verify_closed_loop_lux(true, AvianPreset::LAYING_DEFAULT,
                             maximum_output_level(AvianPreset::LAYING_DEFAULT, fade * brightness_scale_));
    } else {
      if (scheduled_active_ && window_seen_today_ && last_completed_day_ != today_day_num) {
        // Morning window finished -> advance ramp step once per completed day
        last_completed_day_ = today_day_num;
        last_completed_epoch_ = now;
        outage_recovery_epoch_ = 0;
        missed_window_alert_ = false;
        if (state_ == CycleState::RAMPING) {
          step_idx_++;
          if ((step_idx_ + 1) >= target_steps_ ||
              ((step_idx_ + 1) * (double)daily_inc_min_) / 60.0 >= max_deficit_hrs) {
            state_ = CycleState::ACTIVE;
          }
        }
        accumulated_on_seconds_today_ = 0;
        save_state();
      }
      scheduled_active_ = false;
      sync_schedule_light_state(false, "schedule window ended");
      apply_raw_pwm(0, 0, 0, 0, 0);
      verify_closed_loop_lux(false, AvianPreset::AUTO_SCHEDULE);
    }
    update_status_led();
  }

  std::string get_state_string() const {
    if (manual_override_active_) return "MANUAL_OVERRIDE";
    if (molt_paused_) return "MOLT_PAUSED";
    if (manual_off_) return "MANUAL_OFF";
    switch (state_) {
      case CycleState::IDLE: return "IDLE";
      case CycleState::RAMPING: return "RAMPING (Step " + std::to_string(step_idx_ + 1) + ")";
      case CycleState::ACTIVE: return "ACTIVE";
      default: return "UNCONFIGURED";
    }
  }

  std::string get_fault_string() const {
    if (fault_light_off_) return "FAULT_LIGHT_OFF";
    if (fault_stuck_on_) return "FAULT_STUCK_ON";
    if (missed_window_alert_) return "FAULT_MISSED_WINDOW";
    if (time_sync_needed_) return "SYNC_CLOCK_REMINDER_30D";
    return "OK";
  }

  bool is_time_sync_needed() const { return time_sync_needed_; }
  uint32_t get_last_sync_epoch() const { return last_sync_epoch_; }
  bool is_manual_off() const { return manual_off_; }
  bool is_manual_override_active() const { return manual_override_active_; }
  bool is_auto_reverting_manual_override() const { return auto_reverting_manual_override_; }
  uint32_t get_manual_override_remaining_seconds() const {
    if (!manual_override_active_ || manual_override_expiry_ms_ == 0) return 0;
    const uint32_t remaining_ms = manual_override_expiry_ms_ > millis()
        ? manual_override_expiry_ms_ - millis() : 0;
    return (remaining_ms + 999UL) / 1000UL;
  }
  bool is_configured() const { return configured_; }
  bool is_molt_paused() const { return molt_paused_; }
  bool is_lux_sensor_present() const { return lux_paired_; }
  float get_latitude() const { return lat_; }
  float get_longitude() const { return lon_; }
  float get_target_hours() const { return target_hrs_; }
  float get_fall_start_hours() const { return fall_start_hrs_; }
  float get_spring_stop_hours() const { return spring_stop_hrs_; }
  uint16_t get_daily_increment_minutes() const { return daily_inc_min_; }
  uint16_t get_dawn_fade_minutes() const { return dawn_fade_min_; }
  uint16_t get_sunrise_overlap_minutes() const { return overlap_min_; }
  float get_natural_daylight_hours() const { return current_daylight_hrs_; }
  float get_sunrise_utc_hours() const { return current_sunrise_hr_; }
  float get_sunset_utc_hours() const { return current_sunset_hr_; }
  float get_supplemental_hours() const { return current_supplemental_hrs_; }
  float get_scheduled_on_utc_hours() const { return scheduled_on_hr_; }
  float get_scheduled_off_utc_hours() const { return scheduled_off_hr_; }
  float get_latest_lux() const { return latest_lux_; }
  bool is_scheduled_active() const { return scheduled_active_; }
  bool is_ramping() const { return state_ == CycleState::RAMPING; }
  uint16_t get_ramp_step() const { return is_ramping() ? step_idx_ + 1 : 0; }
  float get_brightness_percent() const { return brightness_scale_ * 100.0f; }

  std::string get_active_preset_name() const {
    if (manual_override_active_) return "MANUAL_OVERRIDE";
    if (manual_preset_ != AvianPreset::AUTO_SCHEDULE) {
      return preset_name(manual_preset_);
    }
    return "AUTO_SCHEDULE";
  }

  std::string get_custom_start_date() const {
    if (custom_start_day_ == 0) return "";
    uint32_t z = custom_start_day_ + 719468UL;
    uint32_t era = z / 146097UL;
    uint32_t doe = z - era * 146097UL;
    uint32_t yoe = (doe - doe / 1460UL + doe / 36524UL - doe / 146096UL) / 365UL;
    uint32_t year = yoe + era * 400UL;
    uint32_t doy = doe - (365UL * yoe + yoe / 4UL - yoe / 100UL);
    uint32_t mp = (5UL * doy + 2UL) / 153UL;
    uint32_t day = doy - (153UL * mp + 2UL) / 5UL + 1UL;
    uint32_t month = mp < 10UL ? mp + 3UL : mp - 9UL;
    year += (month <= 2UL) ? 1UL : 0UL;
    std::string year_text = std::to_string(year);
    std::string month_text = std::to_string(month);
    std::string day_text = std::to_string(day);
    if (year_text.size() < 4) year_text.insert(0, 4 - year_text.size(), '0');
    if (month_text.size() < 2) month_text.insert(0, 1, '0');
    if (day_text.size() < 2) day_text.insert(0, 1, '0');
    return year_text + "-" + month_text + "-" + day_text;
  }

 private:
  CoopNvs prefs_;
  float lat_ = 0.0f, lon_ = 0.0f;
  bool configured_ = false;
  CycleState state_ = CycleState::UNCONFIGURED;
  uint16_t step_idx_ = 0;
  uint32_t last_completed_day_ = 0;
  uint32_t last_completed_epoch_ = 0;
  uint32_t outage_recovery_epoch_ = 0;
  uint32_t last_sync_epoch_ = 0;
  uint32_t boot_epoch_ = 0;
  uint32_t boot_millis_ = 0;
  uint32_t last_persisted_ep_ = 0;

  float target_hrs_ = 14.0f, fall_start_hrs_ = 11.0f, spring_stop_hrs_ = 12.0f;
  uint16_t daily_inc_min_ = 15, dawn_fade_min_ = 15, overlap_min_ = 15;
  uint16_t target_steps_ = 0;
  uint32_t accumulated_on_seconds_today_ = 0;
  uint32_t custom_start_day_ = 0;
  bool molt_paused_ = false;
  bool manual_off_ = false;
  bool ir_pair_requested_ = false;

  AvianPreset manual_preset_ = AvianPreset::AUTO_SCHEDULE;
  uint32_t manual_expiry_ms_ = 0;
  bool manual_override_active_ = false;
  uint32_t manual_override_expiry_ms_ = 0;
  float manual_override_r_ = 0.0f, manual_override_g_ = 0.0f, manual_override_b_ = 0.0f;
  float manual_override_cw_ = 0.0f, manual_override_ww_ = 0.0f;
  bool auto_reverting_manual_override_ = false;
  float brightness_scale_ = 1.0f;

  bool scheduled_active_ = false;
  bool scheduled_light_state_ = false;
  bool window_seen_today_ = false;
  bool missed_window_alert_ = false;
  bool time_sync_needed_ = false;

  // Phase 2 Lux sensor state
  bool lux_paired_ = false;
  float latest_lux_ = 0.0f;
  uint32_t last_lux_ms_ = 0;
  uint32_t light_on_since_ms_ = 0;
  bool fault_light_off_ = false;
  bool fault_stuck_on_ = false;
  float current_daylight_hrs_ = 0.0f;
  float current_sunrise_hr_ = 0.0f;
  float current_sunset_hr_ = 0.0f;
  float current_supplemental_hrs_ = 0.0f;
  float scheduled_on_hr_ = 0.0f;
  float scheduled_off_hr_ = 0.0f;

  bool save_state() {
    const bool ok =
        prefs_.putUChar("schema", NVS_SCHEMA_VERSION) &&
        prefs_.putUChar("state", static_cast<uint8_t>(state_)) &&
        prefs_.putUShort("step_n", step_idx_) &&
        prefs_.putUShort("t_steps", target_steps_) &&
        prefs_.putUInt("last_day", last_completed_day_) &&
        prefs_.putUInt("last_epoch", last_completed_epoch_) &&
        prefs_.putUInt("recovery_ep", outage_recovery_epoch_) &&
        prefs_.putUInt("on_secs", accumulated_on_seconds_today_) &&
        prefs_.putBool("missed_fault", missed_window_alert_) &&
        prefs_.putBool("manual_off", manual_off_);
    if (!ok) ESP_LOGE("coop_solar", "Failed to persist cycle state");
    return ok;
  }

  void evaluate_outage_recovery(uint32_t estimated_now) {
    if (outage_recovery_epoch_ != 0 && outage_recovery_epoch_ >= last_completed_epoch_) return;
    uint32_t today = estimated_now / 86400UL;
    uint32_t last_completed_day = last_completed_epoch_ / 86400UL;
    if (last_completed_epoch_ == 0 || today <= last_completed_day) return;
    uint32_t missed_days = today - last_completed_day;
    missed_window_alert_ = true;
    if (missed_days == 1) {
      // Keep the current ramp step after one missed morning.
    } else if (missed_days >= 2 && state_ == CycleState::RAMPING) {
      uint16_t back = (uint16_t)std::min<uint32_t>(step_idx_, missed_days);
      step_idx_ -= back;
    }
    outage_recovery_epoch_ = estimated_now;
    save_state();
  }

  bool is_strict_night() const {
    uint32_t now = current_utc();
    if (!configured_ || now < MIN_VALID_EPOCH) return false;
    double d = 0, sr = 0, ss = 0;
    compute_solar_utc(now, lat_, lon_, d, sr, ss);
    double hr = (double)(now % 86400UL) / 3600.0;
    return (sr < ss) ? (hr < sr || hr > ss) : (hr > ss && hr < sr);
  }

  bool is_morning_daytime() const {
    uint32_t now = current_utc();
    if (!configured_ || now < MIN_VALID_EPOCH) return false;
    double d = 0, sr = 0, ss = 0;
    compute_solar_utc(now, lat_, lon_, d, sr, ss);
    double hr = (double)(now % 86400UL) / 3600.0;
    return hr >= sr && hr < 12.0;
  }

  static const char* preset_name(AvianPreset preset) {
    switch (preset) {
      case AvianPreset::LAYING_DEFAULT: return "LAYING_DEFAULT";
      case AvianPreset::ANTI_PECK_RED: return "ANTI_PECK_RED";
      case AvianPreset::COMFORT_CALM: return "COMFORT_CALM";
      case AvianPreset::SHELL_GROWTH: return "SHELL_GROWTH";
      case AvianPreset::INSPECTION: return "INSPECTION";
      case AvianPreset::NIGHT_CHECK: return "NIGHT_CHECK";
      default: return "AUTO_SCHEDULE";
    }
  }

  static float maximum_output_level(AvianPreset preset, float scale) {
      switch (preset) {
        case AvianPreset::LAYING_DEFAULT: return 0.85f * scale;
        case AvianPreset::ANTI_PECK_RED: return 1.00f * scale;
        case AvianPreset::COMFORT_CALM: return 0.70f * scale;
        case AvianPreset::SHELL_GROWTH: return 0.65f * scale;
        case AvianPreset::INSPECTION: return 0.50f * scale;
        case AvianPreset::NIGHT_CHECK: return 0.08f * scale;
        default: return 0.0f;
    }
  }

  void verify_closed_loop_lux(bool expected_on, AvianPreset preset, float output_scale = 1.0f) {
    if (!lux_paired_) return;
    if (expected_on && output_scale <= 0.15f) {
      light_on_since_ms_ = 0;
      fault_light_off_ = false;
      fault_stuck_on_ = false;
      return;
    }
    const bool lux_stale = (millis() - last_lux_ms_) > 180000UL;
    if (lux_stale) {
      fault_light_off_ = expected_on;
      fault_stuck_on_ = false;
      return;
    }

    if (expected_on) {
      if (light_on_since_ms_ == 0) light_on_since_ms_ = millis();
      if ((millis() - light_on_since_ms_) > 60000UL) {
        fault_light_off_ = (latest_lux_ < minimum_lux_for(preset));
      }
      fault_stuck_on_ = false;
    } else {
      light_on_since_ms_ = 0;
      fault_light_off_ = false;
      fault_stuck_on_ = (is_strict_night() && latest_lux_ > 15.0f);
    }
  }

  static float minimum_lux_for(AvianPreset preset) {
    switch (preset) {
      case AvianPreset::LAYING_DEFAULT: return 40.0f;
      case AvianPreset::ANTI_PECK_RED: return 15.0f;
      case AvianPreset::COMFORT_CALM: return 5.0f;
      case AvianPreset::SHELL_GROWTH: return 40.0f;
      case AvianPreset::INSPECTION: return 80.0f;
      case AvianPreset::NIGHT_CHECK: return 0.0f;
      default: return 0.0f;
    }
  }

  void sync_schedule_light_state(bool active, const char* reason) {
    if (scheduled_light_state_ == active) return;

    scheduled_light_state_ = active;
    esphome::light::LightColorValues values;
    values.set_state(active);
    if (active) {
      values.set_color_mode(esphome::light::ColorMode::RGB_COLD_WARM_WHITE);
      values.set_red(0.25f * brightness_scale_);
      values.set_green(0.0f);
      values.set_blue(0.0f);
      values.set_cold_white(0.0f);
      values.set_warm_white(0.85f * brightness_scale_);
    }

    id(schedule_state_sync) = true;
    id(coop_light).set_external_state(values);
    id(schedule_state_sync) = false;
    ESP_LOGI("coop_solar", "Schedule light %s (%s)", active ? "ON" : "OFF", reason);
  }

  bool is_valid_location(float lat, float lon) const {
    return std::isfinite(lat) && std::isfinite(lon) && lat >= -90.0f && lat <= 90.0f &&
           lon >= -180.0f && lon <= 180.0f;
  }

  static bool is_valid_epoch(uint32_t epoch) {
    return epoch >= MIN_VALID_EPOCH && epoch <= MAX_VALID_EPOCH;
  }

  bool should_start_ramp(uint32_t today, double day_len_hrs) const {
    return day_len_hrs <= fall_start_hrs_ &&
           (custom_start_day_ == 0 || today >= custom_start_day_);
  }

  double max_deficit_steps(double day_len_hrs) const {
    const double deficit_min = std::max(0.0, (target_hrs_ - day_len_hrs) * 60.0);
    return deficit_min / daily_inc_min_;
  }

  static bool parse_date_to_day(const std::string& date, uint32_t& day) {
    if (date.size() != 10 || date[4] != '-' || date[7] != '-') return false;
    for (size_t i = 0; i < date.size(); i++) {
      if (i == 4 || i == 7) continue;
      if (date[i] < '0' || date[i] > '9') return false;
    }
    const int year = std::stoi(date.substr(0, 4));
    const int month = std::stoi(date.substr(5, 2));
    const int day_of_month = std::stoi(date.substr(8, 2));
    if (year < 2023 || year > 2100 || month < 1 || month > 12 ||
        day_of_month < 1 || day_of_month > 31) return false;

    const auto days_before_month = [](int y, int m) {
      static constexpr int DAYS[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
      int days = DAYS[m - 1];
      if (m > 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) days++;
      return days;
    };
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    static constexpr int DAYS_IN_MONTH[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (day_of_month > DAYS_IN_MONTH[month - 1] + (month == 2 && leap ? 1 : 0)) return false;

    const uint32_t years = static_cast<uint32_t>(year - 1970);
    const uint32_t leap_days = (year - 1) / 4 - 1969 / 4 -
                               ((year - 1) / 100 - 1969 / 100) +
                               ((year - 1) / 400 - 1969 / 400);
    day = years * 365 + leap_days + days_before_month(year, month) + day_of_month - 1;
    return true;
  }

  void update_status_led() {
    const char* fault = get_fault_string().c_str();
    if (std::strcmp(fault, "OK") == 0) {
      id(hub_status_led).turn_on();
      return;
    }

    uint8_t blinks = 1;
    if (std::strcmp(fault, "FAULT_LIGHT_OFF") == 0) blinks = 2;
    else if (std::strcmp(fault, "FAULT_STUCK_ON") == 0) blinks = 3;
    else if (std::strcmp(fault, "FAULT_MISSED_WINDOW") == 0) blinks = 4;
    const uint32_t phase = (millis() / 250UL) % 10UL;
    if (phase < blinks * 2 && (phase % 2 == 0)) id(hub_status_led).turn_on();
    else id(hub_status_led).turn_off();
  }

  void apply_preset_pwm(AvianPreset p, float scale) {
    switch (p) {
      case AvianPreset::LAYING_DEFAULT: apply_raw_pwm(0.25f * scale, 0, 0, 0, 0.85f * scale); break;
      case AvianPreset::ANTI_PECK_RED:  apply_raw_pwm(1.00f * scale, 0, 0, 0, 0); break;
      case AvianPreset::COMFORT_CALM:   apply_raw_pwm(0, 0.30f * scale, 0.70f * scale, 0, 0); break;
      case AvianPreset::SHELL_GROWTH:   apply_raw_pwm(0, 0.35f * scale, 0, 0, 0.65f * scale); break;
      case AvianPreset::INSPECTION:     apply_raw_pwm(0, 0, 0, 0.50f * scale, 0.50f * scale); break;
      case AvianPreset::NIGHT_CHECK:    apply_raw_pwm(0, 0, 0.08f * scale, 0, 0); break;
      default:                          apply_raw_pwm(0, 0, 0, 0, 0); break;
    }
  }

  void apply_raw_pwm(float r, float g, float b, float cw, float ww) {
    id(pwm_red).set_level(r);
    id(pwm_green).set_level(g);
    id(pwm_blue).set_level(b);
    id(pwm_cw).set_level(cw);
    id(pwm_ww).set_level(ww);
  }

  // NOAA Solar Ephemeris (returns day length in hours, sunrise & sunset in UTC hours)
  static void compute_solar_utc(uint32_t utc_epoch, float lat_deg, float lon_deg,
                                double& day_len_hrs, double& sunrise_utc, double& sunset_utc) {
    constexpr double DEG2RAD = M_PI / 180.0;
    constexpr double RAD2DEG = 180.0 / M_PI;
    time_t t = (time_t)utc_epoch;
    struct tm* g = gmtime(&t);
    int doy = g->tm_yday + 1;

    double gamma = (2.0 * M_PI / 365.0) * (doy - 1);
    double eqtime = 229.18 * (0.000075 + 0.001868 * cos(gamma) - 0.032077 * sin(gamma)
                            - 0.014615 * cos(2 * gamma) - 0.040849 * sin(2 * gamma));
    double decl = 0.006918 - 0.399912 * cos(gamma) + 0.070257 * sin(gamma)
                - 0.006758 * cos(2 * gamma) + 0.000907 * sin(2 * gamma)
                - 0.002697 * cos(3 * gamma) + 0.001480 * sin(3 * gamma);

    double lat_rad = lat_deg * DEG2RAD;
    double cos_ha = (cos(90.833 * DEG2RAD) / (cos(lat_rad) * cos(decl))) - tan(lat_rad) * tan(decl);
    cos_ha = std::max(-1.0, std::min(1.0, cos_ha));
    double ha_deg = acos(cos_ha) * RAD2DEG;

    day_len_hrs = (2.0 * ha_deg) / 15.0;
    double sunrise_min = 720.0 - 4.0 * (lon_deg + ha_deg) - eqtime;
    double sunset_min  = 720.0 - 4.0 * (lon_deg - ha_deg) - eqtime;

    sunrise_utc = fmod((sunrise_min / 60.0) + 48.0, 24.0);
    sunset_utc  = fmod((sunset_min / 60.0) + 48.0, 24.0);
  }
};
