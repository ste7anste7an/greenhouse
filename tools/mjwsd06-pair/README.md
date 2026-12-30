# Pair a new MJWSD06MMC from the Mac

Experimental. This registers a new Xiaomi MJWSD06MMC without Xiaomi Home and
saves the token and bind key that pairing creates. It follows publicly
documented steps for older Xiaomi sensors; pairing has not yet been tried on a
real MJWSD06MMC.

Run it from the macOS **Terminal** app. macOS stops it when it is started from
the Claude app, which has no Bluetooth usage description.

```sh
./build.sh
./build/mjwsd06-pair selftest
./build/mjwsd06-pair scan 45
./build/mjwsd06-pair info ID
./build/mjwsd06-pair probe ID
./build/mjwsd06-pair pair ID --verbose
./build/mjwsd06-pair verify ID KEYFILE
```

- `scan` only listens. `info` connects and reads the device ID.
- `probe` tests different ways to start pairing, and stops before exchanging keys.
- `pair` refuses a sensor that says it is registered, and asks for confirmation.
  Pairing replaces any earlier keys, so keep the working greenhouse sensor away
  or remove its battery first.
- `ID` is an identifier made up by macOS, not the Bluetooth address. The address
  is shown when the sensor broadcasts it.
- Keys are saved unencrypted in `~/.greenhouse/ble-keys/`, readable only by your
  user. They are written just before the sensor confirms, so a lost connection
  does not lose them.
- `--verbose` shows the messages but not the token or bind key.
- If `probe` shows that only variant 2 is accepted, use `pair ID --negotiate`.
- If the public key is rejected or times out, try `--chunk 18`.
