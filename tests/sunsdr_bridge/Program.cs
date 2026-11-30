using Artemis.SunSDR.Bridge;

int checks = 0;
void Check(bool condition, string description)
{
    ++checks;
    if (!condition)
    {
        throw new InvalidOperationException(description);
    }
}

foreach (int size in new[] { 22, 34, 42 })
{
    byte[] telemetry = new byte[size];
    telemetry[0] = 0x32;
    telemetry[1] = 0xff;
    telemetry[2] = size == 22 ? (byte)1 : (byte)0;
    telemetry[3] = 0x1f;
    telemetry[14] = 0x37;
    byte[] original = (byte[])telemetry.Clone();
    Check(RadioStreamPolicy.ShouldForward(telemetry, true), $"TX telemetry {size}");
    Check(RadioStreamPolicy.ShouldForward(telemetry, false), $"RX telemetry {size}");
    Check(telemetry.AsSpan().SequenceEqual(original), "Telemetry remains byte-identical");
    foreach (int index in new[] { 0, 1, 3 })
    {
        telemetry[index] ^= 0x01;
        Check(!RadioStreamPolicy.ShouldForward(telemetry, true), "Malformed header blocked during TX");
        telemetry[index] ^= 0x01;
    }
}

// Every truncated/oversized envelope is bounded before header access.
for (int size = 0; size <= 2048; ++size)
{
    byte[] packet = new byte[size];
    if (size >= 4)
    {
        packet[0] = 0x32;
        packet[1] = 0xff;
        packet[3] = 0x1f;
    }
    Check(RadioStreamPolicy.ShouldForward(packet, true) == (size is 22 or 34 or 42),
        $"TX length boundary {size}");
    Check(RadioStreamPolicy.ShouldForward(packet, false), $"Unchanged RX forwarding {size}");
}

foreach (byte kind in new byte[] { 0xff, 0xfe, 0xfd })
{
    byte[] iq = new byte[1210];
    iq[0] = 0x32;
    iq[1] = 0xff;
    iq[2] = kind;
    iq[3] = 0xff;
    Check(!RadioStreamPolicy.ShouldForward(iq, true), "IQ suppressed during TX");
    Check(RadioStreamPolicy.ShouldForward(iq, false), "IQ resumes after TX");
}
Console.WriteLine($"PASS: {checks} offline bridge telemetry checks (no networking compiled).");
