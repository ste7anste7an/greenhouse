import CryptoKit
import Foundation

enum Channel { case control, transfer }   // Characteristics 0x0010 and 0x0019.

protocol Transport: AnyObject {
    var maximumWrite: Int { get }
    func send(_ channel: Channel, _ bytes: Bytes) throws
    func receive(timeout: TimeInterval) throws -> (Channel, Bytes)?
}

struct PairingKeys {
    let token: Bytes      // 12 bytes, used for direct login.
    let bindKey: Bytes    // 16 bytes, used to decrypt broadcasts.
    let deviceIdKey: Bytes

    init(sharedSecret: Bytes) {
        let material = hkdf(sharedSecret, salt: [], info: "mible-setup-info")
        token = Bytes(material[0..<12])
        bindKey = Bytes(material[12..<28])
        deviceIdKey = Bytes(material[28..<44])
    }
}

let deviceIdNonce: Bytes = Array(0x10...0x1b)
let deviceIdAad: Bytes = Array("devID".utf8)

/// Xiaomi standard authentication, as publicly documented for older devices.
final class XiaomiSession {
    private let link: Transport
    private let forcedChunk: Int?
    private var singlePacketPeer = false
    private var agreedChunk: Int?
    var settleTime = 0.3
    var log: (String) -> Void = { _ in }

    init(_ link: Transport, chunk: Int? = nil) {
        self.link = link
        forcedChunk = chunk
    }

    private func write(_ channel: Channel, _ bytes: Bytes, secret: Bool = false) throws {
        log("  > \(channel) \(secret ? "(\(bytes.count) bytes)" : hex(bytes))")
        try link.send(channel, bytes)
    }

    private func next(_ channel: Channel, until deadline: Date, waitingFor what: String) throws -> Bytes {
        while true {
            let left = deadline.timeIntervalSinceNow
            guard left > 0, let (from, bytes) = try link.receive(timeout: left) else {
                throw ToolError("Timed out waiting for \(what).")
            }
            log("  < \(from) \(hex(bytes))")
            if from == .control, bytes.count == 4, bytes[1...] == [0, 0, 0] {
                switch bytes[0] {
                case 0x12: throw ToolError("The sensor refused registration (12).")
                case 0x22, 0x23: throw ToolError("The sensor refused the login (\(hex([bytes[0]]))).")
                case 0xe0...0xe3: throw ToolError("The sensor refused the request (\(hex([bytes[0]]))). It may already be registered or still be in an old session.")
                default: break
                }
            }
            if from == .transfer, bytes.count >= 4, bytes[0...2] == [0, 0, 4] {
                // Packet-size negotiation on newer firmware: accept the sensor's proposal.
                var reply = bytes
                reply[2] = 5
                if bytes[3] == 0, bytes.count == 6 {
                    // The last byte appears to be the payload per packet: 0x12 is the usual 18.
                    let size = min(Int(bytes[5]), link.maximumWrite - 2)
                    if size >= 18 {
                        reply[5] = UInt8(size)
                        agreedChunk = size
                    }
                }
                try write(.transfer, reply)
                continue
            }
            if from == channel { return bytes }
        }
    }

    func receiveMessage(_ what: String, timeout: TimeInterval = 10) throws -> Bytes {
        let deadline = Date().addingTimeInterval(timeout)
        while true {
            let head = try next(.transfer, until: deadline, waitingFor: what)
            guard head.count >= 4, head[0] == 0, head[1] == 0 else { continue }
            if head[2] == 2 {   // The complete message in one packet.
                singlePacketPeer = true
                try write(.transfer, [0, 0, 3, 0])
                return Bytes(head[4...])
            }
            guard head[2] == 0, head.count == 6 else { continue }   // Skip late acknowledgements.
            let count = Int(head[4]) | Int(head[5]) << 8
            guard count > 0, count <= 64 else { throw ToolError("Unexpected length for \(what).") }
            try write(.transfer, [0, 0, 1, 1])
            var parts: [Int: Bytes] = [:]
            while parts.count < count {
                let frame = try next(.transfer, until: deadline, waitingFor: what)
                guard frame.count > 2 else { continue }
                let index = Int(frame[0]) | Int(frame[1]) << 8
                if (1...count).contains(index) { parts[index] = Bytes(frame[2...]) }
            }
            try write(.transfer, [0, 0, 1, 0])
            return (1...count).flatMap { parts[$0]! }
        }
    }

