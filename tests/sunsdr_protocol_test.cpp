#include "core/backends/sunsdr/SunSdrProtocol.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace AetherSDR::sunsdr;

static int failures = 0;
static void check(bool condition, const char* message)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

static void put24le(std::uint8_t* out, std::int32_t value)
{
    out[0] = static_cast<std::uint8_t>(value);
    out[1] = static_cast<std::uint8_t>(value >> 8);
    out[2] = static_cast<std::uint8_t>(value >> 16);
}

int main()
{
    const auto query = discoveryQuery();
    check(query[0] == 0x32 && query[1] == 0xff && query[2] == 0
          && query[3] == 0x1a && query[22] == 0xcc && query[23] == 0xe6,
          "discovery query matches the expected byte vector");
    std::array<std::uint8_t, 24> reply{};
    reply[0] = 0x32; reply[1] = 0xff; reply[2] = 1; reply[3] = 0x1a;
    reply[4] = 0x48; reply[5] = 0x02; // decimal 584
    reply[8] = 0x00; reply[9] = 0x00;
    reply[10] = 10; reply[11] = 0; reply[12] = 3; reply[13] = 50;
    reply[18] = 0x51; reply[19] = 0xc3; // 50001, semantics still provisional
    reply[20] = 1; // observed normal flag/version value; NOT a busy marker
    const auto discovered = decodeDiscoveryReply(reply);
    check(discovered && discovered->serialSuffix == 584
          && discovered->serial() == "EED06000000584", "discovery serial decode");
    check(discovered && discovered->advertisedIpv4[0] == 10
          && discovered->advertisedIpv4[3] == 50
          && discovered->controlPort == 50001
          && discovered->flagsOrVersion == 1,
          "discovery address, control port, and flags/version decode");
    reply[3] = 0;
    check(!decodeDiscoveryReply(reply), "invalid discovery signature is rejected");

    const auto start = encodeStart(SampleRate::R312500, 2);
    check(start[0] == 50 && start[28] == 50, "start has eight u32 values of 50");
    check(start[36] == 2 && start[38] == 3 && start[40] == 3,
          "start encodes receiver count and duplicated rate index");
    check(start[42] == 0 && start[49] == 0, "unknown start fields are zeroed");

    const auto rx2On = encodeRx2Enable(true);
    const auto rx2Off = encodeRx2Enable(false);
    check(rx2On.size() == 22 && rx2On[2] == 0x1b && rx2On[18] == 1
          && rx2Off[18] == 0,
          "RX2 topology switch uses Artemis opcode 0x1b and u32 state");
    const auto rx2Frequency = encodeRx2Frequency(7'225'000.0);
    check(rx2Frequency.size() == 26 && rx2Frequency[2] == 0x08
          && rx2Frequency[6] == 1,
          "RX2 tunes COMP[1] without moving RX1's primary VFO");
    const auto rx2Topology = encodeRxTopology(true, 7'200'000.0, 14'200'000.0);
    check(rx2Topology.size() == 29
          && rx2Topology[0].datagram[2] == 0x02
          && rx2Topology[6].datagram[2] == 0x1b
          && rx2Topology[16].datagram[0x36] == 2
          && rx2Topology[19].datagram[6] == 1
          && rx2Topology[19].delayMs == 100
          && rx2Topology[20].datagram[2] == 0x1e
          && rx2Topology[23].datagram[2] == 0x24
          && rx2Topology[24].datagram[2] == 0x20
          && rx2Topology[28].datagram[2] == 0x22,
          "RX2 topology follows the complete proven stop/enable/replay/RX-tail order");

    const auto frequency = encodeFrequency(14'200'000.0);
    const auto command = encodeCommand(Command::CompanionFrequency, 1, frequency);
    check(command.size() == 26 && command[0] == 0x32 && command[1] == 0xff,
          "frequency command geometry and magic");
    check(command[2] == 0x08 && command[6] == 1 && command[10] == 1,
          "frequency command role, receiver and request operation");
    std::vector<std::uint8_t> crcInput = command;
    std::fill(crcInput.begin() + 14, crcInput.begin() + 18, 0);
    const std::uint32_t expectedCrc = crc32(crcInput);
    const std::uint32_t storedCrc = static_cast<std::uint32_t>(command[14])
        | (static_cast<std::uint32_t>(command[15]) << 8)
        | (static_cast<std::uint32_t>(command[16]) << 16)
        | (static_cast<std::uint32_t>(command[17]) << 24);
    check(storedCrc == expectedCrc, "command stores CRC calculated with zero CRC field");
    const auto decodedReply = decodeCommandReply(command);
    check(decodedReply && decodedReply->command == Command::CompanionFrequency
          && decodedReply->receiver == 1 && decodedReply->status == 1,
          "CRC-valid command reply header decodes");
    std::vector<std::uint8_t> corruptReply = command;
    corruptReply.back() ^= 1;
    check(!decodeCommandReply(corruptReply), "corrupt command reply is rejected");

    std::vector<std::uint8_t> iq(kIqDatagramBytes, 0);
    iq[0] = 0x32; iq[1] = 0xff; iq[2] = 0xfe; iq[3] = 0xff;
    iq[4] = 0xb0; iq[5] = 0x04; iq[6] = 0x34; iq[7] = 0x12;
    put24le(iq.data() + 10, 0x123456);
    put24le(iq.data() + 13, -0x234567);
    const auto firstI = decodeIq(iq, ComponentOrder::FirstIsI);
    const auto firstQ = decodeIq(iq, ComponentOrder::FirstIsQ);
    check(firstI && firstQ && firstI->sequence == 0x1234, "valid IQ header decodes");
    check(firstI && firstQ && firstI->samples[0].i == firstQ->samples[0].q
          && firstI->samples[0].q == firstQ->samples[0].i,
          "component-order policy swaps semantic I and Q explicitly");
    iq.resize(iq.size() - 1);
    check(!decodeIq(iq, ComponentOrder::FirstIsQ), "truncated IQ datagram is rejected");

    std::array<std::uint8_t, 34> power{};
    power[0] = 0x32; power[1] = 0xff; power[2] = 0x00; power[3] = 0x1f;
    power[14] = 85; power[16] = 7;
    const auto hfPower = decodePowerTelemetry(power, false);
    check(hfPower && hfPower->forwardAdc == 85 && hfPower->reverseAdc == 7,
          "HF 0x1f/00 telemetry decodes forward and raw reverse ADC fields");
    check(std::abs(forwardPowerWatts(85, 7'299'000.0) - 7.57687) < 0.001,
          "40 m forward ADC uses the measured Artemis calibration");
    power[6] = 0xea; power[7] = 0x02; // 746
    const auto vhfPower = decodePowerTelemetry(power, true);
    check(vhfPower && vhfPower->forwardAdc == 746 && vhfPower->reverseAdc == 0
              && std::abs(forwardPowerWatts(746, 145'000'000.0) - 4.2195) < 0.001,
          "VHF telemetry uses its distinct ADC field and linear calibration");
    power[3] = 0x1e;
    check(!decodePowerTelemetry(power, false),
          "unrelated status datagrams are rejected by the power decoder");

    std::array<std::uint8_t, 22> ptt{};
    ptt[0] = 0x32; ptt[1] = 0xff; ptt[2] = 0x01; ptt[3] = 0x1f;
    ptt[18] = 0x01;
    ptt[21] = 0x01;
    const auto rearPtt = decodeHardwarePttTelemetry(ptt);
    check(rearPtt && rearPtt->rearPtt && !rearPtt->micPtt && rearPtt->txActive,
          "0x1f/01 decodes rear-panel PTT and TX-active status bits");
    ptt[18] = 0x08; ptt[21] = 0;
    const auto micPtt = decodeHardwarePttTelemetry(ptt);
    check(micPtt && !micPtt->rearPtt && micPtt->micPtt && !micPtt->txActive,
          "0x1f/01 decodes the MIC2 PTT button independently");
    ptt[2] = 0;
    check(!decodeHardwarePttTelemetry(ptt),
          "power telemetry is rejected by the hardware-PTT decoder");

    return failures == 0 ? 0 : 1;
}
