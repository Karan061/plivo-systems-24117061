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

constexpr size_t PAYLOAD_LEN = 160;
constexpr size_t HEADER_LEN  = 8;
constexpr size_t PKT_LEN     = HEADER_LEN + PAYLOAD_LEN;
constexpr size_t MAX_FRAMES  = 16384;

constexpr uint8_t TYPE_DATA = 0x01;
constexpr uint8_t TYPE_FEC  = 0x02;
constexpr uint8_t TYPE_NACK = 0x03;

struct FrameSlot {
    uint8_t payload[PAYLOAD_LEN];
    bool present{false};
    bool output{false};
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

static void send_nack(uint32_t seq, int feedback_fd, const sockaddr_in& feedback_addr) {
    uint8_t pkt[8];
    pkt[0] = TYPE_NACK;
    uint32_t nseq = htonl(seq);
    std::memcpy(pkt + 1, &nseq, 4);
    pkt[5] = 0; pkt[6] = 0; pkt[7] = 0;
    sendto(feedback_fd, pkt, 8, 0,
           reinterpret_cast<const sockaddr*>(&feedback_addr), sizeof(feedback_addr));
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

    // 3. Feedback socket to relay (port 47003)
    int feedback_fd = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in feedback_addr{};
    feedback_addr.sin_family = AF_INET;
    feedback_addr.sin_port = htons(47003);
    feedback_addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    double end_time = g_t0 + g_duration_s + g_delay_s + 1.0;
    std::vector<double> nack_sent_time(MAX_FRAMES, 0.0);
    int next_output = 0;

    pollfd pfd;
    pfd.fd = in_fd;
    pfd.events = POLLIN;

    while (now_sec() < end_time) {
        int ready = poll(&pfd, 1, 1);

        if (ready > 0 && (pfd.revents & POLLIN)) {
            uint8_t buf[2048];
            ssize_t n = recvfrom(in_fd, buf, sizeof(buf), 0, nullptr, nullptr);
            if (n >= static_cast<ssize_t>(PKT_LEN)) {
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

        double t = now_sec();

        // Advance next_output past frames already output or expired
        while (next_output < g_total_frames && 
              (frames[next_output].output || t > (g_t0 + g_delay_s + next_output * 0.020))) {
            next_output++;
        }

        // --- Smart Gated NACK Sweep ---
        for (int i = next_output; i < g_total_frames && i < next_output + 32; ++i) {
            if (frames[i].present || frames[i].output) continue;

            double deadline = g_t0 + g_delay_s + i * 0.020;
            double time_left = deadline - t;
            double expected_arrival = g_t0 + i * 0.020;

            // Wait 25ms past expected arrival so FEC parity can fix single drops first.
            // Only send NACK if FEC didn't fix it AND we still have >= 20ms RTT headroom.
            if ((t - expected_arrival) > 0.025 && time_left > 0.020) {
                if (nack_sent_time[i] == 0.0 || (t - nack_sent_time[i]) > 0.035) { // 35ms re-NACK throttle
                    send_nack(static_cast<uint32_t>(i), feedback_fd, feedback_addr);
                    nack_sent_time[i] = t;
                }
            }
        }
    }

    close(in_fd);
    close(player_fd);
    close(feedback_fd);
    return 0;
}