    func sendMessage(type: UInt8, _ payload: Bytes, _ what: String, awaitReceipt: Bool = true) throws {
        let chunk = forcedChunk ?? agreedChunk ?? (singlePacketPeer ? max(18, link.maximumWrite - 2) : 18)
        let parts = stride(from: 0, to: payload.count, by: chunk).map {
            Bytes(payload[$0..<min($0 + chunk, payload.count)])
        }
        func sendPart(_ index: Int) throws {
            try write(.transfer, [UInt8(index & 255), UInt8(index >> 8)] + parts[index - 1], secret: true)
        }
        let deadline = Date().addingTimeInterval(10)
        try write(.transfer, [0, 0, 0, type, UInt8(parts.count & 255), UInt8(parts.count >> 8)])
        while try next(.transfer, until: deadline, waitingFor: "permission to send \(what)") != [0, 0, 1, 1] {}
        for index in 1...parts.count { try sendPart(index) }
        guard awaitReceipt else { return }
        while true {
            let reply = try next(.transfer, until: deadline, waitingFor: "receipt of \(what)")
            guard reply.count >= 4, reply[0...2] == [0, 0, 1] else { continue }
            switch reply[3] {
            case 0: return
            case 1: continue
            case 5:   // The sensor lists the packets it missed.
                for at in stride(from: 4, to: reply.count - 1, by: 2) {
                    let index = Int(reply[at]) | Int(reply[at + 1]) << 8
                    if (1...parts.count).contains(index) { try sendPart(index) }
                }
            default: throw ToolError("The sensor rejected \(what) (\(hex(reply))).")
            }
        }
    }

    /// Agrees a packet size first, as Xiaomi's app is reported to do. Returns false if there is no reply.
    func negotiate() throws -> Bool {
        try write(.control, [0xa4, 0, 0, 0])
        let deadline = Date().addingTimeInterval(1.5)
        while try receiveNegotiation(until: deadline) {}
        return agreedChunk != nil
    }

    private func receiveNegotiation(until deadline: Date) throws -> Bool {
        do { _ = try next(.transfer, until: deadline, waitingFor: "packet size"); return true }
        catch let error as ToolError where error.description.hasPrefix("Timed out") { return false }
    }

    /// Asks to start pairing and stops before any key is exchanged.
    func probeStart() throws {
        try write(.control, [0x15, 0, 0, 0])
        try write(.transfer, [0, 0, 0, 3, 4, 0])
        let deadline = Date().addingTimeInterval(6)
        while try next(.transfer, until: deadline, waitingFor: "permission to send the public key") != [0, 0, 1, 1] {}
    }

    /// Returns the four capability bytes and the device ID, which is empty on a new sensor.
    func deviceInfo() throws -> (capabilities: Bytes, deviceId: Bytes) {
        try write(.control, [0xa2, 0, 0, 0])
        let info = try receiveMessage("device information")
        guard info.count >= 4 else { throw ToolError("The device information is too short: \(hex(info))") }
        let id = Bytes(info[4...])
        Thread.sleep(forTimeInterval: settleTime)   // The sensor may ignore a request sent straight away.
        return (Bytes(info[0..<4]), id.allSatisfy { $0 == 0 } ? [] : id)
    }

    /// `save` runs before the sensor commits, so the keys survive a lost confirmation.
    func register(deviceId: Bytes, save: (PairingKeys) throws -> Void) throws -> PairingKeys {
        let mine = P256.KeyAgreement.PrivateKey()
        try write(.control, [0x15, 0, 0, 0])
        try sendMessage(type: 3, Bytes(mine.publicKey.rawRepresentation), "the public key")
        let peer = try receiveMessage("the sensor's public key")
        guard peer.count == 64 else { throw ToolError("Expected a 64-byte public key, got \(peer.count) bytes.") }
        let peerKey = try P256.KeyAgreement.PublicKey(rawRepresentation: peer)
        let shared = try mine.sharedSecretFromKeyAgreement(with: peerKey).withUnsafeBytes { Bytes($0) }
        let keys = PairingKeys(sharedSecret: shared)
        let sealed = ccmEncrypt(key: keys.deviceIdKey, nonce: deviceIdNonce, aad: deviceIdAad,
                                plaintext: deviceId, tagLength: 4)
        try sendMessage(type: 0, sealed, "the device ID")
        try save(keys)
        try write(.control, [0x13, 0, 0, 0])
        try waitForControl([0x11, 0, 0, 0], "registration confirmation")
        return keys
    }

    /// The same challenge-response login that the C6L uses.
    func login(token: Bytes) throws {
        let mine = randomBytes(16)
        try write(.control, [0x24, 0, 0, 0])
        try sendMessage(type: 0x0b, mine, "the login challenge", awaitReceipt: false)
        let theirs = try receiveMessage("the sensor's challenge")
        let proof = try receiveMessage("the sensor's proof")
        guard theirs.count == 16, proof.count == 32 else { throw ToolError("Unexpected login message size.") }
        let material = hkdf(token, salt: mine + theirs, info: "mible-login-info")
        guard hmac(Bytes(material[0..<16]), theirs + mine) == proof else {
            throw ToolError("The sensor's proof does not match this token.")
        }
        try sendMessage(type: 0x0a, hmac(Bytes(material[16..<32]), mine + theirs), "the login proof", awaitReceipt: false)
        try waitForControl([0x21, 0, 0, 0], "login confirmation")
    }

    private func waitForControl(_ expected: Bytes, _ what: String) throws {
        let deadline = Date().addingTimeInterval(10)
        while try next(.control, until: deadline, waitingFor: what) != expected {}
    }
}

/// A Xiaomi-style ID: 19 characters and a terminating zero.
func randomDeviceId() -> Bytes {
    let alphabet = Array("0123456789abcdefghijklmnopqrstuv".utf8)
    return Array("blt.3.1".utf8) + randomBytes(12).map { alphabet[Int($0) % alphabet.count] } + [0]
}
