// anan_protocol_test — byte-exact checks on the Protocol 2 codec for the
// Orion MkII (ANAN-7000DLE). Socket-free. Expected values cite the Thetis
// lines NereusSDR verified them against (tests/tst_p2_codec_orionmkii.cpp,
// tests/tst_alex_filter_map.cpp) and the TAPR gateware where noted.

#include "core/backends/anan/AnanProtocol.h"

#include <array>
#include <complex>
#include <cmath>
#include <cstdio>
#include <string>

using namespace AetherSDR::anan;

namespace {

int g_failed = 0;

void check(bool ok, const char* name, const std::string& detail = {})
{
    std::printf("[%s] %s%s%s\n", ok ? " OK " : "FAIL", name,
                detail.empty() ? "" : " — ", detail.c_str());
    if (!ok) { ++g_failed; }
}

std::uint32_t be32(const std::uint8_t* p)
{
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16)
         | (std::uint32_t(p[2]) << 8) | std::uint32_t(p[3]);
}

void testGeneral()
{
    CommandState s;
    std::array<std::uint8_t, kGeneralPacketSize> buf{};
    composeGeneral(s, buf);
    // network.c:826 — command byte; sequence left for the caller
    check(buf[4] == 0x00 && buf[0] == 0 && buf[1] == 0 && buf[2] == 0 && buf[3] == 0,
          "general: command 0, sequence unstamped");
    // network.c:839 — port base 1025 big-endian 0x04 0x01
    check(buf[5] == 0x04 && buf[6] == 0x01, "general: Rx-specific port 1025");
    check(buf[17] == 0x04 && buf[18] == 0x0b, "general: DDC0 IQ port 1035");
    // network.c:896 — phase-word bit; General_CC.v:141 watchdog; :146 PA; :151 Alex
    check(buf[37] == 0x08, "general: byte 37 phase-word bit");
    check(buf[38] == 0x01, "general: watchdog armed by default");
    check(buf[58] == 0x00, "general: PA disabled by default");
    check(buf[59] == 0x03, "general: both Alex boards enabled");
    s.paEnabled = true;
    s.watchdog = false;
    composeGeneral(s, buf);
    check(buf[58] == 0x01 && buf[38] == 0x00, "general: PA enable and watchdog bits follow state");
}

