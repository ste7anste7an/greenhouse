# Publish Greenhouse OTA firmware

Run the publisher from your Mac with Python 3.9 or later and OpenSSH. It uses
`stefan@pt.ste7an.nl` by default. SSH prompts in your terminal if it needs the
VPS password. An existing SSH connection can be shared with `--control-path`.

| Gateway | PlatformIO build target | Published directory | Filename |
| --- | --- | --- | --- |
| House Wi-Fi/LoRa gateway | Latest `ttgo-lora-gateway-ota-v1-*` environment | `/greenhouse/` | `v1.13.bin` |
| Greenhouse BLE/LoRa relay | `ttgo-lora-relay-ota` | `/greenhouse/relay/` | `relay-v1.19.bin` |

Use the app-only `firmware.bin` from each build. Pass the version as `v1.x` for
both gateways. The relay binary displays `relay v1.x`.

```sh
python3 deploy/firmware/publish.py \
  --wifi v1.12 /path/to/house-v1.12/firmware.bin \
  --wifi v1.13 /path/to/house-v1.13/firmware.bin \
  --ble v1.18 /path/to/relay-v1.18/firmware.bin \
  --ble v1.19 /path/to/relay-v1.19/firmware.bin
```

Add `--dry-run` to validate the binaries and see which files would be removed.
A publish keeps exactly the two supplied versions per gateway. It verifies
the gateway target, embedded version, OTA slot size, and SHA-256 of each image.
It updates `index.json` for the OTA dropdowns and `index.html` for the browser
listings, verifies their contents, and then deletes the superseded binaries.
