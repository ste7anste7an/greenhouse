import Foundation

let mjwsd06mmcModels: Set<UInt16> = [0x55b5, 0x5bea]   // Same IDs as the C6L firmware.
setbuf(stdout, nil)

let usage = """
Usage:
  mjwsd06-pair scan [seconds]            List nearby MJWSD06MMC sensors (no connection)
  mjwsd06-pair info ID                   Connect and read the device ID (changes nothing)
  mjwsd06-pair probe ID                  Test how pairing starts; stops before any keys
  mjwsd06-pair pair ID [--negotiate] [--chunk N]
                                         Register a NEW sensor and save its keys
  mjwsd06-pair verify ID KEYFILE         Log in with a saved token
  mjwsd06-pair selftest                  Test without Bluetooth
ID is the start of the identifier that scan prints. Add --verbose to see the messages.
"""

func describe(_ s: Sighting) -> String {
    let state = s.beacon.registered ? "REGISTERED" : "not registered"
    return "\(s.peripheral.identifier.uuidString)  \(s.rssi) dBm  \(state)  MAC \(s.mac ?? "not broadcast")"
        + "  model \(String(format: "%04x", s.beacon.model))  flags \(String(format: "%04x", s.beacon.flags))"
        + "  \(s.connectable ? "connectable" : "not connectable")  \(s.name)"
}

func find(_ prefix: String, _ radio: Radio) throws -> Sighting {
    guard prefix.count >= 4 else { throw ToolError("Give at least the first 4 characters of the ID.") }
    let matches: (Sighting) -> Bool = {
        $0.beacon.isMjwsd06mmc && $0.peripheral.identifier.uuidString.lowercased().hasPrefix(prefix.lowercased())
    }
    print("Looking for the sensor. Tap its button if this takes long.")
    let found = try radio.scan(seconds: 40, until: { matches($0) && $0.connectable }).filter(matches)
    guard found.count == 1 else {
        throw ToolError(found.isEmpty ? "No MJWSD06MMC with that ID was seen." : "That ID matches more than one sensor.")
    }
    print(describe(found[0]))
    return found[0]
}

func save(_ keys: PairingKeys, deviceId: Bytes, sensor: Sighting, status: String, to file: URL) throws {
    let values = ["status": status, "sensor": sensor.peripheral.identifier.uuidString, "mac": sensor.mac ?? "",
                  "deviceId": String(decoding: deviceId.filter { $0 != 0 }, as: UTF8.self),
                  "token": hex(keys.token), "bindKey": hex(keys.bindKey)]
    let data = try JSONSerialization.data(withJSONObject: values, options: [.prettyPrinted, .sortedKeys])
    let folder = file.deletingLastPathComponent()
    try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true,
                                            attributes: [.posixPermissions: 0o700])
    if !FileManager.default.fileExists(atPath: file.path) {
        guard FileManager.default.createFile(atPath: file.path, contents: nil, attributes: [.posixPermissions: 0o600])
        else { throw ToolError("Cannot create \(file.path).") }
    }
    let handle = try FileHandle(forWritingTo: file)
    try handle.truncate(atOffset: 0)
    try handle.write(contentsOf: data)
    try handle.synchronize()
    try handle.close()
}

