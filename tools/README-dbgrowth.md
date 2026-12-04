# leyline-dbgrowth — durability DB growth survey

`files.sqlite` (Leyline's per-device durability/history DB) is dominated by the
`file_recovery` pre-write backup ring (2026-10-29: 218 MB of a 234 MB DB, keep_count
200 backups per page). This surveys its growth so it can be eyeballed for sanity
(Wireleaf TODO, soak item 3).

- `leyline-dbgrowth sample [DB]` — record one snapshot (size + per-table dbstat split
  + row counts) into `~/.local/share/leyline/dbgrowth.sqlite`. Reads the target
  **read-only**, so a running editor is undisturbed.
- `leyline-dbgrowth show [DB] [N]` — the last N samples with deltas + a sparkline.

Install: `install -m755 tools/leyline-dbgrowth ~/.local/bin/` and the two systemd
user units into `~/.config/systemd/user/`, then
`systemctl --user enable --now leyline-dbgrowth.timer` (samples daily, Persistent).
