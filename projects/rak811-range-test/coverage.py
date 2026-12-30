#!/usr/bin/env python3
"""Reply to Core2 coverage probes through a USB WisNode and log link quality."""

import argparse
import csv
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path
import struct
import time

from receive import FRAME, RECEIVE_MODE, SEND_MODE, command, configure, timestamp

PROBE = struct.Struct(">4sIII")
REPLY = struct.Struct(">4sIIIIhb")
PROBE_INTERVAL = 0.900
REPLY_DELAY = 0.500
LATEST_TX_START = 0.56
TX_SETTLE = 0.075
POST_ACK_SETTLE = 0.035
RX_REARM_SECONDS = 7
# A 23-byte reply is on air for 61.696 ms. Even if requests arrive in a
# burst, reserving 650 ms after the preceding TX call keeps this below 10%.
MIN_REPLY_GAP = 0.650
CSV_COLUMNS = (
    "utc", "run", "probe_seq", "uplinks_received", "uplink_missing", "uplink_loss_pct",
    "uplink_rssi_dbm", "uplink_snr_db", "reply_seq", "reply_result",
    "core2_replies_before_probe", "prior_replies_unconfirmed",
)


@dataclass(frozen=True)
class Probe:
    run: int
    sequence: int
    core_replies: int
    rssi: int
    snr: int


@dataclass
class Run:
    id: int
    highest: int = 0
    received: int = 0
    reply_attempts: int = 0
    initial_core_replies: int = 0
    core_replies: int = 0
    last_heard: float = 0.0

    def max_advance(self, arrived: float) -> int:
        # UART delivery and radio turnaround introduce arrival-time jitter.
        return int(max(0.0, arrived - self.last_heard) / PROBE_INTERVAL) + 2

    def add(self, probe: Probe, arrived: float) -> bool:
        if self.received:
            advance = probe.sequence - self.highest
            new_replies = probe.core_replies - self.core_replies
            if (not 0 < advance <= self.max_advance(arrived) or
                    not 0 <= new_replies <= advance or
                    probe.core_replies > self.initial_core_replies + self.reply_attempts):
                return False
        else:
            self.initial_core_replies = probe.core_replies
        self.highest = probe.sequence
        self.received += 1
        self.core_replies = probe.core_replies
        self.last_heard = arrived
        return True

    @property
    def missing(self) -> int:
        return self.highest - self.received


def decode_probe(line: bytes) -> Probe | None:
    match = FRAME.fullmatch(line.strip())
    if not match or int(match[3]) != PROBE.size or len(match[4]) != PROBE.size * 2:
        return None
    magic, run, sequence, replies = PROBE.unpack(bytes.fromhex(match[4].decode("ascii")))
    rssi, snr = int(match[1]), int(match[2])
    if (magic != b"GHP3" or not run or not sequence or
            replies >= sequence or not -160 <= rssi < 0 or not -40 <= snr <= 30):
        return None
    return Probe(run, sequence, replies, rssi, snr)


class Responder:
    def __init__(self, port):
        self.port = port
        self.next_tx_at = 0.0
        self.rx_ready = True

    def respond(self, probe: Probe, run: Run, arrived: float) -> tuple[int | None, str]:
        due = max(arrived + REPLY_DELAY, self.next_tx_at)
        if due > arrived + LATEST_TX_START:
            return None, "airtime_guard"

        sequence = None
        try:
            # Mode changes take time over USB. Prepare the radio now, but
            # leave at least 500 ms between reception and actual TX.
            command(self.port, SEND_MODE, timeout=0.15)
            remaining = due - time.monotonic()
            if remaining > 0:
                time.sleep(remaining)
            if time.monotonic() > arrived + LATEST_TX_START:
                return None, "late"
            run.reply_attempts += 1
            sequence = run.reply_attempts
            reply = REPLY.pack(b"GHA3", probe.run, probe.sequence, sequence, run.received, probe.rssi, probe.snr)
            tx_started = time.monotonic()
            try:
                command(self.port, "at+send=lorap2p:" + reply.hex(), timeout=0.28)
            finally:
                # Reserve airtime even if the radio's acknowledgment was lost.
                tx_returned = time.monotonic()
                self.next_tx_at = tx_returned + MIN_REPLY_GAP
                # The UART round trip already accounts for most of the turn.
                rx_at = max(tx_started + TX_SETTLE, tx_returned + POST_ACK_SETTLE)
                time.sleep(max(0.0, rx_at - time.monotonic()))
            return sequence, "sent"
        except RuntimeError as error:
            print(f"WisNode reply to {probe.sequence}: {error}", flush=True)
            return sequence, "uart_error"
        finally:
            try:
                command(self.port, RECEIVE_MODE, timeout=0.20)
            except RuntimeError as error:
                self.rx_ready = False
                print(f"WisNode receive mode: {error}", flush=True)


