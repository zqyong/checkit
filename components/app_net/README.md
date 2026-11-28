# app_net

Wi-Fi station service for the inspector app. Consumes a validated
`app_config_wifi_t` snapshot (Vibe Mode shared credentials), applies it with
`WIFI_STORAGE_RAM` (no second persistent credential store), disables power save
for real-time media and reconnects forever.

- Ownership: single global service started once by `main` after `esp_iris_start()`
  (ESP-Iris's deferred TCP transport starts when the STA netif comes up).
- Thread safety: `app_net_is_up()`, `app_net_wait_up()` and `app_net_rssi()` are
  safe from any task. The state callback runs on the default event loop and must
  not block.
- Errors: `app_net_start()` returns `ESP_ERR_INVALID_ARG` for a missing SSID,
  `ESP_ERR_INVALID_STATE` when called twice, or the failing ESP-IDF error.
  It never logs credentials.
