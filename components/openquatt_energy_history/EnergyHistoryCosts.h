#pragma once

#include <cstddef>
#include <cstdint>

namespace esphome::openquatt_energy_history {

constexpr int16_t UNKNOWN_RATE = INT16_MIN;
constexpr int16_t MIXED_RATE = INT16_MAX;
constexpr int32_t UNKNOWN_COST = INT32_MIN;
constexpr uint32_t UNKNOWN_COST_WH = UINT32_MAX;
constexpr uint16_t COST_SERIES_VERSION = 1;
constexpr size_t COST_QUARTERS = 100;

struct CostValue {
  int32_t milli{UNKNOWN_COST};
  bool partial{false};
  bool estimated{false};
};

struct DailyCosts {
  int32_t electricity, reserved;
  uint32_t checksum;
};

// Cost extension inside the existing flash slot. Reserved fields keep the trial layout readable.
struct HourlyCosts {
  uint32_t first_epoch;
  uint16_t version;
  int16_t reserved_rate;
  uint32_t partial_electricity, reserved_partial;
  int16_t electricity_rates[COST_QUARTERS];
  int16_t electricity_costs[24], reserved_costs[24];
  uint32_t checksum;
};
static_assert(sizeof(DailyCosts) == 12);
static_assert(sizeof(HourlyCosts) == 316);

inline uint32_t cost_checksum(uint32_t base_crc, const void* data, size_t size) {
  auto* bytes = static_cast<const uint8_t*>(data);
  uint32_t hash = 2166136261U ^ 0x31545343U ^ base_crc;
  for (size_t i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * 16777619U;
  return hash;
}

// The same 12 bytes can hold fixed tariffs instead of accumulated amounts.
constexpr uint32_t FIXED_HISTORY_TAG = 0x46495844U;

inline bool fixed_history_rate_valid(int32_t rate) { return rate == UNKNOWN_RATE || (rate >= 0 && rate < MIXED_RATE); }

inline uint32_t fixed_history_checksum(uint32_t base_crc, const DailyCosts& rates) {
  return cost_checksum(base_crc ^ FIXED_HISTORY_TAG, &rates, offsetof(DailyCosts, checksum));
}

inline bool fixed_history_rates_valid(uint32_t base_crc, const DailyCosts& rates) {
  return fixed_history_rate_valid(rates.electricity) && fixed_history_rate_valid(rates.reserved) &&
         (rates.electricity != UNKNOWN_RATE || rates.reserved != UNKNOWN_RATE) &&
         rates.checksum == fixed_history_checksum(base_crc, rates);
}

inline CostValue estimate_fixed_history_cost(uint32_t wh, int32_t rate, uint32_t wh_per_unit, bool partial) {
  if (rate == UNKNOWN_RATE || wh == UNKNOWN_COST_WH) return {};
  const uint64_t milli = (static_cast<uint64_t>(wh) * rate + wh_per_unit / 2U) / wh_per_unit;
  if (milli > INT32_MAX / 2) return {UNKNOWN_COST, true};
  return {static_cast<int32_t>(milli), partial, true};
}

inline bool can_program_fixed_history_rates(const DailyCosts& current, const DailyCosts& target) {
  const auto* stored = reinterpret_cast<const uint8_t*>(&current);
  const auto* next = reinterpret_cast<const uint8_t*>(&target);
  for (size_t byte = 0; byte < sizeof(DailyCosts); ++byte) {
    if ((stored[byte] & next[byte]) != next[byte]) return false;
  }
  return true;
}

// Trial amounts reserve the low bit for partial coverage.
inline CostValue unpack_daily_cost(int32_t value) {
  if (value == UNKNOWN_COST) return {};
  const bool partial = (static_cast<uint32_t>(value) & 1U) != 0;
  return {(value - static_cast<int32_t>(partial)) / 2, partial};
}

inline CostValue unpack_hour_cost(const HourlyCosts& record, uint8_t hour) {
  const int16_t milli = record.electricity_costs[hour];
  return {milli == UNKNOWN_RATE ? UNKNOWN_COST : milli, (record.partial_electricity & (1UL << hour)) != 0};
}

}  // namespace esphome::openquatt_energy_history
