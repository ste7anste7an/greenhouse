#!/usr/bin/env python3
"""Receive Core2 range-test packets through WisNode 1 and append a CSV log."""

import argparse
import csv
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path
import re
import struct
import time

FRAME = re.compile(rb"at\+recv=(-?\d+),(-?\d+),(\d+):([a-f0-9]+)", re.I)
PAYLOAD = struct.Struct(">4sIHHHhHB")
RECEIVE_MODE = "at+set_config=lorap2p:transfer_mode:1"
SEND_MODE = "at+set_config=lorap2p:transfer_mode:2"
SETTINGS = ("at+set_config=lorap2p:869525000:7:0:1:8:5", RECEIVE_MODE)
REPLY = struct.Struct(">4sIH")
REPLY_DELAY = 0.50
RADIO_TURNAROUND = 0.075
IDLE_REARM_SECONDS = 7
REARM_RETRY_SECONDS = 2
CSV_COLUMNS = (
    "utc", "event", "run", "sequence", "planned", "interval_ms", "received", "missing",
    "loss_pct", "temperature_c", "humidity_pct", "battery_pct", "rssi_dbm", "snr_db",
    "mean_rssi_dbm", "mean_snr_db",
)


@dataclass(frozen=True)
class Packet:
    run: int
    sequence: int
    planned: int
    interval_ms: int
    temperature: float
    humidity: float
    battery: int
    rssi: int
    snr: int


def decode_packet(line: bytes) -> Packet | None:
    match = FRAME.fullmatch(line.strip())
    if not match or int(match[3]) != PAYLOAD.size or len(match[4]) != PAYLOAD.size * 2:
        return None
    magic, run, seq, planned, interval, temp, humidity, battery = PAYLOAD.unpack(bytes.fromhex(match[4].decode()))
    if (magic != b"GHRT" or not run or not 1 <= seq <= planned <= 1000 or
            not 1000 <= interval <= 60000 or humidity > 10000 or battery > 100):
        return None
    return Packet(run, seq, planned, interval, temp / 100, humidity / 100, battery, int(match[1]), int(match[2]))


@dataclass
class Run:
    id: int
    planned: int
    interval_ms: int
    seen: set[int] = field(default_factory=set)
    highest: int = 0
    last_progress: float = 0.0
    rssi_sum: int = 0
    snr_sum: int = 0
    replies_sent: int = 0

    def add(self, packet: Packet, now: float) -> bool:
        if (packet.sequence in self.seen or packet.planned != self.planned or
                packet.interval_ms != self.interval_ms):
            return False
        self.seen.add(packet.sequence)
        self.rssi_sum += packet.rssi
        self.snr_sum += packet.snr
        if packet.sequence > self.highest:
            self.highest = packet.sequence
            self.last_progress = now
        return True

    def expired(self, now: float) -> bool:
        interval = self.interval_ms / 1000
        remaining = self.planned - self.highest
        return now - self.last_progress >= remaining * interval + max(5, 3 * interval)


def timestamp() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds")


def command(port, text: str, timeout: float = 0.45) -> None:
    port.write((text + "\r\n").encode())
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        reply = port.readline().strip()
        if reply.startswith(b"OK"):
            return
        if reply.startswith(b"ERROR"):
            raise RuntimeError(f"{text}: {reply.decode(errors='replace')}")
    raise RuntimeError(f"No response to {text} on {port.port}")


def configure(port) -> None:
    for text in SETTINGS:
        port.reset_input_buffer()
        command(port, text, timeout=2)


def send_reply(port, packet: Packet, arrived: float) -> bool:
    # Let the Core2 radio finish transmitting and switch to RX.
    remaining = arrived + REPLY_DELAY - time.monotonic()
    if remaining > 0:
        time.sleep(remaining)
    try:
        command(port, SEND_MODE)
        payload = REPLY.pack(b"GHRA", packet.run, packet.sequence)
        command(port, "at+send=lorap2p:" + payload.hex())
        time.sleep(RADIO_TURNAROUND)
        return True
    except RuntimeError as error:
        print(f"Reply {packet.sequence} failed: {error}", flush=True)
        return False



