#include "captive_dns.h"
#include "mqtt_command.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using wakepc::CommandParseResult;
using wakepc::MqttCommandAssembler;

static CommandParseResult chunk(MqttCommandAssembler& parser, const char* data, int length,
                                int total = 4, int offset = 0, bool retained = false,
                                bool matches = true, bool subscribed = true, uint32_t now = 100) {
    return parser.consume(matches, retained, subscribed,
                          reinterpret_cast<const uint8_t*>(data), length, total, offset, now);
}

static void mqttCommands() {
    MqttCommandAssembler parser;
    assert(chunk(parser, "wake", 4) == CommandParseResult::Ready);
    assert(parser.receivedAt() == 100);
    assert(chunk(parser, "wake", 4, 4, 0, true) == CommandParseResult::Rejected);
    assert(chunk(parser, "wake", 4, 4, 0, false, false) == CommandParseResult::Ignore);
    assert(chunk(parser, "wake", 4, 4, 0, false, true, false) == CommandParseResult::Rejected);
    for (const auto* value : {"Wake", "WAKE", "wak\n", "wake\n", " wake", "\"wake\"", "", "wa"}) {
        assert(chunk(parser, value, static_cast<int>(std::strlen(value)),
                     static_cast<int>(std::strlen(value))) == CommandParseResult::Rejected);
    }
    const char nullByte[] = {'w', 'a', '\0', 'e'};
    assert(chunk(parser, nullByte, 4) == CommandParseResult::Rejected);

    // Every legal split must produce precisely one command, timestamped at its
    // first byte; later chunks have no topic, as in actual ESP-MQTT events.
    for (int split = 1; split < 4; ++split) {
        assert(chunk(parser, "wake", split, 4, 0, false, true, true, 0xfffffff0) == CommandParseResult::Partial);
        assert(chunk(parser, "wake" + split, 4 - split, 4, split,
                     false, false, true, 30) == CommandParseResult::Ready);
        assert(parser.receivedAt() == 0xfffffff0);
        assert(chunk(parser, "e", 1, 4, 3) == CommandParseResult::Ignore);
    }
    assert(chunk(parser, "w", 1) == CommandParseResult::Partial);
    assert(chunk(parser, "a", 1, 4, 1, false, false) == CommandParseResult::Partial);
    assert(chunk(parser, "k", 1, 4, 2, false, false) == CommandParseResult::Partial);
    assert(chunk(parser, "e", 1, 4, 3, false, false) == CommandParseResult::Ready);

    // Reject gaps, changed lengths, null pointers, negatives and oversized
    // fragments without indexing/copying broker-controlled lengths.
    assert(chunk(parser, "w", 1) == CommandParseResult::Partial);
    assert(chunk(parser, "ke", 2, 4, 2) == CommandParseResult::Rejected);
    assert(chunk(parser, "e", 1, 4, 3) == CommandParseResult::Ignore);
    assert(chunk(parser, "w", 1) == CommandParseResult::Partial);
    assert(chunk(parser, "ake", 3, 5, 1) == CommandParseResult::Rejected);
    assert(chunk(parser, nullptr, 4) == CommandParseResult::Rejected);
    assert(chunk(parser, "wake", -1) == CommandParseResult::Rejected);
    assert(chunk(parser, "wake", INT_MAX) == CommandParseResult::Rejected);
    assert(chunk(parser, "wake", 4, INT_MAX) == CommandParseResult::Rejected);
    assert(chunk(parser, "w", 1) == CommandParseResult::Partial);
    assert(chunk(parser, "ake", 3, 4, -1) == CommandParseResult::Rejected);
    assert(chunk(parser, "wa", 2) == CommandParseResult::Partial);
    assert(chunk(parser, "ke", 2, 4, 2, true) == CommandParseResult::Rejected);
    assert(chunk(parser, "wa", 2) == CommandParseResult::Partial);
    parser.reset();
    assert(chunk(parser, "ke", 2, 4, 2) == CommandParseResult::Ignore);
    assert(chunk(parser, "wake", 4) == CommandParseResult::Ready);
}

