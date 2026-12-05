#include <array>
#include <atomic>
#include <bitset>
#include <algorithm>
#include <cassert>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <functional>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#include "EnergyHistoryCosts.h"
#include "EnergyHistoryBoilerCosts.h"

using namespace esphome::openquatt_energy_history;

uint32_t simulated_uptime_ms = 0;
uint32_t millis() { return simulated_uptime_ms; }

struct Mutex {
  bool held_by_http{false};
  bool acquired{false};
  bool http_context{false};
  bool owner_http{false};
  bool release_during_shutdown_wait{false};
  std::function<void()> before_http_take;
};
using SemaphoreHandle_t = Mutex*;
using TickType_t = uint32_t;
constexpr TickType_t portMAX_DELAY = UINT32_MAX;
constexpr int pdTRUE = 1;
constexpr TickType_t pdMS_TO_TICKS(uint32_t ms) { return ms; }
constexpr int ESP_RST_SW = 3;
constexpr int ESP_RST_POWERON = 1;
int reset_reason = ESP_RST_SW;
int esp_reset_reason() { return reset_reason; }

int xSemaphoreTake(SemaphoreHandle_t mutex, TickType_t timeout) {
  if (mutex->http_context) {
    assert(timeout == portMAX_DELAY);
  } else {
    assert(timeout == 0 || timeout == 200);
  }
  if (timeout == 200 && mutex->release_during_shutdown_wait) {
    assert(mutex->held_by_http);
    mutex->held_by_http = false;
  }
  if (mutex->acquired) {
    assert(mutex->owner_http && !mutex->http_context);  // The simulated main loop cannot take HTTP's mutex.
    return 0;
  }
  if (mutex->held_by_http) {
    assert(!mutex->http_context);
    return 0;
  }
  if (mutex->http_context && mutex->before_http_take) {
    std::exchange(mutex->before_http_take, {})();
  }
  mutex->acquired = true;
  mutex->owner_http = mutex->http_context;
  return pdTRUE;
}

void xSemaphoreGive(SemaphoreHandle_t mutex) {
  assert(mutex->acquired && !mutex->held_by_http);
  mutex->acquired = false;
}

using esp_err_t = int;
constexpr esp_err_t ESP_OK = 0;
using nvs_handle_t = int;
constexpr int NVS_READWRITE = 1;
constexpr int NVS_READONLY = 0;
constexpr int ESP_ERR_NVS_NOT_FOUND = 2;
bool has_shutdown_marker = false;
bool nvs_readonly_failure = false;
uint8_t nvs_shutdown_version = 0;
int nvs_open(const char*, int, nvs_handle_t* handle) {
  *handle = 1;
  return ESP_OK;
}
int nvs_get_u8(nvs_handle_t, const char*, uint8_t* value) {
  if (!has_shutdown_marker) {
    return 1;
  }
  *value = nvs_shutdown_version;
  return ESP_OK;
}
int nvs_erase_key(nvs_handle_t, const char*) {
  if (!has_shutdown_marker) {
    return ESP_ERR_NVS_NOT_FOUND;
  }
  if (nvs_readonly_failure) {
    return 1;
  }
  has_shutdown_marker = false;
  return ESP_OK;
}
int nvs_set_u8(nvs_handle_t, const char*, uint8_t value) {
  if (nvs_readonly_failure) {
    return 1;
  }
  nvs_shutdown_version = value;
  has_shutdown_marker = true;
  return ESP_OK;
}
FixedDayTariff saved_tariff, staged_tariff;
bool fail_tariff_commit = false;
int nvs_get_blob(nvs_handle_t, const char*, void* value, size_t* bytes) {
  if (!saved_tariff.date) return ESP_ERR_NVS_NOT_FOUND;
  assert(*bytes == sizeof(saved_tariff));
  std::memcpy(value, &saved_tariff, sizeof(saved_tariff));
  return ESP_OK;
}
int nvs_set_blob(nvs_handle_t, const char*, const void* value, size_t bytes) {
  assert(bytes == sizeof(staged_tariff));
  std::memcpy(&staged_tariff, value, bytes);
  return ESP_OK;
}
int nvs_commit(nvs_handle_t) {
  if (staged_tariff.date != 0U) {
    const auto value = std::exchange(staged_tariff, {});
    if (fail_tariff_commit) return 1;
    saved_tariff = value;
  }
  return ESP_OK;
}
void nvs_close(nvs_handle_t) {}

struct esp_partition_t {
  mutable std::vector<uint8_t> bytes;
  const Mutex* mutex;
  std::function<void(const void*)> after_write;
  std::function<void(size_t)> after_erase;
  bool fail_writes{false};
  bool fail_boiler_writes{false};
  bool fail_reads{false};
  mutable size_t partial_daily_write_bytes{0};
  bool encrypted{false};
  size_t size{0};
};

esp_err_t esp_partition_write(const esp_partition_t* p, size_t offset, const void* src, size_t length) {
  assert(p->mutex->acquired && offset + length <= p->bytes.size());
  if (p->fail_writes || (p->fail_boiler_writes && length == 16)) {
    return 1;
  }
  const auto* input = static_cast<const uint8_t*>(src);
  const size_t partial = length == 64U ? std::exchange(p->partial_daily_write_bytes, 0) : 0U;
  if (partial != 0U) {
    assert(partial <= length);
    for (size_t i = 0; i < partial; ++i) {
      assert((p->bytes[offset + i] & input[i]) == input[i]);
      p->bytes[offset + i] = input[i];
    }
    return 1;
  }
  for (size_t i = 0; i < length; ++i) {
    assert((p->bytes[offset + i] & input[i]) == input[i]);  // Flash cannot set an erased bit back to one.
    p->bytes[offset + i] = input[i];
  }
  if (length == 64U) p->after_write(src);
  return ESP_OK;
}

esp_err_t esp_partition_read(const esp_partition_t* p, size_t offset, void* dst, size_t length) {
  assert(p->mutex->acquired && offset + length <= p->bytes.size());
  if (p->fail_reads) return 1;
  std::memcpy(dst, p->bytes.data() + offset, length);
  return ESP_OK;
}

esp_err_t esp_partition_read_raw(const esp_partition_t* p, size_t offset, void* dst, size_t length) {
  return esp_partition_read(p, offset, dst, length);
}

