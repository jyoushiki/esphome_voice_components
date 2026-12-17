#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>

#include "esphome/components/http_request/http_request.h"
#include "esphome/components/micro_wake_word/micro_wake_word.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/core/component.h"
#include "esphome/core/preferences.h"

namespace esphome::runtime_wake_words {

class RuntimeWakeWords : public Component {
 public:
  void set_detector(micro_wake_word::MicroWakeWord* detector) { this->detector_ = detector; }
  void set_http(http_request::HttpRequestComponent* http) { this->http_ = http; }
  void set_status(text_sensor::TextSensor* status) { this->status_ = status; }
  void setup() override;

  void load(const std::string& name, const std::string& manifest_url, const std::string& sha256);
  void select(const std::string& name);
  void select_slot(size_t slot);
  size_t active_slot() const;
  std::string saved_models() const;
  void disable_custom();

 private:
  static constexpr size_t MAX_MODELS = 4;
  struct Entry {
    char name[49]{};
    char url[321]{};
    char sha256[65]{};
  };
  struct Catalog {
    std::array<Entry, MAX_MODELS> entries{};
    uint8_t selected{0};
  };
  struct ModelFingerprint {
    std::array<uint8_t, 32> sha256{};
    uint32_t arena{};
    bool operator==(const ModelFingerprint&) const = default;
  };
  struct Download;
  struct Model;

  void request_(size_t slot, const Entry& entry, bool restoring);
  static void download_task_(void* params);
  void complete_(Download& request, Model& model);
  void activate_(size_t slot, const Entry& entry, micro_wake_word::WakeWordModel& model);
  void retry_restore_();
  void reconcile_selection_();
  void report_(const std::string& message);

  micro_wake_word::MicroWakeWord* detector_{nullptr};
  http_request::HttpRequestComponent* http_{nullptr};
  text_sensor::TextSensor* status_{nullptr};
  ESPPreferenceObject preference_;
  Catalog catalog_{};
  std::array<std::optional<ModelFingerprint>, MAX_MODELS> rejected_models_{};
  uint32_t generation_{0};
  bool downloading_{false};
  bool restore_pending_{false};
  bool restore_registration_retried_{false};
};

}  // namespace esphome::runtime_wake_words