func run() throws {
    var args = Array(CommandLine.arguments.dropFirst())
    let verbose = args.contains("--verbose")
    args.removeAll { $0 == "--verbose" }
    let negotiate = args.contains("--negotiate")
    args.removeAll { $0 == "--negotiate" }
    var chunk: Int?
    if let at = args.firstIndex(of: "--chunk") {
        guard at + 1 < args.count, let value = Int(args[at + 1]), (18...240).contains(value) else { throw ToolError(usage) }
        chunk = value
        args.removeSubrange(at...at + 1)
    }
    func session(_ radio: Radio) -> XiaomiSession {
        let session = XiaomiSession(radio, chunk: chunk)
        if verbose { session.log = { print($0) } }
        return session
    }

    switch (args.first, args.count) {
    case ("selftest", 1):
        try runSelfTest()
        print("Self-test passed.")

    case ("scan", 1), ("scan", 2):
        guard let seconds = args.count == 2 ? Double(args[1]) : 20, (1...300).contains(seconds) else { throw ToolError(usage) }
        print("Scanning for \(Int(seconds)) seconds...")
        let all = try Radio().scan(seconds: seconds)
        let sensors = all.filter(\.beacon.isMjwsd06mmc)
        sensors.forEach { print(describe($0)) }
        print("\(sensors.count) MJWSD06MMC found; \(all.count - sensors.count) other Xiaomi device(s) nearby.")

    case ("info", 2):
        let radio = Radio()
        let sensor = try find(args[1], radio)
        try radio.connect(sensor.peripheral)
        defer { radio.disconnect() }
        print("Firmware: \(radio.firmware ?? "not reported")")
        let info = try session(radio).deviceInfo()
        print("Capabilities: \(hex(info.capabilities))")
        print("Device ID: \(info.deviceId.isEmpty ? "none" : "\(String(decoding: info.deviceId, as: UTF8.self)) (\(info.deviceId.count) bytes)")")

    case ("probe", 2):
        let radio = Radio()
        let sensor = try find(args[1], radio)
        guard !sensor.beacon.registered else { throw ToolError("This sensor says it is already registered, so I stopped.") }
        let variants: [(String, (XiaomiSession) throws -> Void)] = [
            ("1. pause before the request", { _ = try $0.deviceInfo() }),
            ("2. agree a packet size first", { _ = try $0.negotiate(); _ = try $0.deviceInfo() }),
            ("3. packet size only, no device information", { _ = try $0.negotiate() }),
        ]
        var results: [String] = []
        for (name, prepare) in variants {
            print("\n\(name)")
            do {
                try radio.connect(sensor.peripheral)
                if results.isEmpty { print("Firmware: \(radio.firmware ?? "not reported"), largest write \(radio.maximumWrite) bytes") }
                let xiaomi = XiaomiSession(radio, chunk: chunk)
                xiaomi.log = { print($0) }
                try prepare(xiaomi)
                try xiaomi.probeStart()
                results.append("\(name): ACCEPTED")
            } catch { results.append("\(name): \(error)") }
            radio.disconnect()
            Thread.sleep(forTimeInterval: 2)
        }
        print("\nResults (no keys were exchanged):\n" + results.joined(separator: "\n"))

    case ("pair", 2):
        let radio = Radio()
        let sensor = try find(args[1], radio)
        guard !sensor.beacon.registered else {
            throw ToolError("This sensor says it is already registered, so I stopped: pairing would invalidate its current keys.")
        }
        print("Pairing gives this sensor new keys. Any earlier token and bind key stop working.")
        print("Type PAIR to continue: ", terminator: "")
        guard readLine() == "PAIR" else { throw ToolError("Stopped. Nothing was changed.") }

        try radio.connect(sensor.peripheral)
        defer { radio.disconnect() }
        let xiaomi = session(radio)
        print("Firmware: \(radio.firmware ?? "not reported")")
        if negotiate { print("Packet size agreed: \(try xiaomi.negotiate() ? "yes" : "no reply")") }
        let info = try xiaomi.deviceInfo()
        print("Capabilities: \(hex(info.capabilities))")
        guard info.deviceId.isEmpty || info.deviceId.count == 20 else {
            throw ToolError("Unexpected device ID size (\(info.deviceId.count) bytes). Nothing was changed.")
        }
        let deviceId = info.deviceId.isEmpty ? randomDeviceId() : info.deviceId
        print(info.deviceId.isEmpty ? "No device ID yet; using a random one." : "Keeping the sensor's device ID.")

        let stamp = Int(Date().timeIntervalSince1970)
        let file = FileManager.default.homeDirectoryForCurrentUser
            .appendingPathComponent(".greenhouse/ble-keys/\(sensor.peripheral.identifier.uuidString.prefix(8))-\(stamp).json")
        let keys: PairingKeys
        do {
            keys = try xiaomi.register(deviceId: deviceId) {
                try save($0, deviceId: deviceId, sensor: sensor, status: "unconfirmed", to: file)
            }
        } catch {
            if FileManager.default.fileExists(atPath: file.path) {
                print("Not confirmed. The possible keys are in \(file.path); try 'verify' before pairing again.")
            }
            throw error
        }
        try save(keys, deviceId: deviceId, sensor: sensor, status: "registered", to: file)
        print("\nThe sensor accepted the pairing.\nTOKEN:    \(hex(keys.token))\nBIND KEY: \(hex(keys.bindKey))\nSaved in \(file.path)")
        print("Check it with: mjwsd06-pair verify \(sensor.peripheral.identifier.uuidString.prefix(8)) '\(file.path)'")

    case ("verify", 3):
        guard let json = try JSONSerialization.jsonObject(with: Data(contentsOf: URL(fileURLWithPath: args[2]))) as? [String: String],
              let token = json["token"].flatMap(unhex), token.count == 12 else { throw ToolError("No valid token in that file.") }
        let radio = Radio()
        let sensor = try find(args[1], radio)
        try radio.connect(sensor.peripheral)
        defer { radio.disconnect() }
        try session(radio).login(token: token)
        print("Login succeeded: the token is correct.")

    default:
        throw ToolError(usage)
    }
}

do { try run() } catch {
    FileHandle.standardError.write(Data("\(error)\n".utf8))
    exit(1)
}
