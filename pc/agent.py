"""Sends PC stats to the ESP32 display over Wi-Fi (UDP broadcast) and optionally USB serial.

Usage: python agent.py          Wi-Fi only
       python agent.py COM5     Wi-Fi and USB serial
"""

import atexit
import ipaddress
import json
import os
import shutil
import socket
import subprocess
import sys
import threading
import time
import urllib.request
from datetime import datetime, timezone

import psutil

SERIAL_PORT = sys.argv[1] if len(sys.argv) > 1 else None
BAUD = 115200
UDP_PORT = 4210
GPU_STALE_SECONDS = 5
CREDENTIALS_PATH = os.path.expanduser("~/.claude/.credentials.json")
LIMITS_URL = "https://api.anthropic.com/api/oauth/usage"
LIMITS_MODEL = "fable"
LIMITS_INTERVAL_SECONDS = 120
LIMITS_STALE_SECONDS = 15 * 60


class GpuReader:
    """Reads NVIDIA GPU load and temperature from one long-running nvidia-smi process."""

    def __init__(self) -> None:
        self._values = None
        self._updated = 0.0
        self._lock = threading.Lock()
        if shutil.which("nvidia-smi"):
            threading.Thread(target=self._run, daemon=True).start()
        else:
            print("nvidia-smi not found; GPU stats disabled")

    def _run(self) -> None:
        command = [
            "nvidia-smi",
            "--query-gpu=utilization.gpu,temperature.gpu",
            "--format=csv,noheader,nounits",
            "-l",
            "1",
        ]
        flags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        while True:
            try:
                with subprocess.Popen(
                    command, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, creationflags=flags
                ) as process:
                    # Do not leave nvidia-smi looping after the agent exits.
                    atexit.register(process.kill)
                    for row in process.stdout:
                        parts = [part.strip() for part in row.split(",")]
                        try:
                            values = {"gpu": round(float(parts[0])), "gput": round(float(parts[1]))}
                        except (ValueError, IndexError):
                            continue
                        with self._lock:
                            self._values = values
                            self._updated = time.monotonic()
            except OSError:
                pass
            time.sleep(5)

    def read(self) -> dict:
        with self._lock:
            if self._values is None or time.monotonic() - self._updated > GPU_STALE_SECONDS:
                return {}
            return dict(self._values)


class LimitsReader:
    """Reads the Claude plan limits (5-hour, weekly, weekly Fable) the way Claude Code's /usage does.

    The endpoint is undocumented and may change. The login token is only read from Claude Code's
    credentials file, never refreshed or written: when it expires the limits show as unknown until
    Claude Code is used in a terminal again (or `claude auth login` is run).
    """

    KEYS = {"session": "l5", "weekly_all": "lw", "weekly_scoped": "lf"}

    def __init__(self) -> None:
        self._limits = {}
        self._updated = 0.0
        self._lock = threading.Lock()
        self._problem = None
        threading.Thread(target=self._run, daemon=True).start()

    def _report(self, problem) -> None:
        if problem != self._problem:
            print(f"Claude limits: {problem or 'ok'}", flush=True)
            self._problem = problem

    def _fetch(self) -> dict:
        with open(CREDENTIALS_PATH, encoding="utf-8") as file:
            oauth = json.load(file)["claudeAiOauth"]
        if oauth.get("expiresAt", 0) / 1000 < time.time():
            raise RuntimeError("login token expired; use Claude Code in a terminal or run `claude auth login`")
        request = urllib.request.Request(
            LIMITS_URL,
            headers={
                "Authorization": "Bearer " + oauth["accessToken"],
                "anthropic-beta": "oauth-2025-04-20",
                "Accept": "application/json",
                "User-Agent": "pc-monitor-agent",
            },
        )
        with urllib.request.urlopen(request, timeout=15) as response:
            data = json.load(response)
        limits = {}
        for entry in data.get("limits") or []:
            key = self.KEYS.get(entry.get("kind"))
            if key == "lf" and entry.get("scope_key") != LIMITS_MODEL:
                continue
            if key and entry.get("percent") is not None:
                resets_at = entry.get("resets_at")
                limits[key] = (round(entry["percent"]), datetime.fromisoformat(resets_at) if resets_at else None)
        return limits

    def _run(self) -> None:
        while True:
            try:
                limits = self._fetch()
                with self._lock:
                    self._limits = limits
                    self._updated = time.monotonic()
                self._report(None)
            except (OSError, ValueError, KeyError, RuntimeError) as error:
                self._report(error)
            time.sleep(LIMITS_INTERVAL_SECONDS)

    def read(self) -> dict:
        """Percent used and minutes until reset per limit; -1 where unknown."""
        with self._lock:
            fresh = time.monotonic() - self._updated < LIMITS_STALE_SECONDS
            limits = dict(self._limits) if fresh else {}
        now = datetime.now(timezone.utc)
        values = {}
        for key in self.KEYS.values():
            percent, resets_at = limits.get(key, (-1, None))
            values[key] = percent
            values[key + "r"] = max(0, round((resets_at - now).total_seconds() / 60)) if resets_at else -1
        return values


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


def collect(net_before, elapsed: float, gpu: GpuReader, limits: LimitsReader):
    net_now = psutil.net_io_counters()
    values = {
        "cpu": round(psutil.cpu_percent()),
        "ram": round(psutil.virtual_memory().percent),
        **gpu.read(),
        "down": format_speed((net_now.bytes_recv - net_before.bytes_recv) / elapsed),
        "up": format_speed((net_now.bytes_sent - net_before.bytes_sent) / elapsed),
        **limits.read(),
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
    gpu = GpuReader()
    limits = LimitsReader()
    ser = None
    psutil.cpu_percent()
    net = psutil.net_io_counters()
    last = time.monotonic()
    tick = 0
    while True:
        time.sleep(1)
        now = time.monotonic()
        values, net = collect(net, now - last, gpu, limits)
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
        print(message.decode("ascii").strip(), flush=True)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
