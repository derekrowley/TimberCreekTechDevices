#pragma once
#include "esphome.h"
#include "coop_nvs.h"
#include <cmath>
#include <ctime>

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
  static CoopSolar& instance() {
    static CoopSolar inst;
    return inst;
  }

  void begin() {
    prefs_.begin("coop_solar", false);
    lat_ = prefs_.getFloat("lat", 0.0f);
    lon_ = prefs_.getFloat("lon", 0.0f);
    configured_ = prefs_.getBool("cfg", false);
    state_ = static_cast<CycleState>(prefs_.getUChar("state", 0));
    step_idx_ = prefs_.getUShort("step_n", 0);
    last_completed_day_ = prefs_.getUInt("last_day", 0);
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

    if (configured_ && boot_epoch_ > 1700000000UL) {
      evaluate_outage_recovery(boot_epoch_);
    }
  }

  // Called via REST /api/provision, BLE/HA service, or Phase 3 GPS ESP-NOW packet
  void provision(float lat, float lon, uint32_t utc_epoch, bool already_lit) {
    lat_ = lat;
    lon_ = lon;
    configured_ = true;
    sync_utc_clock(utc_epoch, "PROVISION");

    double day_len = 0.0, sr_utc = 0.0, ss_utc = 0.0;
    compute_solar_utc(utc_epoch, lat_, lon_, day_len, sr_utc, ss_utc);

    if (already_lit) {
      double deficit_min = std::max(0.0, (target_hrs_ - day_len) * 60.0);
      step_idx_ = (uint16_t)std::ceil(deficit_min / (double)daily_inc_min_);
      state_ = CycleState::ACTIVE;
    } else {
      step_idx_ = 0;
      state_ = (day_len <= fall_start_hrs_) ? CycleState::RAMPING : CycleState::IDLE;
    }

    prefs_.putFloat("lat", lat_);
    prefs_.putFloat("lon", lon_);
    prefs_.putBool("cfg", true);
    save_state();
  }

  void sync_utc_clock(uint32_t utc_epoch, const char* source) {
    if (utc_epoch < 1700000000UL) return;
    boot_epoch_ = utc_epoch;
    boot_millis_ = millis();
    last_sync_epoch_ = utc_epoch;
    time_sync_needed_ = false;
    prefs_.putUInt("sync_ep", last_sync_epoch_);
    prefs_.putUInt("last_ep", utc_epoch);
    ESP_LOGI("coop_solar", "UTC clock synced (%lu) via %s", (unsigned long)utc_epoch, source);
  }

  uint32_t current_utc() const {
    if (boot_epoch_ == 0) return 0;
    return boot_epoch_ + ((millis() - boot_millis_) / 1000UL);
  }

  void set_target_hours(float h) { target_hrs_ = std::min(14.0f, std::max(12.0f, h)); prefs_.putFloat("t_hrs", target_hrs_); }
  void set_fall_start_hours(float h) { fall_start_hrs_ = h; prefs_.putFloat("f_hrs", h); }
  void set_spring_stop_hours(float h) { spring_stop_hrs_ = h; prefs_.putFloat("s_hrs", h); }
  void set_daily_increment(uint16_t m) { daily_inc_min_ = m; prefs_.putUShort("inc_m", m); }
  void set_molt_pause(bool p) { molt_paused_ = p; prefs_.putBool("molt", p); }

  void set_preset_by_name(const std::string& name) {
    if (name == "LAYING_DEFAULT") activate_manual_preset(AvianPreset::LAYING_DEFAULT, 0);
    else if (name == "ANTI_PECK_RED") activate_manual_preset(AvianPreset::ANTI_PECK_RED, 0);
    else if (name == "COMFORT_CALM") activate_manual_preset(AvianPreset::COMFORT_CALM, 3600);
    else if (name == "SHELL_GROWTH") activate_manual_preset(AvianPreset::SHELL_GROWTH, 0);
    else if (name == "INSPECTION") activate_manual_preset(AvianPreset::INSPECTION, 1800);
    else if (name == "NIGHT_CHECK") activate_manual_preset(AvianPreset::NIGHT_CHECK, 900);
    else {
      manual_preset_ = AvianPreset::AUTO_SCHEDULE;
      manual_expiry_ms_ = 0;
    }
  }

  void activate_manual_preset(AvianPreset preset, uint32_t timeout_sec) {
    // Safety guardrail: ANTI_PECK_RED stimulates reproductive hormones; restrict to daytime/morning
    if (preset == AvianPreset::ANTI_PECK_RED && is_strict_night()) {
      ESP_LOGW("coop_solar", "Blocked ANTI_PECK_RED at night; falling back to NIGHT_CHECK");
      preset = AvianPreset::NIGHT_CHECK;
      timeout_sec = 900;
    }
    manual_preset_ = preset;
    manual_expiry_ms_ = (timeout_sec > 0) ? (millis() + timeout_sec * 1000UL) : 0;
  }

  void cycle_manual_preset() {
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
          if (manual_preset_ == AvianPreset::AUTO_SCHEDULE) activate_manual_preset(AvianPreset::INSPECTION, 1800);
          else activate_manual_preset(AvianPreset::AUTO_SCHEDULE, 0);
        } else if (act == "POWER_OFF") {
          activate_manual_preset(AvianPreset::AUTO_SCHEDULE, 0);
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
  void report_wireless_lux(float lux) {
    latest_lux_ = lux;
    last_lux_ms_ = millis();
    lux_paired_ = true;
  }

  void tick_1s() {
    uint32_t now = current_utc();

    // Persist epoch every 15 minutes for outage recovery
    if (now > 1700000000UL && (now - last_persisted_ep_) >= 900) {
      prefs_.putUInt("last_ep", now);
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

    // Manual override active
    if (manual_preset_ != AvianPreset::AUTO_SCHEDULE) {
      apply_preset_pwm(manual_preset_, brightness_scale_);
      return;
    }

    // Unconfigured, paused, or invalid clock -> lights off
    if (!configured_ || molt_paused_ || now < 1700000000UL) {
      scheduled_active_ = false;
      apply_raw_pwm(0, 0, 0, 0, 0);
      return;
    }

    double day_len_hrs = 0.0, sunrise_hr_utc = 0.0, sunset_hr_utc = 0.0;
    compute_solar_utc(now, lat_, lon_, day_len_hrs, sunrise_hr_utc, sunset_hr_utc);

    uint32_t today_day_num = now / 86400UL;
    double sec_of_day = (double)(now % 86400UL);
    double now_hr_utc = sec_of_day / 3600.0;

    // Seasonal transitions
    if (day_len_hrs >= spring_stop_hrs_ && (state_ == CycleState::ACTIVE || state_ == CycleState::RAMPING)) {
      state_ = CycleState::IDLE;
      step_idx_ = 0;
      save_state();
    } else if (state_ == CycleState::IDLE && day_len_hrs <= fall_start_hrs_) {
      state_ = CycleState::RAMPING;
      step_idx_ = 0;
      save_state();
    }

    if (state_ == CycleState::IDLE || day_len_hrs >= target_hrs_) {
      scheduled_active_ = false;
      apply_raw_pwm(0, 0, 0, 0, 0);
      verify_closed_loop_lux(false);
      return;
    }

    // Morning-only window calculation (never adds evening light)
    double max_deficit_hrs = std::max(0.0, (double)target_hrs_ - day_len_hrs);
    double supp_hrs = (state_ == CycleState::RAMPING)
        ? std::min((step_idx_ * (double)daily_inc_min_) / 60.0, max_deficit_hrs)
        : max_deficit_hrs;

    double active_target_hrs = day_len_hrs + supp_hrs;
    double t_on = sunset_hr_utc - active_target_hrs;
    double t_off = sunrise_hr_utc + ((double)overlap_min_ / 60.0);

    // Handle UTC midnight wrap cleanly
    double rel_now = now_hr_utc;
    if (t_on < 0.0) { t_on += 24.0; if (rel_now < 12.0) rel_now += 24.0; }
    if (t_off < t_on) t_off += 24.0;

    if (rel_now >= t_on && rel_now < t_off && supp_hrs > 0.01) {
      scheduled_active_ = true;
      window_seen_today_ = true;

      // Smooth dawn fade-in
      double elapsed_min = (rel_now - t_on) * 60.0;
      float fade = (dawn_fade_min_ > 0) ? std::min(1.0f, (float)(elapsed_min / dawn_fade_min_)) : 1.0f;
      apply_preset_pwm(AvianPreset::LAYING_DEFAULT, fade * brightness_scale_);
      verify_closed_loop_lux(true);
    } else {
      if (scheduled_active_ && window_seen_today_ && last_completed_day_ != today_day_num) {
        // Morning window finished -> advance ramp step once per completed day
        last_completed_day_ = today_day_num;
        if (state_ == CycleState::RAMPING) {
          step_idx_++;
          if ((step_idx_ * (double)daily_inc_min_) / 60.0 >= max_deficit_hrs) {
            state_ = CycleState::ACTIVE;
          }
        }
        save_state();
      }
      scheduled_active_ = false;
      apply_raw_pwm(0, 0, 0, 0, 0);
      verify_closed_loop_lux(false);
    }
  }

  std::string get_state_string() const {
    if (molt_paused_) return "MOLT_PAUSED";
    switch (state_) {
      case CycleState::IDLE: return "IDLE";
      case CycleState::RAMPING: return "RAMPING (Step " + std::to_string(step_idx_) + ")";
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

 private:
  CoopNvs prefs_;
  float lat_ = 0.0f, lon_ = 0.0f;
  bool configured_ = false;
  CycleState state_ = CycleState::UNCONFIGURED;
  uint16_t step_idx_ = 0;
  uint32_t last_completed_day_ = 0;
  uint32_t last_sync_epoch_ = 0;
  uint32_t boot_epoch_ = 0;
  uint32_t boot_millis_ = 0;
  uint32_t last_persisted_ep_ = 0;

  float target_hrs_ = 14.0f, fall_start_hrs_ = 11.0f, spring_stop_hrs_ = 12.0f;
  uint16_t daily_inc_min_ = 15, dawn_fade_min_ = 15, overlap_min_ = 15;
  bool molt_paused_ = false;
  bool ir_pair_requested_ = false;

  AvianPreset manual_preset_ = AvianPreset::AUTO_SCHEDULE;
  uint32_t manual_expiry_ms_ = 0;
  float brightness_scale_ = 1.0f;

  bool scheduled_active_ = false;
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

  void save_state() {
    prefs_.putUChar("state", static_cast<uint8_t>(state_));
    prefs_.putUShort("step_n", step_idx_);
    prefs_.putUInt("last_day", last_completed_day_);
  }

  void evaluate_outage_recovery(uint32_t estimated_now) {
    uint32_t today = estimated_now / 86400UL;
    if (last_completed_day_ == 0 || today <= last_completed_day_) return;
    uint32_t missed_days = today - last_completed_day_;
    if (missed_days == 1) {
      missed_window_alert_ = true;
    } else if (missed_days >= 2 && state_ == CycleState::RAMPING) {
      uint16_t back = (uint16_t)std::min<uint32_t>(step_idx_, missed_days - 1);
      step_idx_ -= back;
      save_state();
    }
  }

  bool is_strict_night() const {
    uint32_t now = current_utc();
    if (!configured_ || now < 1700000000UL) return false;
    double d = 0, sr = 0, ss = 0;
    compute_solar_utc(now, lat_, lon_, d, sr, ss);
    double hr = (double)(now % 86400UL) / 3600.0;
    return (sr < ss) ? (hr < sr || hr > ss) : (hr > ss && hr < sr);
  }

  void verify_closed_loop_lux(bool expected_on) {
    if (!lux_paired_ || (millis() - last_lux_ms_) > 180000UL) return;
    if (expected_on) {
      if (light_on_since_ms_ == 0) light_on_since_ms_ = millis();
      if ((millis() - light_on_since_ms_) > 60000UL) {
        fault_light_off_ = (latest_lux_ < 10.0f);
      }
      fault_stuck_on_ = false;
    } else {
      light_on_since_ms_ = 0;
      fault_light_off_ = false;
      fault_stuck_on_ = (is_strict_night() && latest_lux_ > 15.0f);
    }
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