void testHighPriority()
{
    CommandState s;
    std::array<std::uint8_t, kHighPriorityPacketSize> buf{};
    composeHighPriority(s, buf);
    // network.c:924-925
    check((buf[4] & 0x03) == 0, "high-priority: run and PTT clear at rest");
    s.running = true;
    s.ptt = true;
    composeHighPriority(s, buf);
    check((buf[4] & 0x03) == 0x03, "high-priority: run and PTT set");
    s.cwx = true; s.dot = true; s.dash = true;
    composeHighPriority(s, buf);
    check(buf[5] == 0x07, "high-priority: CWX/dot/dash bits (network.c:931-933)");

    // network.c:936-1005 — RX0 phase word with unity factor
    CommandState f;
    f.rxFreqHz[0] = 14'200'000ULL;
    f.txFreqHz = 7'100'000ULL;
    composeHighPriority(f, buf);
    const std::uint32_t expectedRx =
        static_cast<std::uint32_t>((14'200'000.0 * 4294967296.0) / 122880000.0);
    check(be32(&buf[9]) == expectedRx, "high-priority: RX0 phase word",
          std::to_string(be32(&buf[9])) + " vs " + std::to_string(expectedRx));
    const std::uint32_t expectedTx =
        static_cast<std::uint32_t>((7'100'000.0 * 4294967296.0) / 122880000.0);
    check(be32(&buf[329]) == expectedTx, "high-priority: TX phase word at 329");
    // DDC2 slot is bytes 17..20 (the 7000DLE's primary RX)
    f.rxFreqHz[2] = 7'262'000ULL;
    composeHighPriority(f, buf);
    check(be32(&buf[17]) == hzToPhaseWord(7'262'000ULL, 1.0), "high-priority: DDC2 phase word at 17");

    // setup.cs:14036-14050 — correction factor moves the word
    CommandState g = f;
    g.freqCorrectionFactor = 0.9999995;
    std::array<std::uint8_t, kHighPriorityPacketSize> bufB{};
    composeHighPriority(g, bufB);
    check(be32(&bufB[9]) < be32(&buf[9]) && be32(&bufB[329]) < be32(&buf[329]),
          "high-priority: correction factor below 1 lowers both phase words");

    // PureSignal override network.c:936-945: DDC0/1 take the TX frequency while keyed
    CommandState ps = f;
    ps.ptt = true; ps.pureSignalRun = true;
    composeHighPriority(ps, buf);
    check(be32(&buf[9]) == expectedTx && be32(&buf[13]) == expectedTx
              && be32(&buf[17]) == hzToPhaseWord(7'262'000ULL, 1.0),
          "high-priority: PureSignal keyed override on DDC0/1 only");

    // network.c:1014, 1037-1038, 1055-1057
    CommandState m;
    m.driveLevel = 200;
    m.rx1Preamp = true; m.rxPreamp[0] = true;
    m.rxStepAttn[0] = 20; m.rxStepAttn[1] = 10;
    composeHighPriority(m, buf);
    check(buf[345] == 200, "high-priority: drive level at 345");
    check(buf[1403] == 0x03, "high-priority: preamp bits at 1403");
    check(buf[1443] == 20 && buf[1442] == 10, "high-priority: ADC0 att at 1443, ADC1 at 1442");
    // pihpsdr new_protocol.c: if (xmit && local_pa_enabled) both park at 31 dB.
    m.mox = true; m.paEnabled = true;
    composeHighPriority(m, buf);
    check(buf[1443] == 31 && buf[1442] == 31,
          "high-priority: both ADC attenuators park at 31 dB while keyed with the PA");
    m.paEnabled = false;
    composeHighPriority(m, buf);
    check(buf[1443] == 20 && buf[1442] == 10,
          "high-priority: keyed with the PA disabled keeps the receive attenuation");
    m.paEnabled = true; m.pureSignalRun = true; m.psFeedbackAttDb = 12;
    composeHighPriority(m, buf);
    check(buf[1443] == 12 && buf[1442] == 31,
          "high-priority: PureSignal keyed puts the feedback attenuation on ADC0, ADC1 stays parked");
    m.mox = false;
    composeHighPriority(m, buf);
    check(buf[1443] == 20, "high-priority: PureSignal unkeyed leaves the receive attenuation alone");
}

