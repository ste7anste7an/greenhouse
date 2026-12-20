"""Provision the two ESP32s through their USB serial ports."""

import argparse
import getpass
import re
import secrets
import time

import serial


def open_port(name):
    port = serial.Serial(port=None, baudrate=115200, timeout=0.15)
    port.port = name
    port.dtr = False
    port.rts = False
    return port


def wait_for(port, pattern, seconds):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        line = port.readline().decode("ascii", errors="replace").strip()
        match = re.fullmatch(pattern, line)
        if match:
            return match
        if line == "Pairing rejected":
            raise RuntimeError(f"{port.port} rejected the pairing settings.")
    raise RuntimeError(f"Timed out waiting for {port.port}. Check the port and close its serial monitor.")


def mac_address(port, role):
    port.rts = True
    time.sleep(0.15)
    port.reset_input_buffer()
    port.rts = False
    match = wait_for(port, rf"{role} STA MAC ((?:[0-9A-F]{{2}}:){{5}}[0-9A-F]{{2}})", 15)
    return match[1].replace(":", "")


def save_pairing(port, secret):
    port.write(f"PASSWORD {secret}\n".encode("ascii"))
    wait_for(port, "Pairing saved", 5)


def save_interval(port, seconds):
    port.write(f"INTERVAL {seconds}\n".encode("ascii"))
    wait_for(port, "Interval saved", 5)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--gateway", help="gateway USB serial port for pairing")
    parser.add_argument("--sensor", required=True, help="sensor USB serial port")
    parser.add_argument("--custom-secret", action="store_true", help="prompt for 64 hex digits")
    parser.add_argument("--interval", type=int, help="set the startup interval in seconds")
    args = parser.parse_args()
    if args.interval is not None and not 10 <= args.interval <= 3600:
        parser.error("The interval must be between 10 and 3600 seconds.")
    if not args.gateway:
        if args.interval is None or args.custom_secret:
            parser.error("Specify both ports to pair, or use --sensor with --interval.")
        try:
            with open_port(args.sensor) as sensor:
                mac_address(sensor, "Sensor")
                save_interval(sensor, args.interval)
        except (OSError, RuntimeError) as err:
            parser.exit(1, f"{err}\n")
        print(f"Sensor startup interval saved at {args.interval} seconds.")
        return
    if args.gateway.casefold() == args.sensor.casefold():
        parser.error("Use a different serial port for each board.")

    secret = getpass.getpass("Shared secret (64 hex digits): ") if args.custom_secret else secrets.token_hex(32)
    if not re.fullmatch(r"[a-fA-F0-9]{64}", secret):
        parser.error("The shared secret must be 64 hex digits.")

    try:
        with open_port(args.gateway) as gateway, open_port(args.sensor) as sensor:
            mac_address(gateway, "Gateway")
            mac_address(sensor, "Sensor")
            if args.interval is not None:
                save_interval(sensor, args.interval)
                save_interval(gateway, args.interval)
            save_pairing(sensor, secret)
            save_pairing(gateway, secret)
    except (OSError, RuntimeError) as err:
        parser.exit(1, f"{err}\nRun the tool again with both boards connected to finish pairing.\n")
    print("Both boards saved the same pairing password.")


if __name__ == "__main__":
    main()
