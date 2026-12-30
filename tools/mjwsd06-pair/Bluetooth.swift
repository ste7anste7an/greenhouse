import CoreBluetooth
import Foundation

let xiaomiService = CBUUID(string: "FE95")

struct Beacon {
    let flags: UInt16
    let model: UInt16
    let mac: String?
    // Bit meanings come from public MiBeacon documentation.
    var registered: Bool { flags & 0x0100 != 0 }
    var version: Int { Int(flags >> 12) }
    var isMjwsd06mmc: Bool { mjwsd06mmcModels.contains(model) }

    init?(_ data: Data) {
        let bytes = Bytes(data)
        guard bytes.count >= 5 else { return nil }
        flags = UInt16(bytes[0]) | UInt16(bytes[1]) << 8
        model = UInt16(bytes[2]) | UInt16(bytes[3]) << 8
        mac = flags & 0x10 != 0 && bytes.count >= 11
            ? bytes[5..<11].reversed().map { String(format: "%02X", $0) }.joined(separator: ":") : nil
    }
}

struct Sighting {
    let peripheral: CBPeripheral
    var name: String
    var rssi: Int
    var beacon: Beacon
    var mac: String?
    var connectable: Bool
}

final class Radio: NSObject, CBCentralManagerDelegate, CBPeripheralDelegate, Transport {
    private let condition = NSCondition()
    private var central: CBCentralManager!
    private var sightings: [UUID: Sighting] = [:]
    private var inbox: [(Channel, Bytes)] = []
    private var peripheral: CBPeripheral?
    private var characteristics: [Channel: CBCharacteristic] = [:]
    private var subscribed = Set<CBUUID>()
    private var connected = false
    private var failure: String?
    private(set) var firmware: String?

    override init() {
        super.init()
        central = CBCentralManager(delegate: self, queue: DispatchQueue(label: "bluetooth"))
    }

    private func update(_ change: () -> Void) {
        condition.lock()
        change()
        condition.broadcast()
        condition.unlock()
    }

    @discardableResult
    private func wait(_ seconds: TimeInterval, _ ready: () -> Bool) -> Bool {
        let deadline = Date().addingTimeInterval(seconds)
        condition.lock()
        defer { condition.unlock() }
        while !ready() { if !condition.wait(until: deadline) { return ready() } }
        return true
    }

    func powerOn() throws {
        wait(30) { [.poweredOn, .poweredOff, .unauthorized, .unsupported].contains(central.state) }
        switch central.state {
        case .poweredOn: return
        case .poweredOff: throw ToolError("Bluetooth is off on this Mac.")
        case .unauthorized: throw ToolError("macOS has not allowed Bluetooth. See System Settings > Privacy & Security > Bluetooth.")
        default: throw ToolError("Bluetooth is not available.")
        }
    }

    func scan(seconds: TimeInterval, until found: (Sighting) -> Bool = { _ in false }) throws -> [Sighting] {
        try powerOn()
        // Scan without a filter: some sensors put FE95 only in the service data.
        central.scanForPeripherals(withServices: nil, options: [CBCentralManagerScanOptionAllowDuplicatesKey: true])
        wait(seconds) { sightings.values.contains(where: found) }
        central.stopScan()
        condition.lock()
        defer { condition.unlock() }
        return sightings.values.sorted { $0.rssi > $1.rssi }
    }

    func connect(_ target: CBPeripheral) throws {
        update {   // Forget an earlier connection.
            (connected, failure) = (false, nil)
            subscribed.removeAll()
            inbox.removeAll()
            characteristics.removeAll()
        }
        peripheral = target
        target.delegate = self
        central.connect(target)
        guard wait(20, { connected || failure != nil }), failure == nil else {
            central.cancelPeripheralConnection(target)
            throw ToolError(failure ?? "Could not connect. Tap the sensor's button and try again.")
        }
        target.discoverServices([xiaomiService, CBUUID(string: "180A")])
        guard wait(15, { subscribed.count == 2 || failure != nil }), failure == nil else {
            throw ToolError(failure ?? "The Xiaomi login service did not become ready.")
        }
        wait(2) { firmware != nil }
    }

    func disconnect() {
        guard let peripheral else { return }
        central.cancelPeripheralConnection(peripheral)
        wait(3) { !connected }
    }

    var maximumWrite: Int { peripheral?.maximumWriteValueLength(for: .withoutResponse) ?? 20 }

