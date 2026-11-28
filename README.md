# ESP-Mosaico inspector

Created with `python mosaico.py project init my_app`.
The same GSP 1.5.1 scene and portable C UI run on PC and ESP-Mosaico.


## Architecture overview

The inspector is a voice-guided shop inspection. The board walks the inspector
through a checklist, talking through an Agora Conversational AI agent, and takes
a photo at each check. A Python companion starts the agent, records the session
and has Claude write the report.

```
ESP-Mosaico board ──HTTPS (Bearer insp_token)──► Companion (FastAPI, companion/)
  │ touch UI, camera, AI button, keys              │ sessions/ + devices.json on disk
  │                                                ├─► Agora ConvoAI REST (join/speak/update/leave, history)
  └──WebRTC / WHIP (Opus 16 kHz)──► Agora agent ◄──┘   (managed ASR / LLM / TTS)
                                                   └─► Anthropic API (inspection report)
Operator ──ssh tunnel──► /console (loopback only)
```

### Device firmware

| Component | Responsibility |
|---|---|
| `main` | Composition root. Startup order: Iris boot probe → NVS → Recovery/OTA → Wi-Fi → UI → (after 6 s) uplink, voice, camera, session, AI button, module keys. Wires every callback into `app_session_post()`. |
| [`app_config`](components/app_config/README.md) | Reads shared config through `mosaico_shared_get()`: Wi-Fi plus `insp_url` / `insp_token`. |
| [`app_net`](components/app_net/README.md) | Wi-Fi station with `WIFI_STORAGE_RAM`; reconnects forever, reports up/down. |
| [`app_display`](components/app_display/README.md) | BSP panel/touch → GSP display config (4-pixel refresh alignment). |
| `app_ui` | GSP scene `ui/main.json`, camera preview canvas, touch events. `host/` builds it for the PC simulator. |
| [`app_checklist`](components/app_checklist/README.md) | Static checklist data generated from `checklists/generic-shop-en.json` by `tools/gen_checklist.py`. |
| [`app_camera`](components/app_camera/README.md) | 480×480 mirrored preview and portrait JPEG stills (PPA + hardware JPEG). |
| [`app_voice`](components/app_voice/README.md) | ES8311 with AEC reference → `esp_capture` → `esp_webrtc` ⇄ Agora over WHIP. |
| [`app_uplink`](components/app_uplink/README.md) | Companion REST client and a background worker that delivers queued events and photos in order, with retries. |
| [`app_keys`](components/app_keys/README.md) | Optional Interaction-module key switches: right key = proceed, left key held ~2 s = redo. |
| [`app_session`](components/app_session/README.md) | Inspection state machine: `idle → opening → connecting → active → finishing → done`. |

Dependencies are acyclic: `main` depends on every component.
`app_session` depends publicly on `app_ui` and privately on camera, checklist, config,
net, uplink and voice. `app_net` and `app_uplink` depend on `app_config`, and `app_ui`
depends on `app_checklist`. The media stack starts 6 s after boot
(`MEDIA_INIT_DELAY_MS`), once OTA support has marked the app healthy, so a media
fault never causes a rollback.

Threading: the `session` task (core 0) makes every blocking call (companion HTTP,
voice start/stop). The GSP render task, camera task (core 1), WebRTC task, Wi-Fi
event loop, uplink worker, keys task and button callbacks only post events to it, so none of
them block.

### Inspection flow

1. **Start** (touch): `POST /api/v1/sessions`. The companion creates a session
   folder, joins an Agora agent on a fresh channel and returns a WHIP URL and
   short-lived JWT. The board never holds the Agora App Certificate.
2. **Connect**: `app_voice` opens WebRTC over WHIP and the agent greets the inspector.
3. **Check** (AI button or right module key): the first press requests a still and sends a `start` event.
   The inspector describes the item, and a second press sends `stop`. Events go to
   `/events`, and the JPEG goes to `/photos/{marker_id}` through the uplink worker.
   On each event the companion calls Agora `speak` (INTERRUPT) to announce the next
   check and `update` to switch the agent's system prompt to it. The spoken lines
   also mark segment boundaries in the transcript. Holding the AI button or the left
   module key ~2 s sends `redo`.
4. **Finish** (touch confirm): `POST /finish {reason}`. The companion stops the
   agent, collects the conversation history and turns, and generates the report
   automatically.
5. **Failures**: a voice connect timeout (30 s), a WebRTC drop or Wi-Fi loss
   finishes the session with a reason (`voice_failed`, `network_lost`) and returns
   the board to idle.

### Companion (`companion/src/inspect_companion`)

- `api.py`: device REST API (`/sessions`, `/finish`, `/events`, `/photos`, `/status`, `/healthz`).
- `auth.py` + `cli.py`: device token registry (`inspect-companion devices add|revoke|list`), `serve`.
- `session.py`: `SessionManager`, one Agora agent per session, history polling, event handling.
- `agora/`: ConvoAI REST client, RTC and WHIP token builders (vendored Agora `AccessToken2`).
- `prompts.py`: system prompt, greeting and per-check announcements built from the checklist.
- `store.py`: reads recorded sessions and aligns transcript segments to checks by markers.
- `report/`: builds inputs (pass criteria, observations, photos), calls Claude with a JSON schema,
  validates the result and renders `templates/report.html`.
