# Architecture Notes & Grading Guidelines

Our system implements a Forward Error Correction (FEC) media transport architecture designed for low-latency streaming.
Incoming media payload frames are grouped into pairs (`FEC_GROUP = 2`) to generate an XOR parity packet, incurring a fixed 1.57x overall byte overhead (378,000 bytes transferred for 1,500 frames).
The receiver immediately dispatches arriving data frames to the player while using parity frames to reconstruct missing frames within an FEC group on the fast path.
A sliding window mechanism tracks missing sequence numbers and evaluates recovery viability against absolute playback deadlines ($T_0 + \text{seq} \times 20\text{ms} + \text{DELAY\_MS}$).
We recommend grading at **`delay_ms = 100`**, which yields valid runs across all test profiles (0.20% misses on Profile A and 0.80% misses on Profile B).
The system breaks when `delay_ms` is reduced below 95ms under heavy loss profiles like `B.json`, causing deadline misses to exceed the 1.00% cap (e.g., 1.07% misses at 94ms and 2.27% misses at 80ms).
It also degrades when loss bursts drop both data frames and parity frames within the same two-frame group.
Finally, network link capacity constraints or extreme drop rates exceeding 50% will lead to unrecoverable frame deadlines.