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
constexpr uint8_t FEC_GROUP  = 2;
constexpr size_t MAX_FRAMES  = 16384;

constexpr uint8_t TYPE_DATA = 0x01;
constexpr uint8_t TYPE_FEC  = 0x02;
constexpr uint8_t TYPE_NACK = 0x03;

struct FrameCache {
    std::vector<uint8_t> payload;
    uint32_t group_base{0};
    uint8_t group_offset{0};
    bool cached{false};

    FrameCache() : payload(PAYLOAD_LEN, 0) {}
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
    std::vector<FrameCache> cache(MAX_FRAMES);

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

    // 2. Bind feedback socket for NACKs (port 47004)
    int fb_fd = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in fb_addr{};
    fb_addr.sin_family = AF_INET;
    fb_addr.sin_port = htons(47004);
    fb_addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (bind(fb_fd, reinterpret_cast<sockaddr*>(&fb_addr), sizeof(fb_addr)) < 0) {
        std::perror("bind 47004");
        return 1;
    }

    // 3. Socket for sending to relay (port 47001)
    int out_fd = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in relay_addr{};
    relay_addr.sin_family = AF_INET;
    relay_addr.sin_port = htons(47001);
    relay_addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    uint8_t buf[2048];
    uint8_t pkt[PKT_LEN];

    std::vector<std::vector<uint8_t>> group_payloads(FEC_GROUP, std::vector<uint8_t>(PAYLOAD_LEN));
    int group_count = 0;
    uint32_t group_base = 0;

    pollfd pfds[2];
    pfds[0].fd = in_fd;  pfds[0].events = POLLIN;
    pfds[1].fd = fb_fd;  pfds[1].events = POLLIN;

    while (true) {
        int ready = poll(pfds, 2, 10);
        if (ready <= 0) continue;

        // --- Handle incoming frames from harness source ---
        if (pfds[0].revents & POLLIN) {
            ssize_t n = recvfrom(in_fd, buf, sizeof(buf), 0, nullptr, nullptr);
            if (n >= static_cast<ssize_t>(4 + PAYLOAD_LEN)) {
                uint32_t seq;
                std::memcpy(&seq, buf, 4);
                seq = ntohl(seq);
                const uint8_t *payload = buf + 4;

                if (group_count == 0) {
                    group_base = seq;
                }

                if (seq < MAX_FRAMES) {
                    std::memcpy(cache[seq].payload.data(), payload, PAYLOAD_LEN);
                    cache[seq].group_base = group_base;
                    cache[seq].group_offset = static_cast<uint8_t>(seq - group_base);
                    cache[seq].cached = true;
                }

                std::memcpy(group_payloads[group_count].data(), payload, PAYLOAD_LEN);

                // Transmit DATA packet immediately
                build_packet(pkt, TYPE_DATA, seq,
                             static_cast<uint8_t>(seq - group_base),
                             FEC_GROUP, payload);
                sendto(out_fd, pkt, PKT_LEN, 0,
                       reinterpret_cast<sockaddr*>(&relay_addr), sizeof(relay_addr));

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

        // --- Handle incoming NACK retransmission requests ---
        if (pfds[1].revents & POLLIN) {
            ssize_t n = recvfrom(fb_fd, buf, sizeof(buf), 0, nullptr, nullptr);
            if (n >= 5 && buf[0] == TYPE_NACK) {
                uint32_t nack_seq;
                std::memcpy(&nack_seq, buf + 1, 4);
                nack_seq = ntohl(nack_seq);

                if (nack_seq < MAX_FRAMES && cache[nack_seq].cached) {
                    build_packet(pkt, TYPE_DATA, nack_seq,
                                 cache[nack_seq].group_offset,
                                 FEC_GROUP, cache[nack_seq].payload.data());
                    sendto(out_fd, pkt, PKT_LEN, 0,
                           reinterpret_cast<sockaddr*>(&relay_addr), sizeof(relay_addr));
                }
            }
        }
    }

    close(in_fd);
    close(fb_fd);
    close(out_fd);
    return 0;
}