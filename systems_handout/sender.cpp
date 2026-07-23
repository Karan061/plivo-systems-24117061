#include <iostream>
#include <vector>
#include <cstring>
#include <cstdint>
#include <cstdlib>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <poll.h>

constexpr size_t PAYLOAD_LEN = 160;
constexpr size_t HEADER_LEN  = 8;
constexpr size_t PKT_LEN     = HEADER_LEN + PAYLOAD_LEN;
constexpr size_t MAX_FRAMES  = 16384;

// Bandwidth overhead knob:
// FEC_GROUP = 2 -> 1.50x total bandwidth (50% overhead)
// FEC_GROUP = 4 -> 1.25x total bandwidth (25% overhead)
constexpr uint8_t FEC_GROUP  = 2;

constexpr uint8_t TYPE_DATA = 0x01;
constexpr uint8_t TYPE_FEC  = 0x02;

constexpr int NACK_RECV_PORT = 47011; // sender listens here for NACKs (via relay)

constexpr uint8_t TYPE_NACK = 0x03;
constexpr size_t NACK_PKT_LEN = 5; // type(1) + seq(4)

struct CachedFrame {
    uint8_t pkt[PKT_LEN];
    bool present{false};
};

static void build_packet(uint8_t *out, uint8_t type, uint32_t seq,
                         uint8_t group_offset, uint8_t group_size,
                         const uint8_t *payload) {
    out[0] = type;
    uint32_t nseq = htonl(seq);
    std::memcpy(out + 1, &nseq, 4);
    out[5] = group_offset;
    out[6] = group_size;
    out[7] = 0; // reserved
    std::memcpy(out + HEADER_LEN, payload, PAYLOAD_LEN);
}

int main() {
    // 1. Bind input socket from harness source (port 47010)
    int in_fd = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in in_addr{};
    in_addr.sin_family = AF_INET;
    in_addr.sin_port = htons(47010);
    in_addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (bind(in_fd, reinterpret_cast<sockaddr*>(&in_addr), sizeof(in_addr)) < 0) {
        std::perror("bind 47010");
        return 1;
    }

    // 2. Socket for sending to relay (port 47001)
    int out_fd = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in relay_addr{};
    relay_addr.sin_family = AF_INET;
    relay_addr.sin_port = htons(47001);
    relay_addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    // 3. Socket for receiving NACKs (from relay's reverse path)
    int nack_fd = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in nack_addr{};
    nack_addr.sin_family = AF_INET;
    nack_addr.sin_port = htons(NACK_RECV_PORT);
    nack_addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (bind(nack_fd, reinterpret_cast<sockaddr*>(&nack_addr), sizeof(nack_addr)) < 0) {
        std::perror("bind NACK_RECV_PORT");
        return 1;
    }

    uint8_t buf[2048];
    uint8_t pkt[PKT_LEN];

    std::vector<std::vector<uint8_t>> group_payloads(FEC_GROUP, std::vector<uint8_t>(PAYLOAD_LEN));
    int group_count = 0;
    uint32_t group_base = 0;

    // Persistent cache of every DATA packet sent, so NACKs can be answered
    // long after the FEC group they belonged to has closed. Indexed by seq.
    static std::vector<CachedFrame> cache(MAX_FRAMES);

    pollfd pfds[2];
    pfds[0].fd = in_fd;
    pfds[0].events = POLLIN;
    pfds[1].fd = nack_fd;
    pfds[1].events = POLLIN;

    while (true) {
        int ready = poll(pfds, 2, 10);
        if (ready <= 0) continue;

        // --- Handle NACKs first: retransmission is latency-critical ---
        if (pfds[1].revents & POLLIN) {
            while (true) {
                uint8_t nbuf[64];
                ssize_t n = recvfrom(nack_fd, nbuf, sizeof(nbuf), MSG_DONTWAIT, nullptr, nullptr);
                if (n < static_cast<ssize_t>(NACK_PKT_LEN)) break;
                if (nbuf[0] != TYPE_NACK) continue;

                uint32_t nseq;
                std::memcpy(&nseq, nbuf + 1, 4);
                uint32_t seq = ntohl(nseq);

                if (seq < MAX_FRAMES && cache[seq].present) {
                    // Resend the exact original packet (correct group_offset/size
                    // travel with it automatically since we cached the full frame).
                    sendto(out_fd, cache[seq].pkt, PKT_LEN, 0,
                           reinterpret_cast<sockaddr*>(&relay_addr), sizeof(relay_addr));
                }
                // If not in cache (evicted / too old / never received from harness),
                // nothing we can do -- receiver's deadline gating already accounted
                // for RTT, so this will simply count as an unrecoverable miss.
            }
        }

        // --- Handle new frames from the harness ---
        if (pfds[0].revents & POLLIN) {
            while (true) {
                ssize_t n = recvfrom(in_fd, buf, sizeof(buf), MSG_DONTWAIT, nullptr, nullptr);
                if (n < static_cast<ssize_t>(4 + PAYLOAD_LEN)) break;

                uint32_t seq;
                std::memcpy(&seq, buf, 4);
                seq = ntohl(seq);
                const uint8_t *payload = buf + 4;

                if (group_count == 0) {
                    group_base = seq;
                }

                std::memcpy(group_payloads[group_count].data(), payload, PAYLOAD_LEN);

                // Transmit DATA packet immediately
                build_packet(pkt, TYPE_DATA, seq,
                             static_cast<uint8_t>(seq - group_base),
                             FEC_GROUP, payload);
                sendto(out_fd, pkt, PKT_LEN, 0,
                       reinterpret_cast<sockaddr*>(&relay_addr), sizeof(relay_addr));

                // Cache it so a later NACK can be answered.
                if (seq < MAX_FRAMES) {
                    std::memcpy(cache[seq].pkt, pkt, PKT_LEN);
                    cache[seq].present = true;
                }

                group_count++;

                // Transmit XOR Parity when group is complete
                if (group_count == FEC_GROUP) {
                    uint8_t fec_payload[PAYLOAD_LEN];
                    std::memcpy(fec_payload, group_payloads[0].data(), PAYLOAD_LEN);
                    for (int i = 1; i < FEC_GROUP; ++i) {
                        for (size_t j = 0; j < PAYLOAD_LEN; ++j) {
                            fec_payload[j] ^= group_payloads[i][j];
                        }
                    }

                    build_packet(pkt, TYPE_FEC, group_base, 0, FEC_GROUP, fec_payload);
                    sendto(out_fd, pkt, PKT_LEN, 0,
                           reinterpret_cast<sockaddr*>(&relay_addr), sizeof(relay_addr));

                    group_count = 0;
                }
            }
        }
    }

    close(in_fd);
    close(out_fd);
    close(nack_fd);
    return 0;
}