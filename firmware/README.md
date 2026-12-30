# Local Greenhouse firmware

Choose the folder for the device and its role. The gateway folders hold up to
three recent, verified app images available from local builds or the firmware server.

| Device | Folder |
| --- | --- |
| M5Stack Unit C6L greenhouse relay | [c6l-relay](c6l-relay/) |
| Heltec T190 house Wi-Fi gateway | [t190-gateway](t190-gateway/) |
| Heltec T190 greenhouse relay | [t190-relay](t190-relay/) |
| LilyGO TTGO house Wi-Fi gateway | [ttgo-gateway](ttgo-gateway/) |
| LilyGO TTGO greenhouse relay | [ttgo-relay](ttgo-relay/) |

On the C6L's LAN dashboard or Settings page, open **Upload local firmware**.
Sign in as `admin` with the shared firmware password, then choose the `.bin`
for your board. The app images fit in the OTA slot. For a first install on a
blank board, follow that board's USB instructions.

Built gateway images stay local because a build can embed site-specific
settings. The existing [online firmware catalogs](https://firmware.ste7an.nl/greenhouse/)
are managed separately.