esp_err_t esp_partition_erase_range(const esp_partition_t* p, size_t offset, size_t length) {
  assert(p->mutex->acquired && offset + length <= p->bytes.size());
  std::fill_n(p->bytes.begin() + offset, length, 0xFFU);
  p->after_erase(length);
  return ESP_OK;
}

#define ESP_LOGW(...) ((void)0)

// COMPONENT_LOCK

struct Clock {
  struct Time {
    int year{2026};
    int month{11};
    int day_of_month{14};
    int hour{0};
    time_t timestamp{0};
    bool is_valid() const { return true; }
  } sample;
  Time now() const { return sample; }
  void add_on_time_sync_callback(std::function<void()> callback) { this->on_sync = std::move(callback); }
  std::function<void()> on_sync;
};

using ESPTime = Clock::Time;

struct Counter {
  float state{0.0f};
  bool has_state() const { return true; }
  void add_on_state_callback(std::function<void(float)> callback) { this->on_state = std::move(callback); }
  void publish(float value) {
    this->state = value;
    this->on_state(value);
  }
  std::function<void(float)> on_state;
};

struct OpenQuattFlashLayout {
  static constexpr size_t BOILER_COST_HISTORY_OFFSET = 256;
  static constexpr size_t BOILER_COST_HISTORY_BYTES = 128;
  static constexpr size_t BOILER_COST_HISTORY_END_OFFSET = BOILER_COST_HISTORY_OFFSET + BOILER_COST_HISTORY_BYTES;
};

class OpenQuattEnergyHistory {
 public:
  static constexpr uint32_t UNKNOWN_WH = UINT32_MAX;
  static constexpr size_t DAILY_COUNTER_COUNT = 7;
  static constexpr size_t HOURLY_SLOT_COUNT = 168;
  static constexpr size_t EXPORT_HOUR_DATE_COUNT = 365 + 7;
  static constexpr size_t FLASH_SLOT_SIZE = 64;
  static constexpr size_t HOUR_FLASH_SLOT_SIZE = 1024;
  static constexpr uint32_t RECORD_MAGIC = 0x3148454F;
  static constexpr uint16_t RECORD_VERSION = 1;
  static constexpr uint16_t FLAG_PARTIAL = 1;
  static constexpr uint16_t BOILER_SOURCE_SHIFT = 1, BOILER_SOURCE_UNCERTAIN = 3;
  static constexpr size_t BASE_OFFSET = 0;
  static constexpr size_t HOUR_FLASH_BASE_OFFSET = 256;
  static constexpr size_t FLASH_SECTOR_SIZE = 128;
  static constexpr uint16_t MIN_DATE_YEAR = 2020;
  static constexpr uint16_t MAX_DATE_YEAR = 2099;
  static constexpr size_t DATE_BITMAP_BYTES = ((MAX_DATE_YEAR - MIN_DATE_YEAR + 1) * 12 * 31 + 7) / 8;

  // COMPONENT_RECORDS
  enum class FixedRateWrite { WRITTEN, SKIPPED, ERROR };
  enum class DayArchiveState { OPEN, CLOSED, UNAVAILABLE };
  static uint16_t archived_boiler_source_(uint16_t flags) {
    return (flags >> BOILER_SOURCE_SHIFT) & BOILER_SOURCE_UNCERTAIN;
  }
  // COMPONENT_DECLARATIONS

  struct State {
    PendingSample pending_samples[PENDING_SAMPLE_CAPACITY]{};
    EnergyHistoryHourRecord hour_records[HOURLY_SLOT_COUNT]{};
    EnergyHistoryValues hour_import_values[24]{};
    uint8_t stored_day_bitmap[DATE_BITMAP_BYTES]{};
    uint8_t boiler_source_bitmaps[2][DATE_BITMAP_BYTES]{};
    uint8_t stored_hour_day_bitmap[DATE_BITMAP_BYTES]{};
  } state;
  struct Archived {
    uint32_t date;
    uint32_t wh;
    bool partial;
  };
  struct HourArchive {
    uint32_t date;
    uint8_t hour;
    uint32_t wh;
    bool partial;
  };
  std::vector<Archived> day_writes;
  std::vector<HourArchive> hour_writes;
  unsigned clears{0};
  unsigned refreshes{0};
  Mutex mutex;
  Clock clock;
  SemaphoreHandle_t hour_state_mutex_{&mutex};
  Clock* clock_{&clock};
  BoilerJournal boiler_journal;
  BoilerJournal* boiler_storage_{nullptr};
  std::atomic<uint8_t> boiler_cost_mode_{1};
  FixedDayTariff day_tariff_{};
  bool day_tariff_durable_{true};
  uint32_t tariff_capture_date_{0};
  uint32_t boiler_change_date_{0};
  TariffSampleTime last_tariff_sample_{};
  uint8_t last_tariff_hour_{0};
  FixedTariffRates (*fixed_tariff_reader_)(){nullptr};
  std::array<Counter, DAILY_COUNTER_COUNT> sensor_states{};
  std::array<Counter*, DAILY_COUNTER_COUNT> daily_counters_{};
  std::bitset<DAILY_COUNTER_COUNT> daily_counters_ready_{};
  uint32_t daily_counter_date_{0};
  size_t pending_sample_count_{0};
  size_t hour_flash_slot_count_{0};
  bool history_enabled{true};
  bool clear_requested_{false};
  bool retention_refresh_requested_{false};
  bool flush_requested_{false};
  bool has_current_day_{false};
  uint32_t active_date_key_{0};
  EnergyHistoryValues current_values_{};
  bool has_last_hour_sample_{false};
  bool mark_boot_recovery_{true};
  bool stale_shutdown_marker_{false};
  bool fail_hour_writes{false};
  uint32_t last_hour_sample_date_key_{0};
  EnergyHistoryValues last_hour_sample_values_{};
  EnergyHistoryHourDayRecord hour_flash_record_buffer_{};
  uint32_t next_hour_sequence_{0};
  uint32_t archive_clear_generation_{0};
  std::string csrf_token_{"test-secret"};
  uint32_t next_sequence_{0};
  uint32_t record_count_{0};
  uint32_t stored_day_count_{0};
  uint32_t oldest_date_key_{0};
  uint32_t newest_date_key_{0};
  uint32_t newest_closed_day_{0};
  bool archive_source_index_valid_{true};
  uint32_t last_write_timestamp_s_{0};
  size_t flash_total_bytes_{256};
  size_t flash_slot_count_{4};
  esp_partition_t flash{
      std::vector<uint8_t>(OpenQuattFlashLayout::BOILER_COST_HISTORY_END_OFFSET, 0xFFU), &mutex, {}, {}};
  const esp_partition_t* flash_partition_{&flash};
  std::function<void()> while_import_writes;