def listen(port, output) -> None:
    writer = csv.writer(output)
    writer.writerow(CSV_COLUMNS)
    output.flush()
    responder = Responder(port)
    run = None
    pending = None
    pending_row = None
    finished = set()
    buffer = bytearray()
    rearm_at = time.monotonic() + RX_REARM_SECONDS

    def summarize():
        if run:
            print(f"{run.id:08X}: {run.received}/{run.highest} uplinks through last seen probe, "
                  f"{run.missing} missing, {run.reply_attempts} reply attempts", flush=True)

    try:
        while True:
            if time.monotonic() >= rearm_at:
                try:
                    configure(port)
                    responder.rx_ready = True
                    print("WisNode receive mode rearmed.", flush=True)
                except RuntimeError as error:
                    print(f"WisNode recovery: {error}", flush=True)
                rearm_at = time.monotonic() + RX_REARM_SECONDS
                buffer.clear()
            chunk = port.readline()
            if not chunk:
                continue
            buffer.extend(chunk)
            if len(buffer) > 160:
                buffer.clear()
                continue
            if not chunk.endswith(b"\n"):
                continue
            arrived = time.monotonic()
            utc = timestamp()
            probe = decode_probe(bytes(buffer))
            buffer.clear()
            if not probe or probe.run in finished:
                continue
            if run and probe.run == run.id:
                if not run.add(probe, arrived):
                    continue
                current = run
                pending = pending_row = None
            elif pending and probe.run == pending.id:
                if not pending.add(probe, arrived):
                    continue
                if run:
                    summarize()
                    finished.add(run.id)
                current = run = pending
                writer.writerow(pending_row)
                pending = pending_row = None
            else:
                if run and probe.sequence > run.max_advance(arrived):
                    continue
                # A plausible first probe may get a reply, but only a second
                # consistent frame can replace the active run.
                current = pending = Run(probe.run)
                current.add(probe, arrived)

            rearm_at = arrived + RX_REARM_SECONDS
            previous_missing = current.initial_core_replies + current.reply_attempts - probe.core_replies
            if current is pending and probe.sequence != 1:
                sequence, result = None, "run_confirming"
            else:
                sequence, result = responder.respond(probe, current, arrived)
            if not responder.rx_ready:
                rearm_at = time.monotonic()
            row = (utc, f"{current.id:08X}", probe.sequence, current.received, current.missing,
                   f"{100 * current.missing / current.highest:.2f}", probe.rssi, probe.snr, sequence, result,
                   probe.core_replies, previous_missing)
            if current is pending:
                pending_row = row
                continue
            writer.writerow(row)
            output.flush()
            print(f"{current.id:08X} #{probe.sequence:<5} {probe.rssi:>4} dBm  {probe.snr:>3} dB | "
                  f"up missed {current.missing} | reply {sequence or '-'} {result} | "
                  f"Core2 confirmed {probe.core_replies} earlier", flush=True)
    finally:
        summarize()


def main() -> None:
    import serial

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="Mac-side WisNode USB serial port")
    parser.add_argument("--csv", type=Path, default=Path(datetime.now().strftime("coverage-mac-%Y%m%d-%H%M%S.csv")),
                        help="New CSV log path")
    args = parser.parse_args()
    port = serial.Serial()
    port.port, port.baudrate, port.timeout = args.port, 115200, 0.02
    port.dtr = port.rts = False
    try:
        with port:
            configure(port)
            with args.csv.open("x", encoding="utf-8", newline="") as output:
                print(f"WisNode ready on {args.port}. Waiting for Core2 A. Logging to {args.csv}.", flush=True)
                listen(port, output)
    except KeyboardInterrupt:
        pass
    except (OSError, RuntimeError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
