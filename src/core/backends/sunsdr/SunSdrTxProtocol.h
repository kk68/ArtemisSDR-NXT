#pragma once

#include "SunSdrProtocol.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace AetherSDR::sunsdr {

enum class HfTxAntenna {
    A2,
    A3,
    DirectDac,
};

enum class ConfigProfile {
    Wide,
    NarrowFm,
    BroadcastFm,
};

struct TxCommandDatagram {
    Command command{};
    std::vector<std::uint8_t> bytes;
};

// TX0 safety gate. There is deliberately no environment-variable bypass:
// only the future operator-authorized TX4 path may release this inhibit.
class SunSdrTxInhibit final {
public:
    [[nodiscard]] static bool active() noexcept;

private:
    friend class SunSdrTxInhibitTestAccess;
    static std::atomic_bool s_active;
};

class ISunSdrTxTransport {
public:
    virtual ~ISunSdrTxTransport() = default;
    [[nodiscard]] virtual bool isNetworkCapable() const noexcept = 0;
    virtual bool submit(const TxCommandDatagram& datagram) = 0;
};

[[nodiscard]] TxCommandDatagram encodeMox(bool asserted);
[[nodiscard]] TxCommandDatagram encodeTxFrequency(double displayedCarrierHz);
[[nodiscard]] std::array<TxCommandDatagram, 2> encodeHfTxAntenna(HfTxAntenna antenna);
[[nodiscard]] TxCommandDatagram encodeDrive(std::uint8_t rawDrive);
[[nodiscard]] TxCommandDatagram encodeExternalPa(bool enabled);
[[nodiscard]] TxCommandDatagram encodeConfigBlock(
    bool receiveState, ConfigProfile profile = ConfigProfile::Wide);
[[nodiscard]] std::optional<bool> decodeHardwarePtt(
    std::span<const std::uint8_t> datagram) noexcept;

} // namespace AetherSDR::sunsdr