  OpenQuattEnergyHistory() {
    flash.size = flash.bytes.size();
    for (size_t index = 0; index < daily_counters_.size(); ++index) {
      daily_counters_[index] = &sensor_states[index];
    }
    setup_daily_counters_();
    flash.after_write = [this](const void* data) {
      EnergyHistoryRecord record{};
      std::memcpy(&record, data, sizeof(record));
      assert(record_crc_(record) == record.crc32);
      day_writes.push_back({record.date_key, record.values.electrical_input_wh, (record.flags & FLAG_PARTIAL) != 0});
      if (mutex.owner_http && while_import_writes) {
        std::exchange(while_import_writes, {})();
      }
    };
    flash.after_erase = [this](size_t length) {
      if (length == flash_total_bytes_) {
        ++clears;
      }
    };
  }

  std::string import_days(const char* records, const std::string& token = "") {
    mutex.http_context = true;
    uint32_t generation = 0;
    const auto effective_token = token.empty() ? csrf_token_ + "." + std::to_string(archive_clear_generation_) : token;
    assert(parse_import_csrf_token(effective_token, &generation));
    const auto result = import_history_records(records, generation);
    mutex.http_context = false;
    return result;
  }

  void run_main(const std::function<void()>& step) {
    assert(mutex.http_context);
    mutex.http_context = false;
    step();
    mutex.http_context = true;
  }

  State* state_() { return &state; }
  const State* state_() const { return &state; }
  bool runtime_storage_ready() const { return true; }
  bool enabled_() const { return history_enabled; }
  bool is_partition_ready_() const { return true; }
  bool read_hour_day_record_(uint32_t, EnergyHistoryHourDayRecord*) const { return false; }
  bool read_hour_costs_(uint32_t, const EnergyHistoryHourDayRecord&, HourlyCosts*) { return false; }
  bool hour_day_record_valid_(const EnergyHistoryHourDayRecord&) const { return false; }
  uint32_t recovered_hour_mask_(const EnergyHistoryHourDayRecord&) const { return 0; }

  bool time_is_valid_() const { return true; }
  uint64_t current_time_ms_() const { return 1000U; }
  bool is_hour_partition_ready_() const { return false; }
  size_t max_hour_flash_total_bytes_() const { return 0; }
  bool write_hour_day_import_record_locked_(uint32_t, uint32_t, const EnergyHistoryValues*, bool) { return false; }

  bool write_hour_day_record_(uint32_t date, bool partial) {
    assert(mutex.acquired);
    if (fail_hour_writes) {
      return false;
    }
    for (const auto& row : state.hour_records) {
      if (row.valid && row.date_key == date) {
        hour_writes.push_back({date, row.hour, row.values.electrical_input_wh, partial});
      }
    }
    return true;
  }

  void configure_hour_flash_window_() {
    assert(mutex.acquired);
    ++refreshes;
  }
  void scan_hour_archive_() { assert(mutex.acquired); }

  EnergyHistoryRecord flash_day(uint32_t slot_index) const {
    EnergyHistoryRecord record{};
    std::memcpy(&record, flash.bytes.data() + slot_index * FLASH_SLOT_SIZE, sizeof(record));
    assert(record_valid_(record));
    return record;
  }

  void capture(int day, int hour, float electricity, float boiler_heat = 0.0f) {
    const bool next_day = day != clock.sample.day_of_month;
    clock.sample.day_of_month = day;
    clock.sample.hour = hour;
    if (next_day) {
      for (auto& counter : sensor_states) {
        counter.publish(0.0f);
      }
    }
    const std::array<float, DAILY_COUNTER_COUNT> values{
        electricity, electricity, 0, 2 * electricity, 0, boiler_heat, 2 * electricity + boiler_heat};
    for (size_t index = 0; index < values.size(); ++index) {
      sensor_states[index].publish(values[index]);
    }
    capture_day_totals();
  }

  EnergyHistoryHourRecord hour(uint32_t date, uint8_t hour) const {
    for (const auto& row : state.hour_records) {
      if (row.valid && row.date_key == date && row.hour == hour) {
        return row;
      }
    }
    assert(false);
    return {};
  }
};

// COMPONENT_DEFINITIONS

bool consume_test_shutdown_marker() {
  bool stale_marker;
  return consume_clean_shutdown_marker(stale_marker);
}