def listen(port, output, reply_enabled: bool = False) -> None:
    writer = csv.writer(output)
    if output.tell() == 0:
        writer.writerow(CSV_COLUMNS)
        output.flush()

    run = None
    finished_ids = set()
    buffer = bytearray()
    rearm_at = time.monotonic() + IDLE_REARM_SECONDS

    def summarize(reason: str) -> None:
        received = len(run.seen)
        missing = run.planned - received
        loss = 100 * missing / run.planned
        mean_rssi = run.rssi_sum / received
        mean_snr = run.snr_sum / received
        writer.writerow((timestamp(), reason, f"{run.id:08X}", "", run.planned, run.interval_ms, received,
                         missing, f"{loss:.1f}", "", "", "", "", "", f"{mean_rssi:.1f}", f"{mean_snr:.1f}"))
        output.flush()
        print(f"{run.id:08X} {reason}: {received}/{run.planned} received, {missing} missing ({loss:.1f}%), "
              f"mean RSSI {mean_rssi:.1f} dBm, mean SNR {mean_snr:.1f} dB"
              + (f", replies sent: {run.replies_sent}" if reply_enabled else ""), flush=True)
        finished_ids.add(run.id)

    try:
        while True:
            chunk = port.readline()
            if chunk:
                buffer.extend(chunk)
                if len(buffer) > 256:
                    buffer.clear()
                elif chunk.endswith(b"\n"):
                    packet = decode_packet(bytes(buffer))
                    buffer.clear()
                    if packet:
                        rearm_at = time.monotonic() + max(IDLE_REARM_SECONDS, 3 * packet.interval_ms / 1000)
                    if packet and packet.run not in finished_ids:
                        if run is None or packet.run != run.id:
                            if run is not None:
                                summarize("superseded")
                            run = Run(packet.run, packet.planned, packet.interval_ms)
                        arrived = time.monotonic()
                        if run.add(packet, arrived):
                            received = len(run.seen)
                            missing = run.highest - received
                            writer.writerow((timestamp(), "packet", f"{run.id:08X}", packet.sequence, run.planned,
                                             run.interval_ms, received, missing, f"{100 * missing / run.highest:.1f}",
                                             packet.temperature, packet.humidity, packet.battery, packet.rssi, packet.snr,
                                             "", ""))
                            output.flush()
                            print(f"{run.id:08X} {packet.sequence:>2}/{run.planned}   {packet.rssi:>4} dBm   "
                                  f"SNR {packet.snr:>3} dB   {missing} missing so far", flush=True)
                            if reply_enabled:
                                sent = send_reply(port, packet, arrived)
                                try:
                                    command(port, RECEIVE_MODE)
                                except RuntimeError as error:
                                    print(f"Could not restore receive mode: {error}", flush=True)
                                    rearm_at = time.monotonic()
                                run.replies_sent += int(sent)
                                writer.writerow((timestamp(), "reply_sent" if sent else "reply_failed",
                                                 f"{run.id:08X}", packet.sequence, run.planned, run.interval_ms,
                                                 "", "", "", "", "", "", "", "", "", ""))
                                output.flush()
                            if received == run.planned:
                                summarize("complete")
                                run = None
            if time.monotonic() >= rearm_at:
                try:
                    configure(port)
                except RuntimeError as error:
                    print(f"Radio recovery will retry: {error}", flush=True)
                    rearm_at = time.monotonic() + REARM_RETRY_SECONDS
                else:
                    print("WisNode 1 receive mode rearmed after radio silence.", flush=True)
                    rearm_at = time.monotonic() + max(
                        IDLE_REARM_SECONDS, 3 * run.interval_ms / 1000 if run else 0
                    )
                buffer.clear()
            if run is not None and run.expired(time.monotonic()):
                summarize("timed_out")
                run = None
    except KeyboardInterrupt:
        if run is not None:
            summarize("interrupted")


def main() -> None:
    import serial

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="WisNode 1 USB serial device")
    parser.add_argument("--csv", type=Path, default=Path("lora-range.csv"), help="CSV file to append")
    parser.add_argument("--reply", action="store_true", help="send a numbered LoRa reply for each unique packet")
    args = parser.parse_args()

    port = serial.Serial()
    port.port, port.baudrate, port.timeout = args.port, 115200, 0.05
    port.dtr = port.rts = False
    try:
        with port, args.csv.open("a", encoding="utf-8", newline="") as output:
            configure(port)
            print(f"WisNode 1 receiving on {args.port}. Writing {args.csv}. Press Ctrl-C to stop.", flush=True)
            listen(port, output, args.reply)
    except (OSError, RuntimeError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