void testAlexRegisters()
{
    // netInterface.c:479-485 — independent RX/TX antenna bits 24..26
    CommandState s;
    s.rxAntenna = 2; s.txAntenna = 3;
    std::array<std::uint8_t, kHighPriorityPacketSize> buf{};
    composeHighPriority(s, buf);
    check((buf[1432] & 0x07) == 0x02, "alex0: RX ANT2 -> bit 25");
    check((buf[1428] & 0x07) == 0x04, "alex1: TX ANT3 -> bit 26");

    // console.cs:6830 — HPF 13 MHz -> reg bit 1 -> byte 1435 bit 1
    CommandState h;
    h.hpfBits = 0x01; h.lpfBitsRx = 0x01; h.rxAntenna = 1;
    composeHighPriority(h, buf);
    check((buf[1435] & 0x02) != 0, "alex0: 13 MHz HPF bit");
    check((be32(&buf[1432]) & (1u << 20)) != 0, "alex0: 30/20m LPF bit 20 while receiving");

    // Bits 8-11 lock: network.h:279-282 + netInterface.c:479-481 (non-MkII form)
    struct Case { int rxOnly; bool rxOut; std::uint32_t expected; };
    const Case cases[] = {
        {0, false, 0u}, {1, false, 1u << 10}, {2, false, 1u << 9}, {3, false, 1u << 8},
        {0, true, 1u << 11}, {1, true, (1u << 10) | (1u << 11)},
        {2, true, (1u << 9) | (1u << 11)}, {3, true, (1u << 8) | (1u << 11)},
    };
    bool allOk = true;
    for (const Case& c : cases) {
        CommandState t;
        t.mkiiBpf = false; t.rxOnlyAntenna = c.rxOnly; t.rxOut = c.rxOut;
        allOk = allOk && ((buildAlex0(t) & (0xFu << 8)) == c.expected);
    }
    check(allOk, "alex0: RX-only mux bits 8-11 byte lock (legacy relay form)");

    // Issue #257 MkII relay split: netInterface.c:461-477
    struct Split { bool mkii; int rxOnly; bool rxOut; bool mox; std::uint32_t expected; };
    const Split splits[] = {
        {false, 2, true, false, 1u << 11},
        {true,  0, false, false, 0u},
        {true,  1, true, false, 1u << 11},   // EXT2 -> RL17
        {true,  2, true, false, 1u << 14},   // EXT1 -> RL22 (the bug fix)
        {true,  3, true, false, 1u << 14},
        {true,  2, true, true,  1u << 11},   // any TX -> RL17
        {true,  0, true, false, 1u << 14},
    };
    allOk = true;
    for (const Split& c : splits) {
        CommandState t;
        t.mkiiBpf = c.mkii; t.rxOnlyAntenna = c.rxOnly; t.rxOut = c.rxOut; t.mox = c.mox;
        allOk = allOk && ((buildAlex0(t) & ((1u << 11) | (1u << 14))) == c.expected);
    }
    check(allOk, "alex0: MkII BPF relay split (NereusSDR #257)");

    // MOX: Alex0 bits 27+18, Alex1 bits 18+8 and never 27 (G2E bench fix)
    CommandState k;
    k.mox = true; k.lpfBitsRx = 0x08; k.lpfBitsTx = 0x02;
    const std::uint32_t a0 = buildAlex0(k);
    const std::uint32_t a1 = buildAlex1(k);
    check((a0 & (1u << 27)) && (a0 & (1u << 18)), "alex0: T/R relay and trx_status while keyed");
    check((a1 & (1u << 18)) && (a1 & (1u << 8)) && !(a1 & (1u << 27)),
          "alex1: trx_status and rx2_gnd while keyed, no T/R bit");
    check((a0 & (1u << 21)) && !(a0 & (1u << 23)), "alex0: keyed low-pass follows the TX word");
    check((a1 & (1u << 21)), "alex1: transmit low-pass from the TX word");

    // Alex1 HPF mirror drops the bypass bit unless ADC1 has its own decision
    CommandState b;
    b.hpfBits = 0x20;
    check((buildAlex1(b) & (1u << 12)) == 0, "alex1: bypass not mirrored from ADC0");
    b.hpfBitsAdc1 = 0x20;
    check((buildAlex1(b) & (1u << 12)) != 0, "alex1: ADC1's own bypass decision is emitted");
}

void testRxTxSpecific()
{
    CommandState s;
    std::array<std::uint8_t, kRxSpecificPacketSize> rx{};
    composeRxSpecific(s, rx);
    check(rx[4] == 2, "rx-specific: two ADCs (Orion.v:630)");
    check(rx[5] == 0x07 && rx[6] == 0x07, "rx-specific: dither/random default on (network.c:1080-1090)");
    check(rx[7] == 0x00, "rx-specific: no DDC enabled by default");
    s.ddcEnable[2] = true; s.ddcRateKhz[2] = 192; s.ddcAdc[2] = 0;
    s.dither = {false, false, false}; s.random = {false, false, false};
    s.ddcSync = 0x02;
    composeRxSpecific(s, rx);
    check(rx[7] == 0x04, "rx-specific: DDC2 enable bit");
    check(rx[5] == 0 && rx[6] == 0, "rx-specific: dither/random off");
    check(rx[17 + 12 + 1] == 0x00 && rx[17 + 12 + 2] == 192 && rx[17 + 12 + 5] == 24,
          "rx-specific: DDC2 block at 29: rate 192 kHz BE, 24 bits (Rx_specific_C&C.v)");
    check(rx[1363] == 0x02, "rx-specific: sync byte at 1363");

    std::array<std::uint8_t, kTxSpecificPacketSize> tx{};
    CommandState t;
    t.txStepAttn = {5, 7, 9};
    t.cwSidetoneFreq = 600; t.cwKeyerSpeed = 25; t.cwHangDelay = 300;
    t.micControl = 0x02;
    composeTxSpecific(t, tx);
    check(tx[4] == 1, "tx-specific: one DAC");
    check(tx[59] == 5 && tx[58] == 7 && tx[57] == 9, "tx-specific: TX att per ADC (network.c:1238-1242)");
    t.paEnabled = true;
    composeTxSpecific(t, tx);
    check(tx[59] == 31 && tx[58] == 31 && tx[57] == 9,
          "tx-specific: PA enabled parks ADC0/ADC1 at 31 dB for the keyed interval (pihpsdr)");
    t.pureSignalRun = true; t.psFeedbackAttDb = 12;
    composeTxSpecific(t, tx);
    check(tx[59] == 12 && tx[58] == 31, "tx-specific: PureSignal keyed ADC0 attenuation is the feedback level control");
    t.pureSignalRun = false;
    t.paEnabled = false;
    check(tx[7] == 0x02 && tx[8] == 0x58, "tx-specific: sidetone 600 Hz BE");
    check(tx[9] == 25 && tx[11] == 0x01 && tx[12] == 0x2c, "tx-specific: speed and hang delay");
    check(tx[14] == 0 && tx[15] == 192, "tx-specific: TX rate 192 kHz");
    check(tx[17] == 7, "tx-specific: CW edge length default 7 (create_rnet:1454)");
    check(tx[50] == 0x02, "tx-specific: mic control byte 50");
}

