"""Sends PC stats to the ESP32 display over Wi-Fi (UDP broadcast) and optionally USB serial.

Usage: python agent.py          Wi-Fi only
       python agent.py COM5     Wi-Fi and USB serial
"""

import ipaddress
import socket
import sys
import time

import psutil

SERIAL_PORT = sys.argv[1] if len(sys.argv) > 1 else None
BAUD = 115200
UDP_PORT = 4210


def broadcast_addresses() -> list:
    """Directed broadcast address of every active IPv4 network (covers PCs with virtual adapters)."""
    addresses = set()
    stats = psutil.net_if_stats()
    for name, entries in psutil.net_if_addrs().items():
        if name in stats and not stats[name].isup:
            continue
        for entry in entries:
            if entry.family != socket.AF_INET or not entry.netmask:
                continue
            if entry.address.startswith(("127.", "169.254.")):
                continue
            network = ipaddress.IPv4Network(f"{entry.address}/{entry.netmask}", strict=False)
            if network.prefixlen < 31:
                addresses.add(str(network.broadcast_address))
    return sorted(addresses)


def format_speed(bytes_per_second: float) -> str:
    if bytes_per_second >= 1024 * 1024:
        return f"{bytes_per_second / 1024 / 1024:.1f} MB/s"
    return f"{bytes_per_second / 1024:.0f} KB/s"


def collect(net_before, elapsed: float):
    net_now = psutil.net_io_counters()
    values = {
        "cpu": round(psutil.cpu_percent()),
        "down": format_speed((net_now.bytes_recv - net_before.bytes_recv) / elapsed),
        "up": format_speed((net_now.bytes_sent - net_before.bytes_sent) / elapsed),
    }
    return values, net_now


def open_serial():
    import serial

    ser = serial.Serial()
    ser.port = SERIAL_PORT
    ser.baudrate = BAUD
    # Keep DTR/RTS low so opening the port does not reset the board.
    ser.dtr = False
    ser.rts = False
    ser.open()
    return ser


def main() -> None:
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    targets = broadcast_addresses()
    print(f"Broadcasting to {', '.join(targets) or 'no networks found'} on UDP port {UDP_PORT}")
    ser = None
    psutil.cpu_percent()
    net = psutil.net_io_counters()
    last = time.monotonic()
    tick = 0
    while True:
        time.sleep(1)
        now = time.monotonic()
        values, net = collect(net, now - last)
        last = now
        message = (";".join(f"{key}={value}" for key, value in values.items()) + "\n").encode("ascii", errors="replace")
        tick += 1
        if tick % 30 == 0:
            targets = broadcast_addresses()
        for address in targets:
            try:
                sock.sendto(message, (address, UDP_PORT))
            except OSError:
                pass
        if SERIAL_PORT:
            try:
                if ser is None:
                    ser = open_serial()
                    print(f"Serial connected to {SERIAL_PORT}")
                ser.write(message)
            except OSError as error:
                print(f"Serial error: {error}; retrying")
                if ser is not None:
                    ser.close()
                ser = None
        print(message.decode("ascii").strip())


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass