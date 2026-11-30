"""Exercise the actual Linux relay inside `unshare -Urn` with loopback only.

Usage: unshare -Urn sh -c 'ip link set lo up; python3 ...test.py /path/to/bridge'
Never run against a physical radio. No external network interface is permitted.
"""
import pathlib
import socket
import subprocess
import sys
import time


def main():
    # Query this network namespace, not the host's inherited sysfs mount.
    interfaces = {name for _, name in socket.if_nameindex()}
    if interfaces != {'lo'}:
        raise RuntimeError('Requires an isolated network namespace with loopback only')
    binary = str(pathlib.Path(sys.argv[1]).resolve(strict=True))
    radio = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    radio.bind(('127.0.0.2', 50002))
    radio.settimeout(2)
    client = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    client.bind(('127.0.0.3', 0))
    client.settimeout(2)
    bridge = subprocess.Popen([binary, '--radio', '127.0.0.2', '--listen', '127.0.0.1'],
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    try:
        # Startup banner is emitted only after both UDP sockets have bound.
        while True:
            line = bridge.stdout.readline()
            if not line:
                raise RuntimeError('Bridge exited before startup')
            if 'press Ctrl+C' in line:
                break
        destination = ('127.0.0.1', 50002)
        idle = bytearray(1210)
        idle[:4] = bytes.fromhex('32 ff fe ff')
        client.sendto(idle, destination)
        assert radio.recvfrom(2048)[0] == idle, 'RX keepalive forwarding'
        rx_iq = bytearray(idle)
        rx_iq[2] = 0xff
        radio.sendto(rx_iq, destination)
        assert client.recvfrom(2048)[0] == rx_iq, 'RX IQ forwarding'
        for size, subtype in ((22, 1), (34, 0), (42, 0)):
            telemetry = bytearray(size)
            telemetry[:4] = bytes((0x32, 0xff, subtype, 0x1f))
            telemetry[14] = 0x37
            radio.sendto(telemetry, destination)
            assert client.recvfrom(2048)[0] == telemetry, 'RX telemetry forwarding'
            active = bytearray(idle)
            active[2] = 0xfd
            client.sendto(active, destination)
            while radio.recvfrom(2048)[0][2] != 0xfd:
                pass
            radio.sendto(rx_iq, destination)
            radio.sendto(telemetry, destination)
            assert client.recvfrom(2048)[0] == telemetry, f'TX telemetry {size}, with IQ suppressed'
            # Wait past the existing 250 ms TX filter expiry before next RX check.
            time.sleep(0.3)
        radio.sendto(rx_iq, destination)
        assert client.recvfrom(2048)[0] == rx_iq, 'RX restored after TX expiry'
        print('PASS: actual relay RX, TX IQ pacing, 22/34/42-byte TX telemetry, RX restoration')
    finally:
        bridge.terminate()
        bridge.wait(timeout=5)
        radio.close()
        client.close()


if __name__ == '__main__':
    main()
