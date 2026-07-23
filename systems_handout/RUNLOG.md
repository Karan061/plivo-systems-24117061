# RUNLOG

| Experiment | Profile | Delay (ms) | Miss % | Overhead | What changed and why |
|---|---|---|---|---|---|
| 1 | A.json | 60 | 2.27% | 1.02x | Baseline. Fails because naive implementation has no packet loss recovery. |
| 2 | A.json | 120 | 0.87% | 1.40x | Added FEC (Group Size = 3) and Jitter Buffer. Achieved first VALID score by absorbing jitter and recovering random drops. |
| 3 | A.json | 100 | 0.67% | 1.40x | Reduced delay. VALID. |
| 4 | A.json | 90 | 1.13% | 1.40x | Reduced delay further. INVALID (miss > 1%). Parity packets arrived too late. |
| 5 | A.json | 80 | 1.47% | 1.57x | Reduced FEC group size to 2 to get parity packets earlier. INVALID on A because of tight timing margins. |
| 6 | A.json | 80 | 0.00% | 1.89x | Added NACKs (retransmissions) with immediate playout. Highly effective on A (0 misses). |
| 7 | B.json | 140 | 0.33% | 2.22x | Tested NACKs on Profile B. INVALID. High jitter caused spurious NACKs, exceeding the 2.0x bandwidth cap. |
| 8 | B.json | 140 | 0.80% | 1.57x | Removed NACKs, returned to Pure FEC (N=2) at 140ms. VALID. The most robust approach for unseen profiles. |