void testAlexFilterMap()
{
    using namespace alex;
    // console.cs:6830-6942
    check(computeHpf(1.0) == 0x20 && computeHpf(3.5) == 0x10 && computeHpf(7.0) == 0x08
              && computeHpf(10.0) == 0x04 && computeHpf(14.1) == 0x01
              && computeHpf(28.0) == 0x02 && computeHpf(50.0) == 0x40,
          "alex map: legacy high-pass ladder");
    // console.cs:6953-7067 — the 7000DLE's band-pass bank
    check(computeBpf1(1.5) == 0x10 && computeBpf1(2.1) == 0x08 && computeBpf1(5.5) == 0x04
              && computeBpf1(11.0) == 0x01 && computeBpf1(22.0) == 0x02
              && computeBpf1(35.0) == 0x40 && computeBpf1(61.44) == 0x40,
          "alex map: MkII band-pass edges");
    check(computeBpf1(1.0) == 0x20 && computeBpf1(1.4999) == 0x20
              && computeBpf1(61.45) == 0x20 && computeBpf1(70.0) == 0x20,
          "alex map: MkII band-pass bypass outside the bank");
    check(computeBpf1(7.262) == 0x04 && computeHpf(7.262) == 0x08,
          "alex map: 40 m selects the 40/30 BPF, not the legacy 6.5 MHz HPF");
    // console.cs:7168-7234
    check(computeLpf(1.9) == 0x08 && computeLpf(3.8) == 0x04 && computeLpf(7.1) == 0x02
              && computeLpf(14.1) == 0x01 && computeLpf(21.0) == 0x40
              && computeLpf(28.0) == 0x20 && computeLpf(50.0) == 0x10,
          "alex map: transmit low-pass ladder");
    check(computeLpf(2.0) == 0x04 && computeLpf(29.7) == 0x10, "alex map: low-pass exact edges");
    // console.cs:15487-15498
    check(receiveLpfFrequencyMhz(7.1, 14.2, true, false) == 14.2
              && receiveLpfFrequencyMhz(7.1, 14.2, false, false) == 7.1
              && receiveLpfFrequencyMhz(7.1, 14.2, true, true) == 7.1,
          "alex map: shared receive low-pass follows the higher receiver");
}

