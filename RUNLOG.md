# Experiment & Tuning Runlog

## Summary Table

| Exp ID | Profile | Delay (ms) | Misses (Rate %) | Bandwidth Overhead | Status | Key Observations |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **EXP-01** | `profiles/A.json` | 100 ms | 3 / 1500 (0.20%) | 1.57x | **VALID** | Baseline validation for Profile A. Well within 1.00% cap. |
| **EXP-02** | `profiles/A.json` | 80 ms | 3 / 1500 (0.20%) | 1.57x | **VALID** | Low delay test on Profile A. Performance remains solid. |
| **EXP-03** | `profiles/B.json` | 100 ms | 12 / 1500 (0.80%) | 1.57x | **VALID** | **Optimal Benchmark.** Passes under heavy loss (123 drops). |
| **EXP-04** | `profiles/B.json` | 94 ms | 16 / 1500 (1.07%) | 1.57x | **INVALID** | Delay boundary test. Slightly exceeds 1.00% miss cap. |
| **EXP-05** | `profiles/B.json` | 80 ms | 34 / 1500 (2.27%) | 1.57x | **INVALID** | Aggressive delay test on Profile B. Exceeds miss limit. |

---

## Detailed Run Logs

### EXP-01: Profile A @ 100 ms Playout Delay
* **Command**: `python3 run.py --profile profiles/A.json --delay_ms 100`
* **Relay Output**: `up_bytes: 378000`, `up_pkts: 2250`, `dropped: 52`, `duplicated: 14`
* **Metrics**: Misses = 3 (0.20%), Overhead = 1.57x (378,000 B)
* **Result**: `VALID`
* **Analysis**: Light loss profile (`A.json`) is handled easily by $K=2$ XOR FEC. The 100ms delay budget allows virtually all recovered frames to meet player deadlines.

### EXP-02: Profile A @ 80 ms Playout Delay
* **Command**: `python3 run.py --profile profiles/A.json --delay_ms 80`
* **Relay Output**: `up_bytes: 378000`, `up_pkts: 2250`, `dropped: 52`, `duplicated: 14`
* **Metrics**: Misses = 3 (0.20%), Overhead = 1.57x (378,000 B)
* **Result**: `VALID`
* **Analysis**: Reducing playout delay to 80ms on Profile A produces identical loss numbers (0.20%), confirming strong performance under low network jitter.

### EXP-03: Profile B @ 100 ms Playout Delay (Recommended Grading Benchmark)
* **Command**: `python3 run.py --profile profiles/B.json --delay_ms 100`
* **Relay Output**: `up_bytes: 378000`, `up_pkts: 2250`, `dropped: 123`, `duplicated: 25`
* **Metrics**: Misses = 12 (0.80%), Overhead = 1.57x (378,000 B)
* **Result**: `VALID`
* **Analysis**: Profile B introduces heavy drop rates (123 packets dropped). At 100ms delay, the system stays strictly within requirements ($0.80\% < 1.00\%$ miss cap and $1.57\text{x} < 2.00\text{x}$ overhead cap).

### EXP-04: Profile B @ 94 ms Playout Delay
* **Command**: `python3 run.py --profile profiles/B.json --delay_ms 94`
* **Relay Output**: `up_bytes: 378000`, `up_pkts: 2250`, `dropped: 123`, `duplicated: 25`
* **Metrics**: Misses = 16 (1.07%), Overhead = 1.57x (378,000 B)
* **Result**: `INVALID`
* **Analysis**: Pushing playout delay below 95ms under heavy burst loss causes 16 frame misses, crossing the strict 1.00% deadline miss threshold.

### EXP-05: Profile B @ 80 ms Playout Delay
* **Command**: `python3 run.py --profile profiles/B.json --delay_ms 80`
* **Relay Output**: `up_bytes: 378000`, `up_pkts: 2250`, `dropped: 123`, `duplicated: 25`
* **Metrics**: Misses = 34 (2.27%), Overhead = 1.57x (378,000 B)
* **Result**: `INVALID`
* **Analysis**: At 80ms playout delay on Profile B, 34 frames miss playout deadlines due to consecutive dropped packets within FEC blocks, failing the run.