"""Relay one greenhouse gateway's HTTP requests over its outbound WebSocket."""
import asyncio
import hmac
import http.client
import io
import json
import os
import re
from pathlib import Path

from aiohttp import ClientError, ClientSession, ClientTimeout, WSMsgType, web

DEVICE_PATH = "/__tunnel"
CATALOG_PATH = Path("/run/greenhouse/catalog/index.json")
HOUSE_CATALOGS = {
    "ttgo-lora-gateway-ota": CATALOG_PATH,
    "heltec-t190-wifi-gateway": CATALOG_PATH.parent / "t190-gateway" / "index.json",
}
RELAY_DEVICE_PATH = "/__relay_tunnel"
RELAY_PREFIX = "/relay"
RELAY_GET_PATHS = {
    "/", "/api/status", "/settings", "/api/wifi/scan", "/firmware/online",
    "/firmware/online/status", "/heater/status",
}
RELAY_POST_PATHS = {
    "/firmware/online", "/wifi/off", "/settings/wifi", "/api/wifi/scan",
    "/settings/bluetooth", "/heater/config", "/heater/send",
}
MAX_REQUEST = 4096
MAX_RESPONSE = 256 * 1024
GET_PATHS = {
    "/", "/history", "/settings", "/api/status", "/api/wifi/scan", "/api/history", "/api/history/recent",
    "/lora", "/heaters", "/heater/status", "/firmware/online", "/firmware/online/status",
}
POST_PATHS = {
    "/firmware/online",
    "/settings/wifi",
    "/api/wifi/scan",
    "/history/clear",
    "/settings/bluetooth",
    "/settings/pushover",
    "/settings/sampling",
    "/settings/temperature",
    "/settings/test",
    "/heater/config",
    "/heater/send",
}


class ResponseBuffer(io.BytesIO):
    def makefile(self, _mode):
        return self


def decode_response(raw, method, get_paths=GET_PATHS, prefix=""):
    with http.client.HTTPResponse(ResponseBuffer(raw), method=method) as response:
        response.begin()
        body = response.read()
        if not 200 <= response.status <= 599:
            raise http.client.HTTPException("Expected a final HTTP response")
        headers = {"Cache-Control": "no-store"}
        for name in ("Content-Type", "X-CSRF-Token"):
            if value := response.getheader(name):
                headers[name] = value
        if location := response.getheader("Location"):
            if location not in get_paths:
                raise http.client.HTTPException("Unexpected redirect")
            headers["Location"] = prefix + location
        return web.Response(status=response.status, headers=headers, body=body)


class Device:
    def __init__(self, socket):
        self.socket = socket
        self.pending = None
        self.response = bytearray()

    async def receive(self):
        try:
            async for message in self.socket:
                if self.pending is None or self.pending.done():
                    break
                if message.type == WSMsgType.BINARY:
                    if len(self.response) + len(message.data) > MAX_RESPONSE:
                        break
                    self.response.extend(message.data)
                elif message.type == WSMsgType.TEXT and message.data == "end":
                    self.pending.set_result(bytes(self.response))
                else:
                    break
        finally:
            if self.pending is not None and not self.pending.done():
                self.pending.set_result(None)

    async def request(self, raw):
        self.response.clear()
        self.pending = asyncio.get_running_loop().create_future()
        try:
            await self.socket.send_bytes(raw)
            response = await asyncio.wait_for(self.pending, timeout=15)
            if response is None:
                raise web.HTTPBadGateway(text="The greenhouse connection dropped. Please retry.")
            return response
        except TimeoutError:
            raise web.HTTPGatewayTimeout(text="The greenhouse proxy did not respond.") from None
        finally:
            # Close incomplete exchanges so late frames cannot be delivered to another request.
            if not self.pending.done() or self.pending.cancelled():
                await self.socket.close()
            self.pending = None