void testDdcAssignment()
{
    // console.cs:8244-8302 — stream 0 on DDC2, stream 1 on DDC3
    CommandState s;
    std::array<SliceConfig, 5> slices{};
    slices[0].live = true; slices[0].sampleRateHz = 192000; slices[0].antennaIndex = 1;
    slices[1].live = true; slices[1].sampleRateHz = 96000;  slices[1].antennaIndex = 4;
    DdcAssignment a = assignDdcs(s, slices);
    check(a.ddcEnable == 0x0C && a.syncEnable == 0 && a.nDdc == 2, "ddc: RX1 on DDC2, RX2 on DDC3");
    check(a.rate[2] == 192000 && a.rate[3] == 96000, "ddc: per-DDC rates");
    check(((a.adcCtrl1 >> 4) & 3) == 0 && ((a.adcCtrl1 >> 6) & 3) == 1,
          "ddc: ANT1 stays on ADC0, EXT1 lands on ADC1");
    check(a.streamDdc[0] == 2 && a.streamDdc[1] == 3, "ddc: stream table published");

    CommandState state;
    applyAssignment(state, a);
    check(state.ddcEnable[2] && state.ddcEnable[3] && !state.ddcEnable[0]
              && state.ddcRateKhz[2] == 192 && state.ddcRateKhz[3] == 96
              && state.ddcAdc[3] == 1 && state.ddcAdc[2] == 0,
          "ddc: assignment loads into the command state");

    // console.cs:8265-8274 — PureSignal keeps DDC1 out of the enable mask (PR #293)
    CommandState ps;
    ps.pureSignalRun = true; ps.mox = true;
    std::array<SliceConfig, 5> one{};
    one[0].live = true; one[0].sampleRateHz = 192000;
    a = assignDdcs(ps, one);
    check(a.ddcEnable == 0x05 && (a.syncEnable & 0x02) && a.rate[0] == 192000
              && a.rate[1] == 192000 && (a.adcCtrl1 & 0x0C) == 0x08
              && a.psFwdDdc == 0 && a.psRevDdc == 1,
          "ddc: PureSignal pair on DDC0/DDC1 synced, DDC1 -> ADC2");

    // console.cs:8290-8291 — diversity migrates stream 0 to the pair
    CommandState dv;
    dv.diversity = true;
    a = assignDdcs(dv, one);
    check(a.ddcEnable == 0x01 && (a.syncEnable & 0x02) && a.streamDdc[0] == 0
              && a.rate[0] == 192000 && a.rate[1] == 192000 && a.rate[2] == 0
              && (a.adcCtrl1 & 0x0f) == 0x04,
          "ddc: diversity pair on DDC0/DDC1, DDC0 -> ADC0, DDC1 -> ADC1");

    // The combiner (pihpsdr rx_add_div_iq_samples): reference plus the other
    // stream scaled and rotated.
    {
        const float ref[4] = {1.0F, 0.0F, 0.0F, 1.0F};
        const float other[4] = {1.0F, 0.0F, 0.0F, 1.0F};
        std::complex<float> out[2];
        combineDiversity(ref, other, 2, 1.0F, 0.0F, out);          // 0 dB, 0 deg: sum
        check(std::abs(out[0] - std::complex<float>(2.0F, 0.0F)) < 1e-6F
                  && std::abs(out[1] - std::complex<float>(0.0F, 2.0F)) < 1e-6F,
              "diversity: equal gain in phase adds the streams");
        combineDiversity(ref, other, 2, -1.0F, 0.0F, out);         // 180 deg: cancels
        check(std::abs(out[0]) < 1e-6F && std::abs(out[1]) < 1e-6F,
              "diversity: 180 degrees nulls an identical signal");
        combineDiversity(ref, other, 2, 0.0F, 0.5F, out);          // -6 dB at 90 deg
        check(std::abs(out[0] - std::complex<float>(1.0F, 0.5F)) < 1e-6F
                  && std::abs(out[1] - std::complex<float>(-0.5F, 1.0F)) < 1e-6F,
              "diversity: gain and phase rotate the second stream onto the first");
    }
}

