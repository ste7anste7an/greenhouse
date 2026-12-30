#!/bin/sh
# Builds the pairing tool with the Swift compiler from Apple's Command Line Tools.
set -e
cd "$(dirname "$0")"
mkdir -p build
swiftc -O -swift-version 5 -o build/mjwsd06-pair Crypto.swift Protocol.swift Bluetooth.swift SelfTest.swift main.swift \
  -Xlinker -sectcreate -Xlinker __TEXT -Xlinker __info_plist -Xlinker Info.plist
codesign --force --sign - --identifier local.greenhouse.mjwsd06-pair build/mjwsd06-pair 2>/dev/null
echo "Built $(pwd)/build/mjwsd06-pair"
