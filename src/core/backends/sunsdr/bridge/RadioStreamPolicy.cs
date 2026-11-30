using System;

namespace Artemis.SunSDR.Bridge;

// Artemis bridge 22f321619a8207de1c0c80a226355910bb8f9159 suppresses RX IQ
// during TX. Telemetry shares that socket and must still reach the client.
// Frame envelope: SunSdrStream::onReadyRead (22-byte PTT, 34/42-byte power).
internal static class RadioStreamPolicy
{
    public static bool ShouldForward(ReadOnlySpan<byte> packet, bool txRecentlyActive)
    {
        if (!txRecentlyActive)
        {
            return true;
        }

        return packet.Length is 22 or 34 or 42
            && packet[0] == 0x32
            && packet[1] == 0xff
            && packet[3] == 0x1f;
    }
}
