## M5d GL disposition summary

- Calls: **996**; files: **51**; batches: B1-B4

- M5d: B1-B3 (817 calls) and the T14 owner module (12 calls) are audited on the single device owner path through GlOwnerGate (owner-thread gate in every translation unit); B4 sync-only calls stay on the legacy synchronous path (also owner-gated, not yet migrated to the device protocol).

| Disposition | Calls |
|---|---:|
| audited | 829 |
| sync-only | 167 |
| false-positive | 0 |

| Batch | audited | sync-only | false-positive | Total |
|---|---:|---:|---:|---:|
| B1 | 266 | 0 | 0 | 266 |
| B2 | 197 | 0 | 0 | 197 |
| B3 | 354 | 0 | 0 | 354 |
| B4 | 12 | 167 | 0 | 179 |

| Owner | Calls |
|---|---:|
| device-owner | 829 |
| verification | 130 |
| platform-main | 37 |

| Batch | Owner | Calls |
|---|---|---:|
| B1 | device-owner | 266 |
| B2 | device-owner | 197 |
| B3 | device-owner | 354 |
| B4 | device-owner | 12 |
| B4 | platform-main | 37 |
| B4 | verification | 130 |

