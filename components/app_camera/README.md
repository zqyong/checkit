# app_camera

Camera service for the inspector: live preview for the GSP canvas and
full-resolution stills for "check done" photos.

- Sensor: OV3640 (1024×768) or SC101IOT (1280×720) module in the LEFT slot,
  auto-detected by `mosaico_module_camera`. Sizes are taken from each frame.
  The camera is opened once; a stream that yields no frames within 3 s is
  retried with `mosaico_camera_restart()` (as the BSP camera_photo_app does)
  before the camera is reopened. The app runs without the module (`app_camera_ready()`).
- Preview: every 2nd frame, PPA crops the centre square (shorter side), scales to 480×480
  RGB565 and rotates 270° + mirror (camera mount orientation, as in the BSP
  `camera_lcd_preview` example), then mirrors left-right for display
  (`PREVIEW_MIRROR`). Stills are not mirrored so text stays readable. Two DMA-capable PSRAM buffers; a frame is
  dropped when the renderer still holds both. The sink must return quickly.
- Still: the next frame after `app_camera_request_still()` is rotated by PPA to
  portrait RGB565 (720×1280 or 768×1024) and encoded by the hardware JPEG engine (q85, ≈100–200 KB).
  The JPEG pointer is only valid inside the callback (camera task) — copy it.
- Threading: one camera task (core 1, prio 9) owns the camera, PPA client, JPEG
  engine and buffers. `set_preview`, `request_still`, `ready` are thread-safe.
- Memory: ≈0.9 MB preview + 1.5 MB still RGB + 0.5 MB JPEG output, all PSRAM.