void verify_boiler_history() {
  OpenQuattEnergyHistory history;
  history.boiler_storage_ = &history.boiler_journal;
  {
    const HourStateLock lock(history.hour_state_mutex_, 0);
    assert(lock && history.load_boiler_archive_());
  }
  assert(history.import_days("day|20261111|900|3600|8790").find("\"written\":1") != std::string::npos);
  assert(history.import_days("day|20261112|600|3200|0").find("\"written\":1") != std::string::npos);
  {
    const HourStateLock lock(history.hour_state_mutex_, 0);
    assert(lock && history.write_record_(20261113, {600, 600, 0, 2000, 0, 3210, 5210}, true));
  }
  history.mutex.http_context = true;
  assert(history.backfill_history_rates("0|20261111", "270", 0).find("\"written\":1") != std::string::npos);
  history.mutex.http_context = false;
  const auto before = history.flash.bytes;
  const auto result = history.import_days(
      "boilerprice|0|20261111|1517\nboilerprice|1|20261112|1517\n"
      "boilerprice|2|20261113|1517\nboilerprice|9|20261111|1517\n"
      "boilerprice|0|20261114|1517");
  assert(result.find("\"boiler_written\":1") != std::string::npos);
  assert(result.find("\"skipped\":3") != std::string::npos && result.find("\"invalid\":1") != std::string::npos);
  assert(std::equal(before.begin(), before.begin() + 256, history.flash.bytes.begin()));
  assert(history.import_days("boilerprice|0|20261111|1517").find("\"duplicates\":1") != std::string::npos);
  assert(history.import_days("boilerprice|0|20261111|1000").find("\"boiler_conflicts\":1") != std::string::npos);
  assert(history.import_days("boilerprice|0|20261111|2147484000").find("\"boiler_conflicts\":1") != std::string::npos);
  history.boiler_cost_mode_ = 2;
  const auto archived = history.flash.bytes;
  assert(history.import_days("boilerprice|0|20261111|2147484000").find("\"boiler_source_conflicts\":1") !=
         std::string::npos);
  const auto overlap = history.import_days("boilercost|20261111|8790|2147484000\nboilercost|20261111|8790|1517");
  assert(overlap.find("\"boiler_source_conflicts\":1") != std::string::npos);
  assert(overlap.find("\"duplicates\":1") != std::string::npos);
  assert(overlap.find("\"boiler_written\":0") != std::string::npos);
  assert(history.flash.bytes == archived);

  OpenQuattEnergyHistory restarted;
  restarted.flash.bytes = history.flash.bytes;
  restarted.boiler_storage_ = &restarted.boiler_journal;
  restarted.boiler_cost_mode_ = 2;  // A new installation setting never reinterprets an old estimate.
  {
    const HourStateLock lock(restarted.hour_state_mutex_, 0);
    assert(lock && restarted.load_boiler_archive_());
    const auto snapshot = restarted.boiler_archive_view_locked_();
    assert(snapshot.count == 1 && snapshot.oldest == 20261111);
  }
  const BoilerCostDay original{20261111, 8790, 1517};
  restarted.mutex.http_context = true;
  BoilerCostDay copy{};
  assert(restarted.copy_boiler_day_(0, 0, copy) && copy == original);
  restarted.mutex.http_context = false;
  assert(restarted.import_days("boilercost|20261111|8790|1517").find("\"duplicates\":1") != std::string::npos);
  assert(restarted.import_days("boilercost|20261111|8790|2147484000").find("\"boiler_source_conflicts\":1") !=
         std::string::npos);
  assert(restarted.import_days("boilercost|20261112|1200|2147484000").find("\"boiler_written\":1") !=
         std::string::npos);
  restarted.clear_history();
  assert(restarted.boiler_storage_->count() == 0);
  assert(restarted.import_days("boilercost|20261111|8790|1517", "test-secret.0").find("archive_cleared") !=
         std::string::npos);
  assert(restarted.import_days("boilercost|20261111|8790|1517").find("\"boiler_written\":1") != std::string::npos);
}

FixedTariffRates configured_rates;

void enable_fixed_tariffs(OpenQuattEnergyHistory& history, bool clean_boot = true) {
  history.fixed_tariff_reader_ = +[] { return configured_rates; };
  history.mark_boot_recovery_ = !clean_boot;
  history.restore_day_tariff_(clean_boot);
  history.boiler_storage_ = &history.boiler_journal;
  const HourStateLock lock(history.hour_state_mutex_, 0);
  assert(lock && history.load_boiler_archive_());
  assert(history.scan_archive_());
}

void sample_on(OpenQuattEnergyHistory& history, int day, int hour, uint32_t elapsed_s, float input = 0.0f,
               float heat = 0.0f, int32_t wall_step_s = 0) {
  simulated_uptime_ms = 1000U * elapsed_s;
  history.clock.sample.timestamp = 1794600000 + elapsed_s + wall_step_s;
  history.capture(day, hour, input, heat);
}

void start_fixed_tariff_day(OpenQuattEnergyHistory& history) {
  sample_on(history, 13, 23, 100);
  sample_on(history, 14, 0, 130);
}

CostValue stored_electricity_cost(OpenQuattEnergyHistory& history, uint32_t date, DailyCosts* rates = nullptr) {
  const HourStateLock lock(history.hour_state_mutex_, 0);
  for (uint32_t count = history.next_sequence_; count > 0; --count) {
    const auto slot = (count - 1) % history.flash_slot_count_;
    OpenQuattEnergyHistory::EnergyHistoryRecord record{};
    if (history.read_record_(slot, &record) && history.record_valid_(record) && record.sequence == count - 1 &&
        record.date_key == date)
      return history.read_day_costs_(slot, record, rates);
  }
  return {};
}

void verify_automatic_tariff_close() {
  saved_tariff = {};
  configured_rates = {280, 1517};
  OpenQuattEnergyHistory history;
  enable_fixed_tariffs(history);
  start_fixed_tariff_day(history);
  assert(saved_tariff.date == 20261114 && saved_tariff.rates.electricity == 280 && saved_tariff.rates.gas == 1517);
  assert(stored_electricity_cost(history, 20261113).milli == UNKNOWN_COST);

  // Edits before the end of day leave the current snapshot intact.
  configured_rates = {390, 1810};
  sample_on(history, 14, 23, 86500, 10.0f, 8.79f);
  assert(history.force_flush());
  assert(stored_electricity_cost(history, 20261114).milli == UNKNOWN_COST);

  // The queued midnight sample owns its settings even if an HTTP import delays the write.
  history.mutex.held_by_http = true;
  sample_on(history, 15, 0, 86530);
  configured_rates = {550, 1960};
  history.mutex.held_by_http = false;
  history.loop();
  assert(saved_tariff.date == 20261115 && saved_tariff.rates.electricity == 390);
  DailyCosts fixed{};
  const auto electricity = stored_electricity_cost(history, 20261114, &fixed);
  assert(electricity.estimated && electricity.milli == 2800 && fixed.electricity == 280);
  assert(history.boiler_storage_->count() == 1);
  assert((history.boiler_storage_->row(0) == BoilerCostDay{20261114, 8790, 1517}));
  const auto copy = history.flash.bytes;
  history.mutex.http_context = true;
  assert(history.backfill_history_rates("2|20261114", "900", 0).find("\"skipped\":1") != std::string::npos);
  history.mutex.http_context = false;
  assert(copy == history.flash.bytes);

  // Reboot with a newer configured rate, then close using the persisted day-rate.
  OpenQuattEnergyHistory restarted;
  restarted.flash.bytes = copy;
  enable_fixed_tariffs(restarted);
  assert(restarted.day_tariff_.date == 20261115 && restarted.day_tariff_.rates.gas == 1810);
  sample_on(restarted, 15, 23, 200, 1.0f, 8.79f);
  sample_on(restarted, 16, 0, 230);
  assert(stored_electricity_cost(restarted, 20261115).milli == 390);
  restarted.clock.sample.day_of_month = 16;
  assert(restarted.import_days("boilercost|20261114|8790|2147484000").find("\"boiler_source_conflicts\":1") !=
         std::string::npos);
  assert((restarted.boiler_storage_->row(1) == BoilerCostDay{20261115, 8790, 1810}));

  // Repeated closure attempts of an already stored day cannot add or replace costs.
  OpenQuattEnergyHistory replayed;
  replayed.flash.bytes = restarted.flash.bytes;
  const auto before_replay = replayed.flash.bytes;
  enable_fixed_tariffs(replayed);
  sample_on(replayed, 15, 23, 300, 30.0f, 20.0f);
  sample_on(replayed, 16, 0, 330);
  assert(replayed.flash.bytes == before_replay && replayed.boiler_storage_->count() == 2);
}

