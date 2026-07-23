#include <iostream>
#include <vector>
#include <cstring>
#include <cstdint>
#include <cstdlib>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <time.h>
#include <poll.h>
#include <algorithm>

constexpr size_t PAYLOAD_LEN = 160;
constexpr size_t HEADER_LEN  = 8;
constexpr size_t PKT_LEN     = HEADER_LEN + PAYLOAD_LEN;
constexpr size_t MAX_FRAMES  = 16384;
constexpr double FRAME_INTERVAL_S = 0.020; // 20ms cadence (50fps), matches g_total_frames calc

constexpr uint8_t TYPE_DATA = 0x01;
constexpr uint8_t TYPE_FEC  = 0x02;

// --- Smart NACK tuning (per plan) ---
constexpr double NACK_MISSING_THRESHOLD_S = 0.040; // wait this long past expected arrival
constexpr double NACK_MIN_DEADLINE_MARGIN_S = 0.080; // only NACK if this much time-to-deadline remains

// --- NACK support -----------------------------------------------------
// TODO(confirm against relay.cpp / harness): must match sender.cpp's
// NACK_RECV_PORT and whatever the relay does with reverse traffic. If the
// relay does not forward receiver->sender traffic at all, none of the NACK
// logic below has any effect and you're silently back to pure FEC.
constexpr int NACK_SEND_PORT = 47003; // receiver sends NACKs here (into relay)

constexpr uint8_t TYPE_NACK = 0x03;
constexpr size_t NACK_PKT_LEN = 5; // type(1) + seq(4)

struct FrameSlot {
    uint8_t payload[PAYLOAD_LEN];
    bool present{false};
    bool output{false};
    bool nack_sent{false};
    bool resolved{false}; // output OR permanently missed (deadline passed)
};

struct FecSlot {
    uint8_t parity[PAYLOAD_LEN];
    uint32_t group_base{0};
    uint8_t group_size{0};
    bool present{false};
};

