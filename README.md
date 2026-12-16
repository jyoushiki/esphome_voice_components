# Runtime wake words for ESPHome

This ESPHome external component downloads microWakeWord v2 models on an ESP32.
It uses the official `api`, `voice_assistant`, `http_request` and
`micro_wake_word` components. The downloader is adapted from
[ESPHome PR #17928](https://github.com/esphome/esphome/pull/17928) by Kevin Ahrendt.

The Waveshare device page has name and manifest URL fields, a load button, a
list of saved models and a selector for their four slots. The selector reports
the active slot after loading or restoring a model.

The configuration also exposes three native API actions:

- **Load wake word model** saves a model by name and activates it. Pass an HTTP
  or HTTPS URL for the JSON manifest and optionally the SHA-256 of the TFLite
  file. The loader accepts the Home Assistant wake-word endpoint or a v2
  manifest referencing a TFLite file in the same directory.
- **Select wake word model** activates one of the saved models by name.
- **Disable custom wake word** disables custom detection and preserves the
  integrated models' settings.

The component saves up to four models and restores the selected model after
restarting. It does not activate or deactivate integrated wake words. Loaded
model binaries stay in memory until reboot so switching between saved models
does not repeatedly allocate ESPHome preference backends. Only one custom
model is active. The status sensor reports the result of an action or restore.

The runtime implementation is GPLv3 and the configuration code is MIT. See
[the ESPHome license](LICENSE.esphome).
