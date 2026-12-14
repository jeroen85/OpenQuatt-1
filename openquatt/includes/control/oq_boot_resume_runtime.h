#pragma once

#include "oq_hp_operation.h"

#include "oq_hp_boot_resume.h"
#include "oq_hp_boot_resume_flow.h"
#include "oq_compressor_frequency_runtime.h"
#include "oq_thermal_request_logic.h"
#include "../service/tasks/oq_manual_hp_logic.h"

#if defined(OQ_TOPOLOGY_DUO)
#include "../sources/oq_source_receipt_runtime.h"

namespace oq_boot_resume_runtime {
inline float minimum_flow_lph = NAN;
inline bool (*ota_hold_reader)(uint8_t hp, uint32_t now) = nullptr;
inline bool ota_hold(bool hp1) { return ota_hold_reader != nullptr && ota_hold_reader(hp1 ? 1U : 2U, millis()); }
struct Sources {
  bool permission_valid{false}, permission_on{false}, flow_fresh{false};
  float flow_lph{NAN};
  bool supply_ready{false}, supply_unsafe{false}, stop_requested{false};
  bool inputs_ready{true}, waiting_ot{false};
};
// Installed at boot, called synchronously on the main loop at every write.
// Keep source resolution out of the Modbus guard's dependency graph.
inline Sources (*read_sources)(uint64_t now) = nullptr;
#if OQ_TOPOLOGY_DUO
#define OQ_RESUME_SECONDARY_ID(suffix) id(hp2_##suffix)
#else
#define OQ_RESUME_SECONDARY_ID(suffix) id(hp1_##suffix)
#endif

struct Safety {
  bool abort;
  bool ready;
  bool waiting_ot{false}, inputs_ready{true}, protected_cycle{false};
};

inline Safety capture(bool hp1) {
  const auto& raw = hp1 ? oq_sources::hp1
#if OQ_TOPOLOGY_DUO
                        : oq_sources::hp2;
#else
                        : oq_sources::hp1;
#endif
  const uint64_t now = oq_sources::monotonic_ms();
  constexpr auto fresh_ms = oq_boot_resume::TELEMETRY_FRESH_MS;
  const auto sources = read_sources == nullptr ? Sources{} : read_sources(now);
  const bool permission_valid = sources.permission_valid;
  const bool permission_on = sources.permission_on;
  const unsigned hp = hp1 ? 1U : 2U;
  const bool acquiring = id(oq_incident_manager).boot_resume_pending(hp, millis());
  const bool live = acquiring && id(oq_incident_manager).boot_resume_live(hp);
  const bool waiting_ot = live && sources.waiting_ot;
  const bool flow_fresh = sources.flow_fresh;
  const bool flow_ok = flow_fresh && std::isfinite(minimum_flow_lph) && sources.flow_lph >= minimum_flow_lph;
  const bool identity = hp1 ? id(hp1_odu_generation_detection_complete) &&
                                  !id(hp1_odu_generation_revalidation_required) &&
                                  !id(hp1_runtime_frequency_revalidation_required)
                            : OQ_RESUME_SECONDARY_ID(odu_generation_detection_complete) &&
                                  !OQ_RESUME_SECONDARY_ID(odu_generation_revalidation_required) &&
                                  !OQ_RESUME_SECONDARY_ID(runtime_frequency_revalidation_required);
  const auto& service = hp1 ? id(hp1_odu_defrost) : OQ_RESUME_SECONDARY_ID(odu_defrost);
  const bool measurements =
      raw.water_in.fresh(now, fresh_ms) && raw.water_out.fresh(now, fresh_ms) && raw.outside.fresh(now, fresh_ms);
  const bool cycle_fresh = raw.working_mode.fresh(now, fresh_ms) && raw.compressor_frequency.fresh(now, fresh_ms) &&
                           raw.defrost.fresh(now, fresh_ms) && raw.status_2119.fresh(now, fresh_ms);
  const bool heating_mode = cycle_fresh && raw.working_mode.value == 2.0f;
  const bool protected_cycle = cycle_fresh && (heating_mode || raw.working_mode.value == 4.0f) &&
                               raw.compressor_frequency.value >= 0.0f &&
                               (raw.working_mode.value == 4.0f || raw.defrost.value != 0.0f ||
                                (static_cast<uint16_t>(raw.status_2119.value) & 0x0008U) != 0U ||
                                (raw.status_2108.fresh(now, fresh_ms) &&
                                 (static_cast<uint16_t>(raw.status_2108.value) & 0x0040U) != 0U));
  const bool normal_heating = heating_mode && raw.compressor_frequency.value > 0.5f && !protected_cycle;
  const int level = id(oq_incident_manager).boot_resume_level(hp1 ? 1U : 2U);
  const auto frequency = oq_frequency_runtime::capture();
  const bool level_allowed = frequency.frequency_allowed(hp1, 2, level);
  // ESPHome Switch::publish_state() does not set EntityBase::has_state().
  const bool enabled = id(oq_enabled).state;
  const bool controls = enabled && !sources.stop_requested && !id(oq_commissioning_active) && !oq_manual_hp::owns_control() &&
                        id(oq_control_mode_code) != 5 && id(oq_strategy_active_code) != 1;
  const bool invalid_measurement = (raw.water_in.received && !raw.water_in.valid) ||
                                   (raw.water_out.received && !raw.water_out.valid) ||
                                   (raw.outside.received && !raw.outside.valid);
  const bool explicit_abort =
      !oq_hp_operation::allows(hp1 ? 1U : 2U) || invalid_measurement || !controls || sources.supply_unsafe ||
      id(oq_commissioning_active) || oq_manual_hp::owns_control() || id(oq_control_mode_code) == 5 ||
      id(oq_strategy_active_code) == 1 || (service.loaded() && !service.automatic()) ||
      (protected_cycle && !acquiring) ||
      (permission_valid && !permission_on && !protected_cycle) ||
      id(oq_water_temp_hard_trip_active) || id(oq_lowflow_fault_active) ||
      (flow_fresh && std::isfinite(minimum_flow_lph) && !flow_ok) ||
      (identity && measurements && level > 0 && !level_allowed);
  return {explicit_abort, controls && (protected_cycle || (permission_valid && permission_on) ||
                                       (!permission_valid && waiting_ot)) &&
                              identity && measurements && (normal_heating || protected_cycle) && flow_ok &&
                              level_allowed && sources.supply_ready &&
                              (protected_cycle || !live || sources.inputs_ready || waiting_ot),
          waiting_ot, !protected_cycle && sources.inputs_ready && permission_valid && permission_on, protected_cycle};
}

inline bool regular_request(uint32_t now) {
  const int cm = id(oq_control_mode_code);
  const auto inputs = read_sources == nullptr ? Sources{} : read_sources(oq_sources::monotonic_ms());
  return inputs.inputs_ready && inputs.permission_valid && inputs.permission_on &&
         oq_request::heating_cm_allows_hp(cm) &&
         oq_request::heating_publication.request_current(id(oq_strategy_active_code), cm, now);
}

inline bool hold_pumps(uint32_t now) {
  if (id(oq_lowflow_fault_active) || id(oq_water_temp_hard_trip_active)) return false;
  const auto& manager = id(oq_incident_manager);
  const auto waiting = [&](unsigned hp) {
    return manager.boot_resume_pending(hp, now) && !manager.boot_resume_initialized(hp, now);
  };
  if (waiting(1U)) return true;
#if OQ_TOPOLOGY_DUO
  if (waiting(2U)) return true;
  const bool pending = manager.boot_resume_pending(1U, now) || manager.boot_resume_pending(2U, now);
#else
  const bool pending = manager.boot_resume_pending(1U, now);
#endif
  if (!pending) return false;
  // Hydraulic release does not wait for compressor command confirmation.
  // Never hand the PI a held flow or let CM0/CM1 write its boot output.
  if (!oq_request::heating_cm_allows_hp(id(oq_control_mode_code))) return true;
  const auto sources = read_sources == nullptr ? Sources{} : read_sources(oq_sources::monotonic_ms());
  return !sources.flow_fresh || !oq_defrost::minimum_flow_ready(sources.flow_lph, minimum_flow_lph);
}

// Only the actuator advances the one-shot initialization. The write guard
// checks the same current facts but never adopts a unit or clears a queue.
inline int update(bool hp1, bool allow_resume = false, bool inputs_ready = false) {
  const unsigned hp = hp1 ? 1U : 2U;
  if (!oq_hp_operation::initialized()) return 0;
  if (!id(oq_incident_manager).boot_resume_pending(hp, millis())) return 0;
  const auto safety = capture(hp1);
  // A publication from before loss of selected inputs cannot become current
  // again merely because those inputs return.
  if (!safety.inputs_ready) oq_request::heating_publication.invalidate();
  return id(oq_incident_manager)
      .update_boot_resume(hp, safety.abort, safety.ready, inputs_ready && safety.inputs_ready, allow_resume, millis(),
                          safety.waiting_ot, safety.protected_cycle);
}
#undef OQ_RESUME_SECONDARY_ID
}  // namespace oq_boot_resume_runtime
#endif
