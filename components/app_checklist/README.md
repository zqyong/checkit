# app_checklist

Read-only checklist display data (id, section, title, two-line on-screen
instruction) for the board UI and session logic. Generated from
`checklists/generic-shop-en.json` — the same file the companion uses for the
voice guide — by `python3 tools/gen_checklist.py`, which also enforces the screen
limits (≤40 items, title ≤24 chars, instruction ≤2 lines × 32 chars).

Pure C with no ESP-IDF dependency, so the GSP simulator backend compiles it too.
All data is static and immutable; every function is thread-safe and never fails
except `app_checklist_item()` returning NULL for an out-of-range index.