    func send(_ channel: Channel, _ bytes: Bytes) throws {
        condition.lock()
        let problem = failure
        let target = characteristics[channel]
        condition.unlock()
        if let problem { throw ToolError(problem) }
        guard let peripheral, let target else { throw ToolError("Not connected.") }
        let type: CBCharacteristicWriteType = target.properties.contains(.write) ? .withResponse : .withoutResponse
        peripheral.writeValue(Data(bytes), for: target, type: type)
        if type == .withoutResponse { Thread.sleep(forTimeInterval: 0.03) }
    }

    func receive(timeout: TimeInterval) throws -> (Channel, Bytes)? {
        wait(timeout) { !inbox.isEmpty || failure != nil }
        condition.lock()
        defer { condition.unlock() }
        if !inbox.isEmpty { return inbox.removeFirst() }
        if let failure { throw ToolError(failure) }
        return nil
    }

    func centralManagerDidUpdateState(_ central: CBCentralManager) { update {} }

    func centralManager(_ central: CBCentralManager, didDiscover found: CBPeripheral,
                        advertisementData: [String: Any], rssi: NSNumber) {
        guard let services = advertisementData[CBAdvertisementDataServiceDataKey] as? [CBUUID: Data],
              let data = services[xiaomiService], let beacon = Beacon(data) else { return }
        let name = advertisementData[CBAdvertisementDataLocalNameKey] as? String ?? found.name ?? ""
        let connectable = (advertisementData[CBAdvertisementDataIsConnectable] as? NSNumber)?.boolValue ?? false
        update {
            let old = sightings[found.identifier]
            sightings[found.identifier] = Sighting(
                peripheral: found, name: name.isEmpty ? old?.name ?? "" : name, rssi: rssi.intValue,
                beacon: beacon, mac: beacon.mac ?? old?.mac, connectable: connectable || old?.connectable == true)
        }
    }

    func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) { update { connected = true } }

    func centralManager(_ central: CBCentralManager, didFailToConnect peripheral: CBPeripheral, error: Error?) {
        update { failure = "Could not connect: \(error?.localizedDescription ?? "unknown error")" }
    }

    func centralManager(_ central: CBCentralManager, didDisconnectPeripheral peripheral: CBPeripheral, error: Error?) {
        update {
            connected = false
            failure = "The sensor disconnected: \(error?.localizedDescription ?? "no reason given")"
        }
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
        guard let service = peripheral.services?.first(where: { $0.uuid == xiaomiService }) else {
            return update { failure = "This device has no Xiaomi login service." }
        }
        peripheral.discoverCharacteristics([CBUUID(string: "0010"), CBUUID(string: "0019")], for: service)
        if let information = peripheral.services?.first(where: { $0.uuid == CBUUID(string: "180A") }) {
            peripheral.discoverCharacteristics([CBUUID(string: "2A26")], for: information)
        }
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverCharacteristicsFor service: CBService, error: Error?) {
        let found = service.characteristics ?? []
        if service.uuid != xiaomiService {
            found.first.map { peripheral.readValue(for: $0) }
            return
        }
        guard let control = found.first(where: { $0.uuid == CBUUID(string: "0010") }),
              let transfer = found.first(where: { $0.uuid == CBUUID(string: "0019") }) else {
            return update { failure = "The Xiaomi login characteristics are missing." }
        }
        update { characteristics = [.control: control, .transfer: transfer] }
        peripheral.setNotifyValue(true, for: control)
        peripheral.setNotifyValue(true, for: transfer)
    }

    func peripheral(_ peripheral: CBPeripheral, didUpdateNotificationStateFor item: CBCharacteristic, error: Error?) {
        update {
            if let error { failure = "Could not enable notifications: \(error.localizedDescription)" }
            else { subscribed.insert(item.uuid) }
        }
    }

    func peripheral(_ peripheral: CBPeripheral, didUpdateValueFor item: CBCharacteristic, error: Error?) {
        guard error == nil, let value = item.value else { return }
        update {
            if item.uuid == CBUUID(string: "2A26") {
                firmware = String(decoding: value.filter { $0 != 0 }, as: UTF8.self)
                return
            }
            for (channel, known) in characteristics where known.uuid == item.uuid { inbox.append((channel, Bytes(value))) }
        }
    }

    func peripheral(_ peripheral: CBPeripheral, didWriteValueFor item: CBCharacteristic, error: Error?) {
        if let error { update { failure = "The sensor refused a write: \(error.localizedDescription)" } }
    }
}
