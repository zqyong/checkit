# app_keys

Reads the two key-switch sockets on an ESP-Mosaico **Interaction module**
(either slot; with the camera in the left slot it sits in the right one).

- **Right key** press → `APP_KEYS_EVT_PROCEED` (same as an AI-button click:
  start / finish the current check's recording).
- **Left key** held ~2 s → `APP_KEYS_EVT_REDO` (same as an AI-button long press).

The BSP's `mosaico_module_interact` reads the keys through the module's touch
pads (keys and fingers share them; default AUTO mode). One task (core 0, prio 5)
owns the module handle and polls every 20 ms with 40 ms debounce. The module is
optional: discovery retries every 5 s and a lost module is re-discovered after
repeated read failures. The callback runs on this task and must not block.
