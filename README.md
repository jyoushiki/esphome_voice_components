# Runtime wake words for ESPHome

Add custom microWakeWord v2 models to an ESP32 running ESPHome without
reflashing each time you change wake words. The component uses your existing
`micro_wake_word` detector and can save up to four models. One custom model is
active at a time. Built-in wake words keep their settings.

## Add it to an ESPHome device

Start with a working ESP32 configuration that has network access and a
`micro_wake_word` detector. Add the configuration below and replace
`wake_word_detector` with your detector's ID. Merge any sections you already
have. If the device already uses `http_request`, reference its ID instead of
adding another downloader.

```yaml
external_components:
  - source: github://jyoushiki/esphome-waveshare-voice-components@main
    components: [runtime_wake_words]

http_request:
  id: wake_word_http

text_sensor:
  - platform: template
    id: wake_word_status
    name: Custom wake word status
    update_interval: never

runtime_wake_words:
  id: wake_words
  micro_wake_word_id: wake_word_detector
  http_request_id: wake_word_http
  status_id: wake_word_status
```

## Control it from Home Assistant

Add these actions to your ESPHome `api` configuration if you want to load and
select models from Home Assistant. For device-side controls, use the same
calls from ESPHome automations, such as a button's `on_press` action.

```yaml
api:
  actions:
    - action: load_wake_word_model
      variables:
        model_name: string
        manifest_url: string
        model_hash:
          type: string
          default: ""
      then:
        - lambda: id(wake_words).load(model_name, manifest_url, model_hash);
    - action: select_wake_word_model
      variables:
        model_name: string
      then:
        - lambda: id(wake_words).select(model_name);
    - action: disable_custom_wake_word
      then:
        - lambda: id(wake_words).disable_custom();
```

- `load_wake_word_model` saves a model by name and activates it. Pass an HTTP
  or HTTPS URL for the JSON manifest and, optionally, the SHA-256 of the TFLite
  file. Use the Home Assistant wake-word endpoint or a v2 manifest that points
  to a TFLite file in the same directory. The model file can be up to 256 KiB,
  including when the server sends it in chunks.
- `select_wake_word_model` activates a saved model by name.
- `disable_custom_wake_word` turns off custom detection and keeps the saved
  entries.

Check the custom wake word status sensor for the result of a load, selection,
or restore.

## What survives a restart

The device saves each model's name, manifest URL, and optional hash, along with
the selected slot. The model files stay in RAM until the next reboot so you
can switch between loaded models without downloading them again.

After a restart, the device waits for the network and downloads the selected
model again. The status sensor shows the model being restored. If a download
fails, the device retries after 30 seconds. Other saved models are downloaded
when you select them.

The downloader is adapted from Kevin Ahrendt's
[ESPHome PR #17928](https://github.com/esphome/esphome/pull/17928).
The runtime implementation is GPLv3 and the configuration code is MIT. See
[the ESPHome license](LICENSE.esphome).