void testDiscovery()
{
    const auto req = discoveryRequest();
    check(req.size() == 60 && req[4] == 0x02 && req[0] == 0 && req[59] == 0,
          "discovery: 60-byte request with command 2 (sdr_receive.v)");

    // sdr_receive.v ST_SETIP: [4]=3, [5..10] MAC, [11..14] IPv4 big-endian.
    {
        const std::array<std::uint8_t, 6> mac{0x68, 0x27, 0x19, 0x96, 0xA5, 0x48};
        const auto set = setIpRequest(mac, 0x0A0A1E64u);   // 10.10.30.100
        check(set.size() == 60 && set[4] == 0x03
                  && set[5] == 0x68 && set[10] == 0x48
                  && set[11] == 10 && set[12] == 10 && set[13] == 30 && set[14] == 100
                  && set[15] == 0 && set[0] == 0,
              "set-ip: command 3 with the MAC and the address (sdr_receive.v ST_SETIP)");
        const auto dhcp = setIpRequest(mac, 0u);
        check(dhcp[11] == 0 && dhcp[12] == 0 && dhcp[13] == 0 && dhcp[14] == 0,
              "set-ip: 0.0.0.0 asks for DHCP (network.v static_ip_assigned)");
    }

    // sdr_send.v:177-181 for a 7000DLE on FW 2.2.3: {0,0,0,0, 02, MAC, 05, 44, 22, 0*6, 8, 1, 0, 3}
    std::array<std::uint8_t, 60> reply{};
    reply[4] = 0x02;
    const std::uint8_t mac[6] = {0x00, 0x1c, 0xc0, 0xa2, 0x13, 0xdd};
    for (int i = 0; i < 6; ++i) { reply[5 + i] = mac[i]; }
    reply[11] = 0x05; reply[12] = 44; reply[13] = 22; reply[20] = 8; reply[21] = 1; reply[23] = 3;
    const auto parsed = parseDiscoveryReply(reply);
    check(parsed.has_value() && parsed->isOrionMkII() && !parsed->isRunning()
              && parsed->protocolVersion == 44 && parsed->codeVersion == 22
              && parsed->betaVersion == 3 && parsed->ddcCount == 8 && parsed->mac[5] == 0xdd,
          "discovery: 7000DLE reply parsed (board 5, FW 2.2.3, 8 DDCs)");
    reply[4] = 0x03;
    check(parseDiscoveryReply(reply)->isRunning(), "discovery: status 3 means already owned");
    reply[4] = 0x07;
    check(!parseDiscoveryReply(reply).has_value(), "discovery: unknown status rejected");
    std::array<std::uint8_t, 30> shortReply{};
    check(!parseDiscoveryReply(shortReply).has_value(), "discovery: short packet rejected");
}

