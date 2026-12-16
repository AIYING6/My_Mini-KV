# Curated evidence snapshots

This directory contains small evidence reports kept with the source. Generated benchmark directories and large raw logs stay outside the repository.

## 2026-12-16 MiniKV 6-hour soak

- Curated report: [`minikv-6h-soak-20261216/EVIDENCE_REPORT.md`](minikv-6h-soak-20261216/EVIDENCE_REPORT.md)
- Included raw artifacts: `minikv-soak.txt`, `status.txt`, `resources.csv` (720 resource samples at 30 s wall-clock intervals).
- Scope: one 6-hour run of `minikv-soak` — 5,000 keys, 4 readers + 1 writer, sync off: 5,262,905,251 reads, 425,813,950 writes, 0 failures, exact reference model PASS after Flush/Close/Reopen.
- Context: single run on a shared WSL2 host; program elapsed 21,600.2 s of active time (wall clock 30,954 s because the host suspended mid-run).
