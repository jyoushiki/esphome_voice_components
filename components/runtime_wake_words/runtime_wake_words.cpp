// Adapted from Kevin Ahrendt's ESPHome PR #17928. SPDX-License-Identifier: GPL-3.0-only
#include "runtime_wake_words.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#include "esphome/components/json/json_util.h"
#include "esphome/components/micro_wake_word/model_data.h"
#include "esphome/components/network/util.h"
#include "esphome/components/sha256/sha256.h"
#include "esphome/core/log.h"

namespace esphome::runtime_wake_words {

ESPHOME_LOG_TAG(TAG, "runtime_wake_words");

namespace {
constexpr size_t MAX_MANIFEST_BYTES = 8192;
constexpr size_t MAX_MODEL_BYTES = 256 * 1024;
constexpr size_t DOWNLOAD_CHUNK_BYTES = 1024;
constexpr uint32_t NETWORK_READY_CHECK_MS = 1000;
constexpr uint32_t RESTORE_RETRY_MS = 30000;

std::string model_id(size_t slot) { return "custom_wake_word_" + std::to_string(slot + 1); }

bool valid_url(const std::string& url) {
  return (url.starts_with("https://") || url.starts_with("http://")) && url.ends_with(".json") &&
         url.find_first_of("\r\n\t #?") == std::string::npos;
}

bool has_content_length(size_t length) {
  // ESP-IDF reports 0 for chunked bodies. Arduino reports -1 cast to size_t.
  return length != 0 && length != std::numeric_limits<size_t>::max();
}

// Run on the download task so the ESPHome main loop remains free.
size_t read_response(http_request::HttpContainer& response, uint8_t* buffer, size_t capacity, uint32_t timeout) {
  size_t offset = 0;
  uint32_t last_data = millis();
  uint8_t overflow;
  while (true) {
    const bool full = offset == capacity;
    // At the limit, read once more to distinguish a complete body from a truncated prefix.
    const auto count = response.read(full ? &overflow : buffer + offset,
                                     full ? 1 : std::min(capacity - offset, DOWNLOAD_CHUNK_BYTES));
    const auto result = http_request::http_read_loop_result(count, last_data, timeout, response.is_read_complete());
    if (result == http_request::HttpReadLoopResult::COMPLETE) return offset;
    if (result == http_request::HttpReadLoopResult::TIMEOUT || result == http_request::HttpReadLoopResult::ERROR)
      return 0;
    if (result == http_request::HttpReadLoopResult::DATA) {
      if (full) return 0;
      offset += count;
    }
  }
}

uint8_t model_stride(const uint8_t* bytes) {
  const auto* subgraphs = tflite::GetModel(bytes)->subgraphs();
  if (subgraphs == nullptr || subgraphs->size() == 0) return 0;
  const auto* graph = subgraphs->Get(0);
  const auto* inputs = graph->inputs();
  const auto* tensors = graph->tensors();
  if (inputs == nullptr || inputs->size() == 0 || tensors == nullptr) return 0;
  const auto input = inputs->Get(0);
  if (input < 0 || static_cast<size_t>(input) >= tensors->size()) return 0;
  const auto* shape = tensors->Get(input)->shape();
  if (shape == nullptr || shape->size() != 3) return 0;
  const auto stride = shape->Get(1);
  return stride > 0 && stride <= std::numeric_limits<uint8_t>::max() ? stride : 0;
}
}  // namespace

struct RuntimeWakeWords::Download {
  RuntimeWakeWords* owner;
  Entry entry;
  size_t slot;
  uint32_t generation;
  uint8_t feature_step;
  bool restoring;
};

struct RuntimeWakeWords::Model {
  std::shared_ptr<micro_wake_word::ModelData> data;
  std::string phrase;
  std::vector<std::string> languages;
  ModelFingerprint fingerprint;
  uint32_t window{};
  uint8_t cutoff{};
  uint8_t stride{};
  const char* error{"Could not download manifest"};
};

void RuntimeWakeWords::setup() {
  // Keep the original preference key so existing devices can restore their saved models.
  this->preference_ =
      global_preferences->make_preference<Catalog>(fnv1a_hash("waveshare.runtime_wake_words.catalog.v1"));
  this->preference_.load(&this->catalog_);
  this->set_interval("selection", 1000, [this]() { this->reconcile_selection_(); });
  if (this->catalog_.selected == 0 || this->catalog_.selected > MAX_MODELS) {
    this->report_("No custom model selected");
    return;
  }
  this->restore_pending_ = true;
  this->report_(std::string("Restoring ") + this->catalog_.entries[this->catalog_.selected - 1].name);
  this->set_timeout(0, [this]() { this->retry_restore_(); });
}

void RuntimeWakeWords::load(const std::string& name, const std::string& url, const std::string& sha256) {
  Entry entry;
  const bool valid_hash = sha256.empty() || (sha256.size() == 64 &&
                                             sha256.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos);
  if (name.empty() || name.size() >= sizeof(entry.name) || url.size() >= sizeof(entry.url) || !valid_url(url) ||
      !valid_hash || name.find('\0') != std::string::npos || url.find('\0') != std::string::npos) {
    this->report_("Invalid model name, manifest URL or SHA-256");
    return;
  }
  for (size_t slot = 0; slot < MAX_MODELS; slot++) {
    const auto& saved = this->catalog_.entries[slot];
    if (name == saved.name) {
      if (url == saved.url && sha256 == saved.sha256)
        this->select(name);
      else
        this->report_("Name already saved. Use a different name for a new model.");
      return;
    }
  }
  for (size_t slot = 0; slot < MAX_MODELS; slot++) {
    if (this->catalog_.entries[slot].name[0] == '\0') {
      name.copy(entry.name, name.size());
      url.copy(entry.url, url.size());
      sha256.copy(entry.sha256, sha256.size());
      this->request_(slot, entry, false);
      return;
    }
  }
  this->report_("Model catalog is full (four saved models)");
}

void RuntimeWakeWords::select(const std::string& name) {
  for (size_t slot = 0; slot < MAX_MODELS; slot++) {
    const auto& entry = this->catalog_.entries[slot];
    if (entry.name[0] != '\0' && name == entry.name) {
      this->request_(slot, entry, false);
      return;
    }
  }
  this->report_("No saved model with that name");
}

void RuntimeWakeWords::select_slot(size_t slot) {
  if (slot == 0) {
    this->disable_custom();
    return;
  }
  if (slot > MAX_MODELS || this->catalog_.entries[slot - 1].name[0] == '\0') {
    this->report_("No model saved in that slot");
    return;
  }
  this->request_(slot - 1, this->catalog_.entries[slot - 1], false);
}

size_t RuntimeWakeWords::active_slot() const {
  if (this->catalog_.selected == 0 || this->catalog_.selected > MAX_MODELS) return 0;
  auto* model = this->detector_->get_model_by_id(model_id(this->catalog_.selected - 1));
  return model != nullptr && model->is_enabled() ? this->catalog_.selected : 0;
}

std::string RuntimeWakeWords::saved_models() const {
  std::string result;
  for (size_t slot = 0; slot < MAX_MODELS; slot++) {
    const auto& entry = this->catalog_.entries[slot];
    if (entry.name[0] == '\0') continue;
    if (!result.empty()) result += " | ";
    result += std::to_string(slot + 1) + ": " + entry.name;
  }
  return result.empty() ? "No saved custom models" : result;
}

void RuntimeWakeWords::disable_custom() {
  this->generation_++;
  this->restore_pending_ = false;
  this->cancel_timeout("restore");
  for (size_t slot = 0; slot < MAX_MODELS; slot++) {
    if (auto* model = this->detector_->get_model_by_id(model_id(slot)); model != nullptr && model->is_enabled())
      model->disable();
  }
  this->catalog_.selected = 0;
  this->preference_.save(&this->catalog_);
  this->report_("No custom model selected");
}

void RuntimeWakeWords::retry_restore_() {
  if (!this->restore_pending_) return;
  if (this->downloading_ || !network::is_connected()) {
    this->set_timeout("restore", NETWORK_READY_CHECK_MS, [this]() { this->retry_restore_(); });
    return;
  }
  const size_t slot = this->catalog_.selected - 1;
  this->request_(slot, this->catalog_.entries[slot], true);
}

void RuntimeWakeWords::request_(size_t slot, const Entry& entry, bool restoring) {
  if (this->downloading_) {
    this->report_("Download already in progress");
    return;
  }
  if (auto* model = this->detector_->get_model_by_id(model_id(slot)); model != nullptr) {
    this->activate_(slot, entry, *model);
    return;
  }
  auto request = std::make_unique<Download>(
      Download{this, entry, slot, this->generation_, this->detector_->get_features_step_size(), restoring});
  this->report_(std::string("Loading ") + entry.name);
  this->downloading_ = true;
  auto* params = request.release();
  if (xTaskCreate(download_task_, "wake_word_load", 8192, params, 1, nullptr) != pdPASS) {
    Download failed = *params;
    delete params;
    Model model;
    model.error = "Could not start download task";
    this->complete_(failed, model);
  }
}

void RuntimeWakeWords::download_task_(void* params) {
  {
    std::shared_ptr<Download> request(static_cast<Download*>(params));
    auto model = std::make_shared<Model>();
    auto* owner = request->owner;
    const std::string manifest_url(request->entry.url);
    const uint32_t timeout = owner->http_->get_timeout();

    auto download = [&]() {
      auto response = owner->http_->get(manifest_url);
      if (!response) return;
      if (response->status_code != 200 ||
          (has_content_length(response->content_length) && response->content_length > MAX_MANIFEST_BYTES)) {
        response->end();
        return;
      }
      std::string manifest(MAX_MANIFEST_BYTES, '\0');
      manifest.resize(read_response(*response, reinterpret_cast<uint8_t*>(manifest.data()), manifest.size(), timeout));
      response->end();

      model->error = "Invalid microWakeWord v2 manifest";
      std::string filename;
      const bool parsed = json::parse_json(manifest, [&](JsonObject root) {
        JsonObject micro = root["micro"];
        const auto step = micro["feature_step_size"].as<unsigned>();
        const float cutoff = micro["probability_cutoff"].as<float>();
        model->window = micro["sliding_window_size"].as<uint32_t>();
        model->fingerprint.arena = micro["tensor_arena_size"].as<uint32_t>();
        if (root["type"] != "micro" || root["version"] != 2 || step != request->feature_step ||
            !micro["probability_cutoff"].is<float>() || !std::isfinite(cutoff) || cutoff < 0 || cutoff > 1 ||
            model->window == 0 || model->window > 50 || model->fingerprint.arena == 0 ||
            model->fingerprint.arena > 512 * 1024 ||
            !root["wake_word"].is<const char*>() || !root["model"].is<const char*>())
          return false;
        filename = root["model"].as<std::string>();
        model->phrase = root["wake_word"].as<std::string>();
        model->cutoff = static_cast<uint8_t>(cutoff * 255);
        const JsonArray languages = root["trained_languages"].as<JsonArray>();
        for (JsonVariant language : languages) {
          if (language.is<const char*>() && model->languages.size() < 8)
            model->languages.push_back(language.as<std::string>());
        }
        return !model->phrase.empty() && model->phrase.size() <= 128;
      });
      if (!parsed) return;

      std::string model_url;
      if (manifest_url.find("/api/esphome/wake_words/") != std::string::npos) {
        // Home Assistant serves the model alongside its manifest under the same basename.
        model_url = manifest_url.substr(0, manifest_url.size() - 5) + ".tflite";
      } else {
        if (filename.empty() || !filename.ends_with(".tflite") ||
            filename.find_first_of("/\\:?# \r\n") != std::string::npos)
          return;
        model_url = manifest_url.substr(0, manifest_url.find_last_of('/') + 1) + filename;
      }

      model->error = "Could not download TFLite model";
      response = owner->http_->get(model_url);
      if (!response) return;
      const bool known_length = has_content_length(response->content_length);
      const size_t capacity = known_length ? response->content_length : MAX_MODEL_BYTES;
      auto data = std::make_shared<micro_wake_word::ModelData>();
      if (response->status_code != 200 || capacity < 8 || capacity > MAX_MODEL_BYTES || !data->allocate(capacity)) {
        response->end();
        return;
      }
      const size_t size = read_response(*response, data->get_write_pointer(), capacity, timeout);
      response->end();
      if (size < 8 || (size != capacity && (known_length || !data->allocate(size)))) return;

      const auto* bytes = data->get_write_pointer();
      sha256::SHA256 hash;
      hash.init();
      hash.add(bytes, size);
      hash.calculate();
      if (request->entry.sha256[0] != '\0' && !hash.equals_hex(request->entry.sha256)) {
        model->error = "Model SHA-256 does not match";
        return;
      }
      hash.get_bytes(model->fingerprint.sha256.data());
      flatbuffers::Verifier verifier(bytes, size);
      if (!tflite::VerifyModelBuffer(verifier) || !data->validate_and_mark_ready()) {
        model->error = "Invalid TFLite model";
        return;
      }
      model->stride = model_stride(bytes);
      if (model->stride == 0) {
        model->error = "Invalid microWakeWord model input stride";
        return;
      }
      model->data = std::move(data);
    };
    download();
    owner->defer([request, model]() { request->owner->complete_(*request, *model); });
  }
  vTaskDelete(nullptr);
}

void RuntimeWakeWords::complete_(Download& request, Model& model) {
  this->downloading_ = false;
  if (request.generation != this->generation_) return;
  bool retry_restore = request.restoring && this->restore_pending_;
  if (model.data) {
    auto& rejected = this->rejected_models_[request.slot];
    if (rejected == model.fingerprint) {
      this->report_("microWakeWord could not prepare this model. Try a different model or restart.");
      return;
    }
    const auto id = model_id(request.slot);
    auto candidate = std::make_unique<micro_wake_word::WakeWordModel>(id, model.data, model.cutoff, model.window,
                                                                     model.phrase, std::move(model.languages),
                                                                     model.fingerprint.arena);
    candidate->StreamingModel::enable();
    const int8_t silent_features[micro_wake_word::PREPROCESSOR_FEATURE_SIZE]{};
    for (unsigned frame = 0; frame < model.stride; ++frame) {
      if (!candidate->perform_streaming_inference(silent_features)) break;
    }
    if (candidate->get_unprocessed_probability_status()) {
      candidate->unload_model();
      candidate->StreamingModel::disable();
      auto* loaded = candidate.get();
      if (this->detector_->add_runtime_model(std::move(candidate))) {
        this->activate_(request.slot, request.entry, *loaded);
        return;
      }
      model.error = "microWakeWord could not register the model. Try selecting it again.";
      // Registration can fail while the inference task is stopping. Retry boot restore once.
      retry_restore = retry_restore && !this->restore_registration_retried_;
      if (retry_restore) this->restore_registration_retried_ = true;
    } else {
      // A WakeWordModel allocates a preference backend each time it is constructed.
      rejected = model.fingerprint;
      retry_restore = false;
      model.error = "microWakeWord could not prepare the model";
    }
  }
  this->report_(model.error);
  if (retry_restore)
    this->set_timeout("restore", RESTORE_RETRY_MS, [this]() { this->retry_restore_(); });
}

void RuntimeWakeWords::activate_(size_t slot, const Entry& entry, micro_wake_word::WakeWordModel& model) {
  for (size_t other = 0; other < MAX_MODELS; other++) {
    if (other == slot) continue;
    if (auto* previous = this->detector_->get_model_by_id(model_id(other));
        previous != nullptr && previous->is_enabled())
      previous->disable();
  }
  model.enable();
  this->catalog_.entries[slot] = entry;
  this->catalog_.selected = slot + 1;
  this->restore_pending_ = false;
  this->cancel_timeout("restore");
  if (!this->preference_.save(&this->catalog_)) {
    this->report_("Model active, but could not save it for restart");
    return;
  }
  this->report_(std::string("Active: ") + entry.name);
}

void RuntimeWakeWords::reconcile_selection_() {
  if (this->restore_pending_ || this->downloading_) return;
  uint8_t active = 0;
  for (size_t slot = 0; slot < MAX_MODELS; slot++) {
    auto* model = this->detector_->get_model_by_id(model_id(slot));
    if (model == nullptr || !model->is_enabled()) continue;
    if (active == 0 || slot + 1 != this->catalog_.selected) active = slot + 1;
  }
  for (size_t slot = 0; slot < MAX_MODELS; slot++) {
    if (slot + 1 == active) continue;
    if (auto* model = this->detector_->get_model_by_id(model_id(slot)); model != nullptr && model->is_enabled())
      model->disable();
  }
  if (active == this->catalog_.selected) return;
  this->catalog_.selected = active;
  this->preference_.save(&this->catalog_);
  this->report_(active == 0 ? "No custom model selected"
                            : std::string("Active: ") + this->catalog_.entries[active - 1].name);
}

void RuntimeWakeWords::report_(const std::string& message) {
  ESP_LOGI(TAG, "%s", message.c_str());
  this->status_->publish_state(message);
}

}  // namespace esphome::runtime_wake_words