class Relay:
    def __init__(self, token, domain, prefix=""):
        if not re.fullmatch(r"[a-f0-9]{64}", token):
            raise ValueError("TUNNEL_DEVICE_TOKEN must be 64 lowercase hexadecimal characters")
        self.authorization = f"Bearer {token}".encode("ascii")
        self.origin = f"https://{domain}"
        self.prefix = prefix
        self.get_paths = RELAY_GET_PATHS if prefix else GET_PATHS
        self.post_paths = RELAY_POST_PATHS if prefix else POST_PATHS
        self.device = None
        self.device_lock = asyncio.Lock()
        self.request_lock = asyncio.Lock()

    async def connect_device(self, request):
        supplied = request.headers.get("Authorization", "").encode("utf-8", errors="replace")
        if not hmac.compare_digest(supplied, self.authorization):
            raise web.HTTPUnauthorized()
        socket = web.WebSocketResponse(max_msg_size=4096, heartbeat=30, compress=False)
        async with self.device_lock:
            if self.device is not None:
                await self.device.socket.close()
            await socket.prepare(request)
            device = Device(socket)
            self.device = device
        try:
            await device.receive()
        finally:
            if self.device is device:
                self.device = None
            await socket.close()
        return socket

    async def dashboard(self, request):
        path = request.path.removeprefix(self.prefix)
        method = request.method
        content = b""
        if method in {"GET", "HEAD"} and path in self.get_paths:
            pass
        elif method == "POST" and path in self.post_paths:
            if request.headers.get("Origin", self.origin) != self.origin:
                raise web.HTTPForbidden(text="Open the greenhouse dashboard on its configured HTTPS hostname.")
            if request.content_type != "application/x-www-form-urlencoded":
                raise web.HTTPUnsupportedMediaType()
            content = await request.read()
        else:
            raise web.HTTPNotFound()

        # Send only fixed headers to the ESP. Browser credentials stay on the VPS.
        # Arduino's WebServer dispatches the dashboard routes as GET.
        upstream_method = "GET" if method == "HEAD" else method
        headers = [f"{upstream_method} {path} HTTP/1.1", "Host: greenhouse", "Connection: close"]
        if method == "POST":
            headers.extend(("Content-Type: application/x-www-form-urlencoded", f"Content-Length: {len(content)}"))
        raw = ("\r\n".join(headers) + "\r\n\r\n").encode("ascii") + content
        if len(raw) > MAX_REQUEST:
            raise web.HTTPRequestEntityTooLarge(max_size=MAX_REQUEST, actual_size=len(raw))

        try:
            await asyncio.wait_for(self.request_lock.acquire(), timeout=12)
        except TimeoutError:
            raise web.HTTPServiceUnavailable(text="The greenhouse proxy is busy. Please retry.") from None
        try:
            if self.device is None or self.device.socket.closed:
                raise web.HTTPServiceUnavailable(text="The greenhouse proxy is offline.")
            response = await self.device.request(raw)
            return decode_response(response, upstream_method, self.get_paths, self.prefix)
        except (ConnectionError, http.client.HTTPException, ValueError):
            raise web.HTTPBadGateway(text="Invalid or interrupted response from the greenhouse proxy.") from None
        finally:
            self.request_lock.release()


async def firmware_catalog(path, target):
    try:
        with path.open("rb") as catalog_file:
            raw = catalog_file.read(4097)
        if len(raw) > 4096:
            raise ValueError("Catalog is too large")
        catalog = json.loads(raw)
        if (not isinstance(catalog, dict) or catalog.get("schema") != 1 or
                catalog.get("target") != target or not isinstance(catalog.get("releases"), list)):
            raise ValueError("Unexpected firmware catalog format")
        releases = []
        for release in catalog["releases"]:
            if not isinstance(release, dict):
                continue
            filename = release.get("file")
            version = release.get("version")
            if (isinstance(filename, str) and re.fullmatch(r"[a-zA-Z0-9_-][a-zA-Z0-9._-]{0,43}\.bin", filename)
                    and ".." not in filename and isinstance(version, str) and 1 <= len(version) <= 24):
                releases.append({"file": filename, "version": version})
        return web.json_response(releases, headers={"Cache-Control": "no-store"})
    except (OSError, ValueError):
        raise web.HTTPServiceUnavailable(text="The firmware catalog is unavailable.") from None


