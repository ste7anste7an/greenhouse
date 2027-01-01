"""Copy the house gateway's saved history to Supabase through the local relay."""

import hashlib
import http.client
import json
import logging
import os
import time
from collections import deque
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from queue import Empty, Full, Queue
from threading import Event, Thread
from urllib.error import HTTPError
from urllib.parse import urlencode, urlsplit
from urllib.request import HTTPRedirectHandler, Request, build_opener

POLL_SECONDS = 600
RECENT_LIMIT = 25  # The T190 /api/history/recent endpoint returns at most this many rows.
BATCH_SIZE = 50
RELAY_URL = "http://relay:8080"
SYNC_PORT = 8081
LOGGER = logging.getLogger("greenhouse-collector")


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None


HTTP = build_opener(NoRedirect())


def request_json(url, *, headers=None, data=None, timeout=30):
    request = Request(url, headers=headers or {}, data=data)
    with HTTP.open(request, timeout=timeout) as response:
        body = response.read(256 * 1024 + 1)
    if len(body) > 256 * 1024:
        raise ValueError("Unexpected response size")
    return json.loads(body) if body else None


def history(recent):
    path = "/api/history/recent" if recent else "/api/history"
    payload = request_json(RELAY_URL + path)
    if not isinstance(payload, dict) or not isinstance(payload.get("rows"), list):
        raise ValueError("Invalid history response")
    return payload["rows"]


def record_id(row):
    return hashlib.sha256(json.dumps(row, separators=(",", ":")).encode()).hexdigest()


def as_record(row, gateway_id):
    if not isinstance(row, list) or len(row) not in {9, 11, 12} or type(row[0]) is not int:
        return None
    if row[0] <= 0 or row[0] > 253402300799:
        return None  # The gateway may resolve an unknown timestamp after time sync.
    event = len(row) == 12 and row[9] in (1, 2, 3, 4)
    if (len(row) == 12 and not event) or (len(row) == 11 and row[9] is not None):
        return None
    mask = row[10] if len(row) == 11 and type(row[10]) is int else 0
    temperature, humidity = row[1], row[3]
    battery, ble_rssi, wifi_rssi = row[4], row[7], row[8]
    return {
        "gateway_id": gateway_id,
        "record_id": record_id(row),
        "observed_at": datetime.fromtimestamp(row[0], timezone.utc).isoformat(),
        "temperature_c": temperature / 100 if type(temperature) is int and -5500 <= temperature <= 12500 else None,
        "humidity_pct": humidity if type(humidity) is int and 0 <= humidity <= 100 else None,
        "ble_battery_pct": battery if type(battery) is int and 0 <= battery <= 100 else None,
        "ble_rssi_dbm": ble_rssi if type(ble_rssi) is int and -127 <= ble_rssi < 0 else None,
        "wifi_rssi_dbm": wifi_rssi if type(wifi_rssi) is int and -127 <= wifi_rssi < 0 else None,
        "heater_1_on": bool(mask & 1) if mask & 4 else None,
        "heater_2_on": bool(mask & 2) if mask & 8 else None,
        "heater_action": row[9] if event else None,
        "heater_source": row[10] if event else None,
        "lora_rssi_dbm": row[11] if event else None,
    }


class Collector:
    def __init__(self, base_url, key, gateway_id):
        self.endpoint = base_url.rstrip("/") + "/rest/v1/greenhouse_history"
        self.headers = {"apikey": key, "Accept": "application/json"}
        self.gateway_id = gateway_id
        self.last_record = None
        self.confirmed = set()
        self.confirmed_order = deque()

    def upload_new(self, records):
        ids = ",".join(records)
        query = urlencode({
            "select": "record_id",
            "gateway_id": "eq." + self.gateway_id,
            "record_id": "in.(" + ids + ")",
            "limit": len(records),
        })
        existing = request_json(self.endpoint + "?" + query, headers=self.headers)
        if not isinstance(existing, list):
            raise ValueError("Invalid Supabase response")
        existing_ids = {row["record_id"] for row in existing}
        new_records = [row for key, row in records.items() if key not in existing_ids]
        if new_records:
            headers = self.headers | {
                "Content-Type": "application/json",
                "Prefer": "resolution=ignore-duplicates,return=minimal",
            }
            request_json(self.endpoint + "?on_conflict=gateway_id,record_id",
                         headers=headers, data=json.dumps(new_records).encode())
        return len(new_records)

    def poll(self):
        try:
            rows = history(recent=True)
        except HTTPError as error:
            if error.code != 404:
                raise
            # Older firmware serves only the full history route.
            rows = history(recent=False)
        else:
            if len(rows) == RECENT_LIMIT and not any(record_id(row) == self.last_record for row in rows):
                LOGGER.info("Reading the full retained history to catch up")
                rows = history(recent=False)

        pending = {}
        for row in rows:
            record = as_record(row, self.gateway_id)
            if record and record["record_id"] not in self.confirmed:
                pending[record["record_id"]] = record

        sent = 0
        keys = list(pending)
        for offset in range(0, len(keys), BATCH_SIZE):
            batch = {key: pending[key] for key in keys[offset:offset + BATCH_SIZE]}
            sent += self.upload_new(batch)
            self.confirmed.update(batch)
            self.confirmed_order.extend(batch)
            # Keep recent confirmations in memory. Supabase is authoritative on restart.
            while len(self.confirmed_order) > 2048:
                self.confirmed.remove(self.confirmed_order.popleft())
        self.last_record = record_id(rows[-1]) if rows else None
        LOGGER.info("Checked %d gateway records, sent %d new records", len(rows), sent)


def start_sync_listener():
    pending = Queue(maxsize=1)

    class SyncHandler(BaseHTTPRequestHandler):
        def do_POST(self):
            if self.path != "/sync":
                self.send_error(404)
                return
            try:
                pending.put_nowait(None)
            except Full:
                pass  # A collection is already queued.
            self.send_response(202)
            self.send_header("Content-Length", "0")
            self.end_headers()

        def log_message(self, _format, *_args):
            pass

    listener = ThreadingHTTPServer(("0.0.0.0", SYNC_PORT), SyncHandler)
    Thread(target=listener.serve_forever, daemon=True).start()
    return pending


def main():
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
    url = os.getenv("SUPABASE_URL", "").strip()
    key = os.getenv("SUPABASE_SECRET_KEY", "").strip()
    gateway_id = os.getenv("GREENHOUSE_GATEWAY_ID", "house-t190")
    origin = urlsplit(url)
    if (origin.scheme != "https" or not origin.hostname or origin.username is not None or
            origin.path not in ("", "/") or origin.query or origin.fragment or not key.startswith("sb_secret_")):
        LOGGER.info("Collector waiting for SUPABASE_URL and SUPABASE_SECRET_KEY in the stack settings")
        Event().wait()
        return
    collector = Collector(url, key, gateway_id)
    pending = start_sync_listener()
    while True:
        next_poll = time.monotonic() + POLL_SECONDS
        try:
            collector.poll()
        except (http.client.HTTPException, OSError, ValueError, KeyError) as error:
            # Keep credentials, response bodies and request URLs out of Portainer logs.
            status = getattr(error, "code", "unavailable")
            LOGGER.warning("Collection deferred until the next poll (%s, HTTP %s)",
                           type(error).__name__, status)
        try:
            pending.get(timeout=max(0, next_poll - time.monotonic()))
        except Empty:
            pass


if __name__ == "__main__":
    main()