void testStreams()
{
    // DDC IQ: 16-byte header, 238 x int24 pairs, sequence resets with run
    std::array<std::uint8_t, kDdcIqPacketSize> pkt{};
    pkt[0] = 0; pkt[1] = 0; pkt[2] = 0x01; pkt[3] = 0x02;   // seq 258
    pkt[12] = 0; pkt[13] = 24; pkt[14] = 0; pkt[15] = 238;
    // sample 0: I = +0x400000 (0.5), Q = -0x400000 (-0.5)
    pkt[16] = 0x40; pkt[17] = 0x00; pkt[18] = 0x00;
    pkt[19] = 0xC0; pkt[20] = 0x00; pkt[21] = 0x00;
    // sample 237: I = 0x7FFFFF (~1.0)
    const std::size_t last = 16 + 237 * 6;
    pkt[last] = 0x7F; pkt[last + 1] = 0xFF; pkt[last + 2] = 0xFF;
    DdcIqPacket iq;
    check(decodeDdcIqPacket(pkt, iq) && iq.sequence == 258 && iq.samples == 238,
          "ddc iq: header decoded");
    check(std::fabs(iq.iq[0] - 0.5f) < 1e-6f && std::fabs(iq.iq[1] + 0.5f) < 1e-6f
              && iq.iq[2 * 237] > 0.999f,
          "ddc iq: int24 BE to float, sign extended (network.c:790-806)");
    std::array<std::uint8_t, 100> bad{};
    check(!decodeDdcIqPacket(bad, iq), "ddc iq: wrong size rejected");

    // Sync de-interleave: two streams alternate sample by sample
    DdcIqPacket mixed;
    mixed.samples = 238;
    for (int i = 0; i < 238; ++i) {
        mixed.iq[static_cast<std::size_t>(2 * i)]     = static_cast<float>(i % 2);       // stream id
        mixed.iq[static_cast<std::size_t>(2 * i + 1)] = static_cast<float>(i / 2) * 0.001f; // sample index
    }
    std::array<float, 238 * 2> split{};
    deinterleaveSyncStreams(mixed, 2, split);
    bool ok = true;
    for (int i = 0; i < 119; ++i) {
        ok = ok && split[static_cast<std::size_t>(2 * i)] == 0.0f
                && split[static_cast<std::size_t>(2 * (119 + i))] == 1.0f
                && std::fabs(split[static_cast<std::size_t>(2 * i + 1)] - i * 0.001f) < 1e-6f;
    }
    check(ok, "ddc iq: synchronized streams de-interleaved (router.c:91-103)");

    // Status packet: 4-byte seq then 56-byte body
    std::array<std::uint8_t, kStatusPacketSize> st{};
    st[3] = 9;
    st[4] = 0x05;             // PTT + dash
    st[5] = 0x02;             // ADC1 overload
    st[4 + 10] = 0x03; st[4 + 11] = 0xE8;   // fwd 1000
    st[4 + 18] = 0x00; st[4 + 19] = 0x2A;   // rev 42
    st[4 + 45] = 0x0C; st[4 + 46] = 0x00;   // supply
    st[4 + 53] = 0x01; st[4 + 54] = 0x00;   // user adc0
    const auto status = decodeStatusPacket(st);
    check(status && status->sequence == 9 && status->ptt && status->dash && !status->dot
              && status->adcOverload == 0x02 && status->forwardPower == 1000
              && status->reversePower == 42 && status->supplyVolts == 0x0C00
              && status->userAdc0 == 0x0100,
          "status: PTT, overload, forward/reverse, supply, user ADC0 (network.c:686-748)");

    // Mic: 132 bytes, int16 BE
    std::array<std::uint8_t, kMicPacketSize> mic{};
    mic[3] = 1; mic[4] = 0x40; mic[5] = 0x00; mic[6] = 0xC0; mic[7] = 0x00;
    std::uint32_t seq = 0;
    std::array<float, kMicSamplesPerPacket> samples{};
    check(decodeMicPacket(mic, seq, samples) && seq == 1
              && std::fabs(samples[0] - 0.5f) < 1e-6f && std::fabs(samples[1] + 0.5f) < 1e-6f,
          "mic: 64 x int16 BE decoded");

    // DUC IQ: seq + 240 x int24 pairs, ±8388607 clamp, zero padding
    std::array<float, 6> iqIn = {0.5f, -0.5f, 1.5f, -1.5f, 0.0f, 0.0f};
    std::array<std::uint8_t, kDucIqPacketSize> duc{};
    encodeDucIqPacket(0x01020304u, iqIn, duc);
    check(be32(duc.data()) == 0x01020304u, "duc iq: sequence stamped");
    check(duc[4] == 0x3F && duc[5] == 0xFF && duc[6] == 0xFF
              && duc[7] == 0xC0 && duc[8] == 0x00 && duc[9] == 0x01,
          "duc iq: 0.5 -> 0x3FFFFF, -0.5 -> 0xC00001 (deskhpsdr new_protocol.c:2795)");
    check(duc[10] == 0x7F && duc[11] == 0xFF && duc[12] == 0xFF
              && duc[13] == 0x80 && duc[14] == 0x00 && duc[15] == 0x01,
          "duc iq: clamps to ±8388607");
    check(duc[4 + 239 * 6] == 0 && duc[4 + 239 * 6 + 5] == 0, "duc iq: unused samples zero");

    // Round trip: encode then decode through the DDC layout shares the int24 scale
    std::uint8_t seqBuf[4] = {0, 0, 0, 0};
    stampSequence(seqBuf, 0xDEADBEEFu);
    check(be32(seqBuf) == 0xDEADBEEFu, "sequence stamp is big-endian");
}

} // namespace

int main()
{
    std::printf("ANAN Protocol 2 codec test\n\n");
    testGeneral();
    testHighPriority();
    testAlexRegisters();
    testRxTxSpecific();
    testAlexFilterMap();
    testDdcAssignment();
    testDiscovery();
    testStreams();
    std::printf("\n%s\n", g_failed == 0 ? "All tests passed."
                                        : (std::to_string(g_failed) + " test(s) failed.").c_str());
    return g_failed == 0 ? 0 : 1;
}