static double now_sec() {
    timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void output_frame(uint32_t seq, std::vector<FrameSlot>& frames,
                         int total_frames, int player_fd, const sockaddr_in& player_addr) {
    if (seq >= static_cast<uint32_t>(total_frames) || seq >= MAX_FRAMES) return;
    if (!frames[seq].present || frames[seq].output) return;

    uint8_t out[4 + PAYLOAD_LEN];
    uint32_t nseq = htonl(seq);
    std::memcpy(out, &nseq, 4);
    std::memcpy(out + 4, frames[seq].payload, PAYLOAD_LEN);

    sendto(player_fd, out, sizeof(out), 0,
           reinterpret_cast<const sockaddr*>(&player_addr), sizeof(player_addr));
    frames[seq].output = true;
    frames[seq].resolved = true;
}

static int try_fec_recovery(uint32_t group_base, int group_size,
                            std::vector<FrameSlot>& frames,
                            const std::vector<FecSlot>& fec_groups) {
    if (group_base >= MAX_FRAMES || !fec_groups[group_base].present) return -1;

    int missing_count = 0;
    int missing_idx = -1;

    for (int i = 0; i < group_size; ++i) {
        uint32_t s = group_base + i;
        if (s >= MAX_FRAMES) return -1;
        if (!frames[s].present) {
            missing_count++;
            missing_idx = i;
        }
    }

    if (missing_count != 1) return -1;

    uint32_t recover_seq = group_base + missing_idx;
    uint8_t recovered[PAYLOAD_LEN];
    std::memcpy(recovered, fec_groups[group_base].parity, PAYLOAD_LEN);

    for (int i = 0; i < group_size; ++i) {
        if (i == missing_idx) continue;
        uint32_t s = group_base + i;
        for (size_t j = 0; j < PAYLOAD_LEN; ++j) {
            recovered[j] ^= frames[s].payload[j];
        }
    }

    std::memcpy(frames[recover_seq].payload, recovered, PAYLOAD_LEN);
    frames[recover_seq].present = true;
    return static_cast<int>(recover_seq);
}

int main() {
    const char *t0_str    = std::getenv("T0");
    const char *dur_str   = std::getenv("DURATION_S");
    const char *delay_str = std::getenv("DELAY_MS");

    if (!t0_str || !dur_str || !delay_str) {
        std::cerr << "Missing required environment variables (T0, DURATION_S, DELAY_MS)\n";
        return 1;
    }

    double g_t0         = std::atof(t0_str);
    double g_duration_s = std::atof(dur_str);
    double g_delay_s    = std::atof(delay_str) / 1000.0;
    int g_total_frames  = static_cast<int>(g_duration_s * 1000.0 / 20.0);
    if (g_total_frames > static_cast<int>(MAX_FRAMES)) g_total_frames = MAX_FRAMES;

    std::vector<FrameSlot> frames(MAX_FRAMES);
    std::vector<FecSlot> fec_groups(MAX_FRAMES);

    // 1. Socket from relay (port 47002)
    int in_fd = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in in_addr{};
    in_addr.sin_family = AF_INET;
    in_addr.sin_port = htons(47002);
    in_addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (bind(in_fd, reinterpret_cast<sockaddr*>(&in_addr), sizeof(in_addr)) < 0) {
        std::perror("bind 47002");
        return 1;
    }

    // 2. Player output socket (port 47020)
    int player_fd = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in player_addr{};
    player_addr.sin_family = AF_INET;
    player_addr.sin_port = htons(47020);
    player_addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    // 3. NACK output socket (to relay's reverse path -> sender)
    int nack_fd = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in nack_addr{};
    nack_addr.sin_family = AF_INET;
    nack_addr.sin_port = htons(NACK_SEND_PORT);
    nack_addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    double end_time = g_t0 + g_duration_s + g_delay_s + 1.0;

    pollfd pfd;
    pfd.fd = in_fd;
    pfd.events = POLLIN;

    // Sliding window cursor: lowest seq not yet resolved (output or permanently missed).
    // Bounds the per-tick sweep cost instead of scanning all MAX_FRAMES every ms.
    uint32_t sweep_from = 0;

    while (now_sec() < end_time) {
        int ready = poll(&pfd, 1, 1);

        if (ready > 0 && (pfd.revents & POLLIN)) {
            while (true) {
                uint8_t buf[2048];
                ssize_t n = recvfrom(in_fd, buf, sizeof(buf), MSG_DONTWAIT, nullptr, nullptr);
                if (n < static_cast<ssize_t>(PKT_LEN)) break;

                uint8_t type = buf[0];
                uint32_t seq;
                std::memcpy(&seq, buf + 1, 4);
                seq = ntohl(seq);
                uint8_t group_offset = buf[5];
                uint8_t group_size   = buf[6];
                const uint8_t *payload = buf + HEADER_LEN;

                uint32_t group_base = (type == TYPE_FEC) ? seq :
                                      (seq >= group_offset ? seq - group_offset : 0);

                if (type == TYPE_DATA) {
                    if (seq < MAX_FRAMES && !frames[seq].present) {
                        std::memcpy(frames[seq].payload, payload, PAYLOAD_LEN);
                        frames[seq].present = true;

                        output_frame(seq, frames, g_total_frames, player_fd, player_addr);

                        int recovered = try_fec_recovery(group_base, group_size, frames, fec_groups);
                        if (recovered >= 0) {
                            output_frame(static_cast<uint32_t>(recovered), frames, g_total_frames, player_fd, player_addr);
                        }
                    }
                } else if (type == TYPE_FEC) {
                    if (group_base < MAX_FRAMES && !fec_groups[group_base].present) {
                        std::memcpy(fec_groups[group_base].parity, payload, PAYLOAD_LEN);
                        fec_groups[group_base].group_base = group_base;
                        fec_groups[group_base].group_size = group_size;
                        fec_groups[group_base].present    = true;

                        int recovered = try_fec_recovery(group_base, group_size, frames, fec_groups);
                        if (recovered >= 0) {
                            output_frame(static_cast<uint32_t>(recovered), frames, g_total_frames, player_fd, player_addr);
                        }
                    }
                }
            }
        }

        // --- Smart NACK sweep -------------------------------------------------
        // Runs every tick (poll times out after 1ms even with no traffic).
        // Walks only the window of frames that are "due" (expected send time
        // has passed) and not yet resolved.
        double now = now_sec();
        uint32_t upper = 0;
        {
            double elapsed = now - g_t0;
            if (elapsed > 0) {
                uint32_t by_time = static_cast<uint32_t>(elapsed / FRAME_INTERVAL_S) + 1;
                upper = std::min(by_time, static_cast<uint32_t>(g_total_frames));
            }
        }

        for (uint32_t seq = sweep_from; seq < upper && seq < MAX_FRAMES; ++seq) {
            FrameSlot &f = frames[seq];

            if (f.output) {
                f.resolved = true;
            } else if (f.present && !f.output) {
                // Present but not yet output happens only if seq >= g_total_frames
                // guard tripped or similar edge case; treat as resolved to keep
                // the sweep window bounded.
                f.resolved = true;
            } else {
                double expected_send_time = g_t0 + seq * FRAME_INTERVAL_S;
                double deadline = expected_send_time + g_delay_s;
                double missing_for = now - expected_send_time;
                double time_to_deadline = deadline - now;

                if (time_to_deadline <= 0) {
                    // Deadline has passed and frame never arrived: unrecoverable miss.
                    f.resolved = true;
                } else if (!f.nack_sent &&
                           missing_for >= NACK_MISSING_THRESHOLD_S &&
                           time_to_deadline > NACK_MIN_DEADLINE_MARGIN_S) {
                    uint8_t nbuf[NACK_PKT_LEN];
                    nbuf[0] = TYPE_NACK;
                    uint32_t nseq = htonl(seq);
                    std::memcpy(nbuf + 1, &nseq, 4);
                    sendto(nack_fd, nbuf, NACK_PKT_LEN, 0,
                           reinterpret_cast<sockaddr*>(&nack_addr), sizeof(nack_addr));
                    f.nack_sent = true;
                }
            }

            // Advance the window's left edge only while contiguous frames are resolved.
            if (seq == sweep_from && f.resolved) {
                ++sweep_from;
            }
        }
    }

    close(in_fd);
    close(player_fd);
    close(nack_fd);
    return 0;
}