- `console.py` + `templates/`: operator console, loopback only, for browsing sessions and regenerating reports.

Each session is stored under `<data_dir>/sessions/<stamp>_<id>/`:
`session.json`, `checklist.json`, `events.jsonl`, `photos/`, `agora/` (join response,
merged history, turns) and `report/` (`report.json`, `report.html`).

### Configuration, deployment and tooling

- Board settings come from Vibe Mode shared keys. For development only, when the
  companion keys are missing, they fall back to the git-ignored `sdkconfig.local.defaults`.
  Companion secrets (Agora, Anthropic) live in `companion/.env`. Tokens are never
  logged and are zeroized on the device after use.
- [`deploy/lightsail`](deploy/lightsail/README.md): Terraform for one Lightsail
  instance with Caddy HTTPS in front of the companion.
- `tools/sim_flow.py`: scripted UI flow check in the GSP simulator using the real C backend.
- `checklists/generic-shop-en.json` is the single checklist source for both the
  board (generated C data) and the companion (voice guide and report criteria).


From the workspace root:

```sh
python mosaico.py project sim --project projects/inspector --interactive
python mosaico.py recover
python mosaico.py iris system-update --project projects/inspector
```

Run `recover` before the first install on a blank or unverified device.
Use `system-update` for new apps or changed resources/layouts. Use `app-update`
only for code changes with an identical full partition table and resources.

To add an Iris UART link, run from the generated project directory with ESP-IDF
activated:

```sh
idf.py -B build-uart -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.application.defaults;sdkconfig.uart.defaults" build
```

For USB Serial/JTAG, replace `uart` with `usj` in the build directory and overlay
filename. These optional overlays retain the default transports. UART uses the
UART0 console pins at 115200 baud. Separate build directories keep each generated
`sdkconfig` independent; changing defaults does not override an existing config.

Application components:

- `components/app_config`: device-side shared configuration reads from Vibe Mode.
- `components/app_hello`: portable UI behavior and private controller state.
- `components/app_display`: BSP-to-GSP display and optional touch policy.
- `main`: device startup and dependency composition only.
- `components/app_hello/host`: desktop adapter and its separate CMake build,
  reusing the same controller and public header; excluded from the ESP32 build.
- `components/app_hello/ui/main.json`: authored scene; generated bindings and bundles stay in the build.

`project sim` discovers a unique scene under `components/*/ui/main.json` (or the
older root `ui/main.json`). With multiple scenes, select one using `--scene PATH`,
relative to the project. This previews only that scene; omit `--scene` to run the
PC backend and its compiled application behavior.

Dependency direction is `main -> app_hello -> ESP-GSP`,
`main -> app_display -> BSP/ESP-GSP`, and
`main -> app_config -> esp_mosaico_app_recovery`. No application component depends on
`main` or on its sibling. Public headers live in `include/`; private state stays
in implementation files. Each component README includes its contract and usage.

Device startup reads the saved `wifi_ssid` and `wifi_password` through
`app_config_load_wifi()` and the public `mosaico_shared_get()` API. Configure Wi-Fi
in Vibe Mode; shared values live in `sysmeta/shared` and remain available when
switching to an application. Startup logs availability only and clears the
temporary credentials. Missing or invalid configuration leaves the UI running.
Hello World does not start a Wi-Fi connection; use the loaded snapshot when
adding a device networking component. An empty saved password means an open
network; a missing password key means configuration is incomplete.

For API keys, tokens and other shared strings, configure a custom key in
Vibe Mode > Settings > Shared information and follow the example in
[`app_config`](components/app_config/README.md). Default to this public read path
for user-provisioned shared configuration. Keep secrets out of source and logs,
and preserve NVS on errors. The PC backend does not access device configuration.
[`AGENTS.md`](AGENTS.md) carries these conventions into generated projects.

When adding behavior, keep `main` as a composition root. Add cohesive `app_*`
components only for independent responsibilities, declare public/private CMake
dependencies explicitly, and keep the graph acyclic. Avoid cross-module globals;
pass handles, context and value snapshots. Keep each public API comment within
three lines, describing its purpose and key preconditions/results. Put detailed
ownership, lifecycle, threading and timeout contracts in the component README;
document units and ranges beside fields.
Third-party dependencies retain upstream names. Pins and workspace overrides live
in `main/idf_component.yml` and the root CMake configuration. Apply local patches
in a dedicated dependency checkout and select it with `override_path`; never edit
`managed_components/` in place.

Git, editor and hook entry files stay at the root; format rules, project policy
and setup instructions live in `tools/quality/`. See its README to enable hooks.
The `tools/quality/policy.json` prefix rule checks local application component names.
Architecture and API semantics also require code review; formatter/static-analysis
success alone does not establish those contracts.