void verify_source_and_missing_tariffs() {
  saved_tariff = {};
  configured_rates = {UNKNOWN_RATE, 1517};
  OpenQuattEnergyHistory gas_only;
  enable_fixed_tariffs(gas_only);
  start_fixed_tariff_day(gas_only);
  sample_on(gas_only, 14, 23, 86500, NAN, 8.79f);
  sample_on(gas_only, 15, 0, 86530);
  assert(stored_electricity_cost(gas_only, 20261114).milli == UNKNOWN_COST);
  assert((gas_only.boiler_storage_->row(0) == BoilerCostDay{20261114, 8790, 1517}));

  configured_rates = {300, 1700};
  saved_tariff = {};
  OpenQuattEnergyHistory ecv;
  ecv.boiler_cost_mode_ = 2;
  enable_fixed_tariffs(ecv);
  start_fixed_tariff_day(ecv);
  sample_on(ecv, 14, 23, 86500, 0.0f, 8.79f);
  sample_on(ecv, 15, 0, 86530);
  assert(stored_electricity_cost(ecv, 20261114).milli == 0);
  assert((ecv.boiler_storage_->row(0) == BoilerCostDay{20261114, 8790, BOILER_ELECTRIC_FLAG | 300U}));

  // A change during the closing day, even after its last sample, invalidates the heat source.
  sample_on(ecv, 15, 23, 172900, 2.0f, 8.79f);
  ecv.set_boiler_cost_mode(1);
  ecv.set_boiler_cost_mode(2);
  assert(saved_tariff.date == 20261115 && saved_tariff.boiler_mode == 0);
  sample_on(ecv, 16, 0, 172930);
  assert(stored_electricity_cost(ecv, 20261115).milli == 600);
  assert(ecv.boiler_storage_->count() == 1);
  assert(ecv.import_days("boilercost|20261115|8790|1500").find("\"boiler_source_conflicts\":1") != std::string::npos);

  OpenQuattEnergyHistory restored;
  restored.boiler_storage_ = &restored.boiler_journal;
  restored.clock.sample.day_of_month = 16;
  {
    const HourStateLock lock(restored.hour_state_mutex_, 0);
    assert(lock && restored.load_boiler_archive_());
  }
  assert(restored.import_days("day|20261114|0|0|0|200|0|8790|8990|2|0").find("\"written\":1") != std::string::npos);
  assert(restored.import_days("boilerprice|0|20261114|1500").find("\"boiler_source_conflicts\":1") !=
         std::string::npos);
  assert(restored.import_days("boilercost|20261114|8790|1500").find("\"boiler_source_conflicts\":1") !=
         std::string::npos);
  assert(restored.import_days("boilercost|20261114|8790|2147483948").find("\"boiler_written\":1") != std::string::npos);
  assert(configured_fixed_rate(0.0f, 10.0f) == UNKNOWN_RATE && configured_fixed_rate(NAN, 10.0f) == UNKNOWN_RATE);
}

void verify_tariff_clock_and_storage_failures() {
  configured_rates = {280, 1500};
  saved_tariff = {};
  {
    OpenQuattEnergyHistory history;
    enable_fixed_tariffs(history);
    start_fixed_tariff_day(history);
    sample_on(history, 14, 23, 86500, 1.0f, 8.79f);
    sample_on(history, 15, 0, 86501, 0, 0, 7200);
    assert(stored_electricity_cost(history, 20261114).milli == UNKNOWN_COST && history.boiler_storage_->count() == 0);
    assert(saved_tariff.date == 20261114);
    sample_on(history, 14, 23, 86530, 2.0f, 17.58f);
    assert(history.active_date_key_ == 20261114 && history.day_writes.size() == 2);
    sample_on(history, 15, 0, 86560);
    assert(history.active_date_key_ == 20261115 && history.day_writes.size() == 3);
    assert(!history.day_writes.back().partial && stored_electricity_cost(history, 20261114).milli == UNKNOWN_COST);
    assert(saved_tariff.date == 20261115);
  }
  saved_tariff = {};
  {
    OpenQuattEnergyHistory history;
    enable_fixed_tariffs(history);
    fail_tariff_commit = true;
    start_fixed_tariff_day(history);
    assert(saved_tariff.date == 0);
    fail_tariff_commit = false;
    sample_on(history, 14, 23, 86500, 1.0f, 8.79f);
    sample_on(history, 15, 0, 86530);
    assert(stored_electricity_cost(history, 20261114).milli == UNKNOWN_COST && history.boiler_storage_->count() == 0);
  }
  for (bool fail_day : {true, false}) {
    saved_tariff = {};
    OpenQuattEnergyHistory history;
    enable_fixed_tariffs(history);
    start_fixed_tariff_day(history);
    sample_on(history, 14, 23, 86500, 1.0f, 8.79f);
    history.flash.fail_writes = fail_day;
    history.flash.fail_boiler_writes = !fail_day;
    sample_on(history, 15, 0, 86530);
    assert(history.boiler_storage_->count() == 0);
    assert(stored_electricity_cost(history, 20261114).milli == (fail_day ? UNKNOWN_COST : 280));
  }
  assert(energy_history_is_next_day(20240229, 20240301));
  assert(energy_history_is_next_day(20261231, 20270101));
  assert(!energy_history_is_next_day(20260328, 20260330));
}