static const std::vector<uint8_t> kQuestion{
    0x12, 0x34, 0x01, 0x00, 0x00, 0x01, 0, 0, 0, 0, 0, 0,
    7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0,
    0, 1, 0, 1
};

static std::array<uint8_t, 512> question() {
    std::array<uint8_t, 512> packet{};
    std::copy(kQuestion.begin(), kQuestion.end(), packet.begin());
    return packet;
}

static void dnsPackets() {
    auto packet = question();
    const size_t answerLength = wakepc::captiveDnsAnswer(packet.data(), kQuestion.size(), packet.size());
    assert(answerLength == kQuestion.size() + 16);
    assert(packet[0] == 0x12 && packet[1] == 0x34);
    assert(packet[2] == 0x85 && packet[3] == 0);
    assert(packet[4] == 0 && packet[5] == 1 && packet[6] == 0 && packet[7] == 1);
    assert(std::equal(kQuestion.begin() + 12, kQuestion.end(), packet.begin() + 12));
    const uint8_t address[] = {192, 168, 4, 1};
    assert(std::memcmp(packet.data() + answerLength - 4, address, sizeof(address)) == 0);
    assert(wakepc::captiveDnsAnswer(packet.data(), answerLength, packet.size()) == 0); // Ignore responses.

    packet = question();
    packet[kQuestion.size() - 3] = 28; // AAAA: NODATA, never a mismatched IPv4 answer.
    assert(wakepc::captiveDnsAnswer(packet.data(), kQuestion.size(), packet.size()) == kQuestion.size());
    assert(packet[6] == 0 && packet[7] == 0);

    for (size_t truncated = 0; truncated < kQuestion.size(); ++truncated) {
        packet = question();
        assert(wakepc::captiveDnsAnswer(packet.data(), truncated, packet.size()) == 0);
    }
    assert(wakepc::captiveDnsAnswer(nullptr, 29, 512) == 0);
    packet = question();
    assert(wakepc::captiveDnsAnswer(packet.data(), 513, 512) == 0);
    packet = question();
    assert(wakepc::captiveDnsAnswer(packet.data(), kQuestion.size(), kQuestion.size() + 15) == 0);
    packet = question(); packet[5] = 2;
    assert(wakepc::captiveDnsAnswer(packet.data(), kQuestion.size(), packet.size()) == 0);
    packet = question(); packet[7] = 1;
    assert(wakepc::captiveDnsAnswer(packet.data(), kQuestion.size(), packet.size()) == 0);
    packet = question(); packet[9] = 1;
    assert(wakepc::captiveDnsAnswer(packet.data(), kQuestion.size(), packet.size()) == 0);
    packet = question(); packet[2] = 0x09; // Unsupported opcode.
    assert(wakepc::captiveDnsAnswer(packet.data(), kQuestion.size(), packet.size()) == 0);
    packet = question(); packet[12] = 0xc0; packet[13] = 12; // Compression cycle.
    assert(wakepc::captiveDnsAnswer(packet.data(), kQuestion.size(), packet.size()) == 0);
    packet = question(); packet[12] = 64;
    assert(wakepc::captiveDnsAnswer(packet.data(), kQuestion.size(), packet.size()) == 0);
    packet = question(); packet[kQuestion.size() - 1] = 3; // Not class IN.
    assert(wakepc::captiveDnsAnswer(packet.data(), kQuestion.size(), packet.size()) == 0);

    // An EDNS OPT record is safe to omit from a small response; reset ARCOUNT.
    packet = question(); packet[11] = 1;
    assert(wakepc::captiveDnsAnswer(packet.data(), kQuestion.size() + 11, packet.size()) == kQuestion.size() + 16);
    assert(packet[10] == 0 && packet[11] == 0);
}

int main() {
    mqttCommands();
    dnsPackets();
    std::puts("MQTT command and captive DNS protocol tests passed.");
}
