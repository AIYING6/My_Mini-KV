# MiniKV 6-hour mixed-workload soak — 2026-12-16

Driver: `apps/minikv_soak` (Release build), invoked as
`minikv-soak <scratch-dir> 21600 5000 4 0`.
Workload: 5,000-key keyspace, 4 reader threads + 1 writer thread, sync
disabled, 21,600 s target duration.
Host: local WSL2 Ubuntu 24.04 container on a shared Windows host; single run.

## Result

- `MINIKV_SOAK_OK`, exit 0, program elapsed 21,600.2 s.
- Reads 5,262,905,251 (~243.7k/s); writes 425,813,950 (~19.7k/s).
- Failures 0.
- Reference model PASS: after Flush, Close and Reopen, every one of the
  5,000 keys equals the writer's last acknowledged value.
- Background flushes 236,069; background compactions 64,147.
- Write stalls 46,565 (~0.011% of writes; intended single-immutable
  backpressure, not failed writes).

## Sampled resources

`resources.csv` samples VmRSS, open-FD count and free disk every 30 s of wall
time (720 samples):

- RSS ~4.2 MB at start, then a 46-48 MB plateau; peak 48.6 MB.
- Open FDs <= 14.
- Free disk constant at 225 GB; the scratch database was removed on normal exit.

## Notes

- Wall-clock span from `status.txt` is 30,954 s (~8 h 36 min) while program
  elapsed is 21,600.2 s: the host suspended during the night and
  `steady_clock` excludes suspend time. The workload ran for 21,600.2 s of
  active time.
- Single 6-hour MiniKV run, 5,000 keys, 4 readers + 1 writer, sync disabled.
- Raw files: `minikv-soak.txt`, `status.txt`, `resources.csv`.