void verify_queued_boiler_and_power_loss() {
  saved_tariff = {};
  configured_rates = {280, 1500};
  OpenQuattEnergyHistory history;
  enable_fixed_tariffs(history);
  sample_on(history, 13, 23, 100);
  history.mutex.held_by_http = true;
  sample_on(history, 14, 0, 130);
  history.set_boiler_cost_mode(2);
  history.set_boiler_cost_mode(1);
  history.mutex.held_by_http = false;
  history.loop();
  assert(saved_tariff.date == 20261114 && saved_tariff.boiler_mode == 0);
  sample_on(history, 14, 23, 86500, 1.0f, 8.79f);
  sample_on(history, 15, 0, 86530);
  assert(stored_electricity_cost(history, 20261114).milli == 280 && history.boiler_storage_->count() == 0);

  // The committed snapshot may be stale if a power cut prevents storing a source change.
  fail_tariff_commit = true;
  history.set_boiler_cost_mode(2);
  history.set_boiler_cost_mode(1);
  assert(!history.day_tariff_durable_ && saved_tariff.boiler_mode == 1);
  OpenQuattEnergyHistory powered_on;
  powered_on.flash.bytes = history.flash.bytes;
  fail_tariff_commit = false;
  enable_fixed_tariffs(powered_on, false);
  assert(powered_on.day_tariff_.date == 20261115 && powered_on.day_tariff_.boiler_mode == 0);
  sample_on(powered_on, 15, 23, 200, 1.0f, 8.79f);
  sample_on(powered_on, 16, 0, 230);
  assert(stored_electricity_cost(powered_on, 20261115).milli == UNKNOWN_COST);
  assert(powered_on.boiler_storage_->count() == 0);
  assert(saved_tariff.date == 20261116 && saved_tariff.boiler_mode == 1);
}

void verify_torn_daily_writes() {
  configured_rates = {280, 1500};
  for (const size_t committed_bytes : {16U, 52U, 64U}) {
    saved_tariff = {};
    OpenQuattEnergyHistory history;
    enable_fixed_tariffs(history);
    start_fixed_tariff_day(history);
    sample_on(history, 14, 23, 86500, 10.0f, 8.79f);
    history.flash.partial_daily_write_bytes = committed_bytes;
    sample_on(history, 15, 0, 86530);
    assert(stored_electricity_cost(history, 20261114).milli == (committed_bytes >= 52U ? 2800 : UNKNOWN_COST));
    assert(history.boiler_storage_->count() == (committed_bytes >= 52U ? 1U : 0U));

    OpenQuattEnergyHistory restarted;
    restarted.flash.bytes = history.flash.bytes;
    enable_fixed_tariffs(restarted);
    sample_on(restarted, 15, 23, 200, 2.0f, 8.79f);
    sample_on(restarted, 16, 0, 230);
    assert(stored_electricity_cost(restarted, 20261115).milli == 560);
    assert(restarted.next_sequence_ == 3);  // A torn, occupied slot cannot be programmed twice.
  }
}

void verify_pre_tariff_marker_and_clock_rebase() {
  saved_tariff = FixedDayTariff{20261115, {280, 1500}, 1};
  has_shutdown_marker = true;
  nvs_shutdown_version = CLEAN_SHUTDOWN_VERSION;
  bool stale = true, tariff_clean = true;
  assert(consume_clean_shutdown_marker(stale, &tariff_clean) && !tariff_clean && !stale);
  OpenQuattEnergyHistory upgraded;
  upgraded.restore_day_tariff_(tariff_clean);
  assert(upgraded.day_tariff_.date == 20261115 && upgraded.day_tariff_.rates.electricity == UNKNOWN_RATE);
  assert(save_clean_shutdown_marker(true));
  assert(consume_clean_shutdown_marker(stale, &tariff_clean) && tariff_clean && !stale);

  saved_tariff = {};
  configured_rates = {280, 1500};
  OpenQuattEnergyHistory history;
  enable_fixed_tariffs(history);
  sample_on(history, 20, 23, 100);
  sample_on(history, 21, 0, 130);  // Wrong clock was stable long enough to pin a future date.
  assert(saved_tariff.date == 20261121);
  sample_on(history, 14, 23, 200, 1.0f, 8.79f);
  assert(saved_tariff.date == 20261114 && saved_tariff.rates.electricity == UNKNOWN_RATE);
  sample_on(history, 15, 0, 230);
  assert(saved_tariff.date == 20261115 && saved_tariff.rates.electricity == 280);
  sample_on(history, 15, 23, 86600, 1.0f, 8.79f);
  sample_on(history, 16, 0, 86630);
  assert(stored_electricity_cost(history, 20261115).milli == 280);

  assert(history.import_days("day|20261112|100|100|0|200|0|8790|8990|3|1").find("\"written\":1") != std::string::npos);
  const auto date = history.day_writes.back();
  assert(date.date == 20261112 && date.partial);
  history.mutex.http_context = true;
  const auto request = std::to_string(history.next_sequence_ - 1) + "|20261112";
  assert(history.backfill_history_rates(request, "280", 0).find("\"skipped\":1") != std::string::npos);
  history.mutex.http_context = false;

  history.flash.fail_reads = true;
  history.archive_source_index_valid_ = false;
  has_shutdown_marker = false;
  history.on_shutdown();
  assert(!has_shutdown_marker);
  history.flash.fail_reads = false;
  assert(history.force_flush());
  assert(history.archive_source_index_valid_);

  const auto preserved = history.flash.bytes;
  history.archive_source_index_valid_ = false;
  history.flash.fail_reads = true;
  assert(history.import_days("day|20261109|100|100|0").find("\"skipped\":1") != std::string::npos);
  assert(history.flash.bytes == preserved);
  history.flash.fail_reads = false;

  saved_tariff = FixedDayTariff{20261121, {280, 1500}, 1};
  OpenQuattEnergyHistory rebooted;
  enable_fixed_tariffs(rebooted, false);
  sample_on(rebooted, 14, 23, 86500, 1.0f, 8.79f);
  assert(saved_tariff.date == 20261114 && saved_tariff.rates.electricity == UNKNOWN_RATE);
  sample_on(rebooted, 15, 0, 86530);
  assert(saved_tariff.date == 20261115 && saved_tariff.rates.electricity == 280);
}