def cloud_sync_page(message=""):
    # This page is used by LAN browsers after they open the authenticated HTTPS site.
    content = (f'<p role="status">{message}</p>' if message else
               '<form method="post"><button>Sync to Supabase</button></form>')
    return web.Response(
        text='<!doctype html><html lang="en"><meta charset="utf-8">'
             '<meta name="viewport" content="width=device-width, initial-scale=1">'
             '<title>Sync to Supabase</title><body>'
             '<main style="max-width:38rem;margin:3rem auto;padding:0 1rem;font:1rem system-ui">'
             '<h1>Sync to Supabase</h1>' + content +
             '<p><a href="/analytics/d/greenhouse-overview">Grafana dashboard</a> · '
             '<a href="/history">Greenhouse dashboard</a></p></main></body></html>',
        content_type="text/html", headers={"Cache-Control": "no-store"},
    )


def create_app(token, domain, relay_token=None, gateway_target="ttgo-lora-gateway-ota", collector_url=None):
    if gateway_target not in HOUSE_CATALOGS:
        raise ValueError("TUNNEL_GATEWAY_TARGET must identify a supported house gateway")
    relay = Relay(token, domain)
    app = web.Application(client_max_size=MAX_REQUEST)
    app.router.add_get(DEVICE_PATH, relay.connect_device, allow_head=False)

    async def house_catalog(_request):
        return await firmware_catalog(HOUSE_CATALOGS[gateway_target], gateway_target)

    async def open_house_updater(_request):
        raise web.HTTPFound(location="/firmware/online", headers={"Cache-Control": "no-store"})

    # Older Settings pages show the LAN upload link on the public dashboard.
    # Redirect the link without forwarding multipart firmware uploads.
    app.router.add_get("/firmware", open_house_updater)
    app.router.add_get("/firmware/online/catalog", house_catalog)
    if collector_url:
        async def open_cloud_sync(_request):
            return cloud_sync_page()

        async def request_cloud_sync(request):
            if request.headers.get("Origin") != relay.origin:
                raise web.HTTPForbidden(text="Open the greenhouse dashboard on its configured HTTPS hostname.")
            try:
                async with ClientSession(timeout=ClientTimeout(total=3)) as client:
                    async with client.post(collector_url, allow_redirects=False) as response:
                        if response.status != 202:
                            raise web.HTTPServiceUnavailable(text="The Supabase collector is unavailable.")
            except (ClientError, TimeoutError):
                raise web.HTTPServiceUnavailable(text="The Supabase collector is unavailable.") from None
            message = "Sync requested. Refresh Grafana after the collector finishes."
            if request.headers.get("Accept") == "application/json":
                return web.json_response({"message": message}, status=202, headers={"Cache-Control": "no-store"})
            return cloud_sync_page(message)

        app.router.add_get("/cloud/sync", open_cloud_sync)
        app.router.add_post("/cloud/sync", request_cloud_sync)
    if relay_token:
        if hmac.compare_digest(token, relay_token):
            raise ValueError("The house gateway and greenhouse relay must use different device tokens")
        greenhouse = Relay(relay_token, domain, RELAY_PREFIX)
        app.router.add_get(RELAY_DEVICE_PATH, greenhouse.connect_device, allow_head=False)
        async def relay_catalog(_request):
            return await firmware_catalog(CATALOG_PATH.parent / "relay" / "index.json", "ttgo-lora-relay-ota")

        app.router.add_get(RELAY_PREFIX + "/firmware/online/catalog", relay_catalog)

        async def open_relay(_request):
            raise web.HTTPPermanentRedirect(RELAY_PREFIX + "/")

        app.router.add_get(RELAY_PREFIX, open_relay)
        app.router.add_route("*", RELAY_PREFIX + "/{path:.*}", greenhouse.dashboard)
    app.router.add_route("*", "/{path:.*}", relay.dashboard)
    return app


if __name__ == "__main__":
    domain = os.environ["TUNNEL_DOMAIN"]
    port = os.environ["TUNNEL_PORT"]
    authority = domain if port == "443" else f"{domain}:{port}"
    web.run_app(
        create_app(
            os.environ["TUNNEL_DEVICE_TOKEN"], authority, os.getenv("TUNNEL_RELAY_TOKEN"),
            os.getenv("TUNNEL_GATEWAY_TARGET", "ttgo-lora-gateway-ota"),
            os.getenv("TUNNEL_COLLECTOR_URL"),
        ),
        host="0.0.0.0",
        port=8080,
        access_log=None,
    )
