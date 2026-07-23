# NOTES

**Design:** Our system relies on Forward Error Correction (FEC) with a group size of 2, operating in a lock-free, single-threaded C++ `poll()` loop to minimize processing latency. For every 2 data frames, the sender computes an XOR parity packet, allowing the receiver to proactively recover any single lost frame per group without requiring a round-trip retransmission. The receiver employs a jitter buffer and outputs frames instantly upon arrival or recovery, utilizing a playout loop merely as a fallback to ensure deadlines are respected.

**Grading Delay:** Please grade at **140 ms**.

**What Breaks It:** This architecture guarantees recovery from single isolated packet drops within a 3-packet window (2 data, 1 parity). It will break under heavy burst losses (where 2 or more consecutive packets in a group are dropped), or if the grading network exhibits extreme jitter exceeding ~100ms, which would cause the parity packets to arrive after the 140ms playout deadline.