int main() {
  verify_automatic_tariff_close();
  verify_source_and_missing_tariffs();
  verify_tariff_clock_and_storage_failures();
  verify_queued_boiler_and_power_loss();
  verify_torn_daily_writes();
  verify_pre_tariff_marker_and_clock_rebase();
  constexpr uint32_t day = 20261114U;
  verify_boiler_history();
  {
    OpenQuattEnergyHistory history;
    history.clock.sample.day_of_month = 15;
    assert(history.import_days("day|20261114|10000|35000|0").find("\"written\":1") != std::string::npos);
    assert(history.import_days("fixedprice|20261114|9000|0").find("\"fixed_skipped\":1") != std::string::npos);
    assert(history.import_days("fixedprice|20261114|10000|0").find("\"fixed_written\":1") != std::string::npos);
    const auto fixed = history.flash.bytes;
    assert(history.import_days("fixedprice|20261114|10000|400").find("\"fixed_skipped\":1") != std::string::npos);
    assert(history.flash.bytes == fixed);
    OpenQuattEnergyHistory restarted;
    restarted.flash.bytes = fixed;
    const HourStateLock lock(restarted.hour_state_mutex_, 0);
    assert(lock);
    OpenQuattEnergyHistory::EnergyHistoryRecord record{};
    assert(restarted.read_record_(0, &record));
    DailyCosts rates{};
    const auto cost = restarted.read_day_costs_(0, record, &rates);
    assert(cost.milli == 0 && cost.estimated && rates.electricity == 0);
  }
  {
    OpenQuattEnergyHistory history;
    history.clock.sample.day_of_month = 15;
    assert(history.import_days("day|20261114|10000|35000|8790").find("\"written\":1") != std::string::npos);
    history.mutex.http_context = true;
    const auto base = history.flash.bytes;
    constexpr char target[] = "0|20261114";
    constexpr char success[] = R"({"ok":true,"written":1,"skipped":0,"failed":0})";
    constexpr char failure[] = R"({"ok":true,"written":0,"skipped":0,"failed":1})";
    constexpr char skipped[] = R"({"ok":true,"written":0,"skipped":1,"failed":0})";
    history.flash.fail_writes = true;
    assert(history.backfill_history_rates(target, "280", 0) == failure);
    assert(history.flash.bytes == base);
    history.flash.fail_writes = false;
    // Simulate the programmed prefix of an interrupted write and retry it.
    int32_t tariff = 280;
    const auto offset = sizeof(OpenQuattEnergyHistory::EnergyHistoryRecord);
    std::memcpy(history.flash.bytes.data() + offset, &tariff, sizeof(tariff));
    {
      const HourStateLock lock(history.hour_state_mutex_);
      OpenQuattEnergyHistory::EnergyHistoryRecord record{};
      assert(history.read_record_(0, &record));
      assert(history.read_day_costs_(0, record).milli == UNKNOWN_COST);
    }
    assert(history.backfill_history_rates(target, "280", 0) == success);
    assert(std::equal(base.begin(), base.begin() + offset, history.flash.bytes.begin()));
    assert(history.backfill_history_rates(target, "999", 0) == skipped);
    {
      const HourStateLock lock(history.hour_state_mutex_);
      OpenQuattEnergyHistory::EnergyHistoryRecord record{};
      assert(history.read_record_(0, &record) && history.record_valid_(record));
      const auto costs = history.read_day_costs_(0, record);
      assert(costs.estimated && costs.milli == 2800);
    }
    assert(history.backfill_history_rates(target, "280", 1) == failure);
  }

  {
    OpenQuattEnergyHistory history;
    history.capture(14, 17, 0.1f);
    history.mutex.held_by_http = true;
    history.capture(14, 17, 0.13f);
    history.capture(14, 18, 0.15f);
    history.loop();
    assert(history.pending_sample_count_ == 2);
    assert(history.hour(day, 17).values.electrical_input_wh == 100);
    assert(!history.mutex.acquired);
    history.mutex.held_by_http = false;
    history.loop();
    assert(history.pending_sample_count_ == 0);
    assert(history.hour(day, 17).values.electrical_input_wh == 130);
    const auto after_boundary = history.hour(day, 18);
    assert(after_boundary.values.electrical_input_wh == 20 && !after_boundary.includes_recovered_energy);
    history.loop();
    assert(history.hour(day, 18).values.electrical_input_wh == 20);
  }

  {
    OpenQuattEnergyHistory history;
    history.capture(14, 23, 0.5f);
    history.clock.sample.day_of_month = 15;
    history.clock.sample.hour = 0;
    history.capture_day_totals();
    assert(history.active_date_key_ == day && history.day_writes.empty());

    // A capture that sees a mix of yesterday's and reset counters must also wait.
    for (size_t index = 0; index + 1 < history.sensor_states.size(); ++index) {
      history.sensor_states[index].publish(0.0f);
    }
    history.capture_day_totals();
    assert(history.active_date_key_ == day && history.day_writes.empty());

    history.sensor_states.back().publish(0.0f);
    history.capture_day_totals();
    assert(history.day_writes.size() == 1 && history.day_writes[0].wh == 500);
    assert(history.hour(day + 1, 0).values.electrical_input_wh == 0);
    history.capture(15, 0, 0.012f);
    assert(history.hour(day + 1, 0).values.electrical_input_wh == 12);
  }

  {
    OpenQuattEnergyHistory history;
    history.capture(14, 23, 0.5f);
    history.mutex.held_by_http = true;
    history.capture(14, 23, 0.56f);
    history.capture(15, 0, 0.012f);
    history.loop();
    assert(history.day_writes.empty() && history.hour_writes.empty());
    history.mutex.held_by_http = false;
    history.loop();
    assert(history.day_writes.size() == 1 && history.hour_writes.size() == 1);
    assert(history.day_writes[0].date == day && history.day_writes[0].wh == 560 && !history.day_writes[0].partial);
    assert(history.hour_writes[0].date == day && history.hour_writes[0].hour == 23 && history.hour_writes[0].wh == 560);
    const auto midnight = history.hour(day + 1, 0);
    assert(midnight.values.electrical_input_wh == 12 && !midnight.includes_recovered_energy);
    history.capture(15, 0, 0.022f);
    assert(history.hour(day + 1, 0).values.electrical_input_wh == 22);
    assert(history.day_writes.size() == 1);
  }

  {
    OpenQuattEnergyHistory history;
    history.capture(14, 23, 0.5f);
    history.mutex.held_by_http = true;
    history.capture(14, 23, 0.56f);
    history.capture(15, 0, 0.012f);
    history.history_enabled = false;
    history.mutex.held_by_http = false;
    history.loop();
    assert(history.pending_sample_count_ == 2 && history.active_date_key_ == day);
    assert(history.day_writes.empty());
    history.refresh_hourly_retention();
    assert(history.refreshes == 1 && history.pending_sample_count_ == 2);
    history.history_enabled = true;
    history.capture(15, 0, 0.022f);
    assert(history.day_writes.size() == 1 && history.day_writes[0].date == day && history.day_writes[0].wh == 560);
    assert(history.hour(day + 1, 0).values.electrical_input_wh == 22);
  }

  {
    OpenQuattEnergyHistory history;
    history.capture(14, 18, 0.05f);
    history.mutex.held_by_http = true;
    history.capture(14, 18, 0.057f);
    history.refresh_hourly_retention();
    assert(!history.force_flush());
    history.on_shutdown();
    assert(history.refreshes == 0 && history.day_writes.empty());
    assert(!consume_test_shutdown_marker());
    history.mutex.held_by_http = false;
    history.loop();
    assert(history.refreshes == 1 && history.day_writes.size() == 1);
    assert(history.day_writes[0].wh == 57 && history.day_writes[0].partial);
    history.loop();
    assert(history.refreshes == 1 && history.day_writes.size() == 1);

    history.mutex.held_by_http = true;
    history.capture(14, 18, 0.065f);
    assert(!history.force_flush());
    history.clear_history();
    assert(history.pending_sample_count_ == 0 && history.clears == 0);
    history.mutex.held_by_http = false;
    history.loop();
    assert(history.clears == 1 && !history.has_current_day_ && history.day_writes.size() == 1);
  }

  {
    OpenQuattEnergyHistory before_ota;
    before_ota.capture(14, 17, 0.050f);
    before_ota.mutex.held_by_http = true;
    before_ota.capture(14, 17, 0.057f);
    before_ota.mutex.release_during_shutdown_wait = true;
    before_ota.on_shutdown();
    assert(before_ota.pending_sample_count_ == 0);
    assert(before_ota.day_writes.size() == 1 && before_ota.day_writes[0].wh == 57);
    assert(before_ota.hour_writes.size() == 1 && before_ota.hour_writes[0].wh == 57);

    OpenQuattEnergyHistory after_ota;
    after_ota.mark_boot_recovery_ = !consume_test_shutdown_marker();
    after_ota.capture(14, 18, 0.065f);
    assert(after_ota.hour(day, 18).values.electrical_input_wh == 65);
    assert(!after_ota.hour(day, 18).includes_recovered_energy);
    assert(!consume_test_shutdown_marker());  // The handoff is single use.

    before_ota.mutex.release_during_shutdown_wait = false;
    before_ota.on_shutdown();
    reset_reason = ESP_RST_POWERON;
    OpenQuattEnergyHistory after_power_cut;
    after_power_cut.mark_boot_recovery_ = !consume_test_shutdown_marker();
    after_power_cut.capture(14, 18, 0.065f);
    assert(after_power_cut.hour(day, 18).includes_recovered_energy);
    reset_reason = ESP_RST_SW;
    assert(!consume_test_shutdown_marker());
  }

  {
    OpenQuattEnergyHistory history;
    history.capture(14, 17, 0.050f);
    nvs_readonly_failure = true;
    history.on_shutdown();
    assert(!has_shutdown_marker);
    nvs_readonly_failure = false;
    history.on_shutdown();
    assert(has_shutdown_marker);
    nvs_readonly_failure = true;
    assert(!consume_clean_shutdown_marker(history.stale_shutdown_marker_));
    assert(history.stale_shutdown_marker_);
    nvs_readonly_failure = false;
    history.mutex.held_by_http = true;
    history.on_shutdown();
    assert(!history.stale_shutdown_marker_ && !has_shutdown_marker);
  }

  for (const bool fail_day_write : {false, true}) {
    OpenQuattEnergyHistory history;
    history.capture(14, 17, 0.050f);
    history.flash.fail_writes = fail_day_write;
    history.fail_hour_writes = !fail_day_write;
    history.on_shutdown();
    assert(!consume_test_shutdown_marker());
  }

  {
    OpenQuattEnergyHistory history;
    history.capture(14, 23, 0.56f);
    history.while_import_writes = [&] {
      history.run_main([&] { history.capture(15, 0, 0.012f); });
      assert(history.pending_sample_count_ == 1 && history.active_date_key_ == day);
      history.mutex.before_http_take = [&] { history.run_main([&] { history.loop(); }); };
    };
    const auto result = history.import_days("day|20261113|300|550|0\nday|20261114|999|999|0\nday|20261112|200|350|0\n");
    assert(result.find(R"("written":2)") != std::string::npos);
    assert(result.find(R"("duplicates":1)") != std::string::npos);
    assert(history.record_count_ == 3 && history.next_sequence_ == 3);
    assert(history.flash_day(0).sequence == 0 && history.flash_day(0).date_key == day - 1);
    assert(history.flash_day(1).sequence == 1 && history.flash_day(1).date_key == day);
    assert(history.flash_day(1).values.electrical_input_wh == 560);
    assert(history.flash_day(2).sequence == 2 && history.flash_day(2).date_key == day - 2);
    assert(history.hour(day + 1, 0).values.electrical_input_wh == 12);
  }

  for (const char* input : {"day|20261113|300|550|0\n", "day|20261113|300|550|0\nday|20261112|200|350|0\n"}) {
    OpenQuattEnergyHistory history;
    history.while_import_writes = [&] {
      history.run_main([&] { history.clear_history(); });
      assert(history.clear_requested_ && history.clears == 0);
      history.mutex.before_http_take = [&] { history.run_main([&] { history.loop(); }); };
    };
    assert(history.import_days(input) == R"({"ok":false,"error":"archive_cleared"})");
    assert(history.clears == 1 && history.record_count_ == 0 && history.next_sequence_ == 0);
    assert(std::all_of(history.flash.bytes.begin(), history.flash.bytes.end(), [](uint8_t b) { return b == 0xFFU; }));
    assert(history.import_days("day|20261113|300|550|0\n").find(R"("written":1)") != std::string::npos);
    assert(history.flash_day(0).sequence == 0 && history.flash_day(0).date_key == day - 1);
  }

  {
    OpenQuattEnergyHistory history;
    const std::string old_token = "test-secret.0";
    const char* first = "day|20261113|300|550|0\n";
    const char* second = "day|20261112|200|350|0\n";
    uint32_t generation = 0;
    assert(!history.parse_import_csrf_token("wrong-secret.0", &generation));
    assert(!history.parse_import_csrf_token("test-secret", &generation));
    assert(!history.parse_import_csrf_token("test-secret.bad", &generation));
    assert(history.import_days(first, old_token).find(R"("written":1)") != std::string::npos);
    history.clear_history();
    assert(history.import_days(second, old_token) == R"({"ok":false,"error":"archive_cleared"})");
    assert(history.record_count_ == 0 && history.next_sequence_ == 0);
    assert(history.import_days(second, "test-secret.1").find(R"("written":1)") != std::string::npos);
    assert(history.flash_day(0).date_key == day - 2);
  }
}
