import CryptoKit
import Foundation

/// A software sensor that follows the same published steps from the other side.
/// It proves that this tool is consistent, not that a real sensor behaves this way.
private final class FakeSensor: Transport {
    let single: Bool
    let maximumWrite = 182
    private(set) var token: Bytes = []
    private(set) var bindKey: Bytes = []
    private(set) var deviceId: Bytes = []
    private var outbox: [(Channel, Bytes)] = []
    private var queued: [(UInt8, Bytes)] = []
    private var sending: Bytes = []
    private var incomingType: UInt8 = 0, incomingCount = 0
    private var incoming: [Int: Bytes] = [:]
    private var dropOne: Bool
    private(set) var sizeAgreed = false
    private var challenge: Bytes = [], answer: Bytes = [], pendingKeys: PairingKeys?

    init(single: Bool) { self.single = single; dropOne = !single }

    private func start() {
        guard sending.isEmpty, !queued.isEmpty else { return }
        let (type, payload) = queued.removeFirst()
        sending = payload
        if single { outbox.append((.transfer, [0, 0, 2, type] + payload)) }
        else { outbox.append((.transfer, [0, 0, 0, type, UInt8((payload.count + 17) / 18), 0])) }
    }

    private func queue(_ type: UInt8, _ payload: Bytes) { queued.append((type, payload)); start() }

    func send(_ channel: Channel, _ bytes: Bytes) throws {
        if channel == .control {
            switch bytes[0] {
            case 0xa4: outbox.append((.transfer, [0, 0, 4, 0, 6, 0x12]))
            case 0xa2: queue(0, [1, 0, 0, 0])
            case 0x13:
                if let keys = pendingKeys { (token, bindKey) = (keys.token, keys.bindKey) }
                outbox.append((.control, [pendingKeys == nil ? 0x12 : 0x11, 0, 0, 0]))
            default: break
            }
        } else if bytes[0...2] == [0, 0, 5] {
            sizeAgreed = bytes[5] == 0x12
        } else if bytes == [0, 0, 1, 1] {
            for (i, at) in stride(from: 0, to: sending.count, by: 18).enumerated() {
                outbox.append((.transfer, [UInt8(i + 1), 0] + sending[at..<min(at + 18, sending.count)]))
            }
        } else if bytes == [0, 0, 1, 0] || bytes == [0, 0, 3, 0] {
            sending = []
            start()
        } else if bytes[0] == 0, bytes[1] == 0, bytes[2] == 0 {
            (incomingType, incomingCount, incoming) = (bytes[3], Int(bytes[4]), [:])
            outbox.append((.transfer, [0, 0, 1, 1]))
        } else {
            if dropOne, bytes[0] == 2 {   // Lose one packet to exercise the resend path.
                dropOne = false
                outbox.append((.transfer, [0, 0, 1, 5, 2, 0]))
                return
            }
            incoming[Int(bytes[0])] = Bytes(bytes[2...])
            if incoming.count == incomingCount { try complete((1...incomingCount).flatMap { incoming[$0]! }) }
        }
    }

    private func complete(_ message: Bytes) throws {
        outbox.append((.transfer, [0, 0, 1, 0]))
        switch incomingType {
        case 3:
            let mine = P256.KeyAgreement.PrivateKey()
            let shared = try mine.sharedSecretFromKeyAgreement(with: .init(rawRepresentation: message))
            pendingKeys = PairingKeys(sharedSecret: shared.withUnsafeBytes { Bytes($0) })
            queue(3, Bytes(mine.publicKey.rawRepresentation))
        case 0:
            // In CCM, encrypting the ciphertext again gives back the plaintext.
            let key = pendingKeys!.deviceIdKey
            let plain = Bytes(ccmEncrypt(key: key, nonce: deviceIdNonce, aad: deviceIdAad,
                                         plaintext: Bytes(message.dropLast(4)), tagLength: 4).dropLast(4))
            let valid = ccmEncrypt(key: key, nonce: deviceIdNonce, aad: deviceIdAad,
                                   plaintext: plain, tagLength: 4) == message
            if valid { deviceId = plain } else { pendingKeys = nil }
        case 0x0b:
            challenge = message
            answer = randomBytes(16)
            let material = hkdf(token, salt: challenge + answer, info: "mible-login-info")
            queue(0x0d, answer)
            queue(0x0c, hmac(Bytes(material[0..<16]), answer + challenge))
        case 0x0a:
            let material = hkdf(token, salt: challenge + answer, info: "mible-login-info")
            let valid = hmac(Bytes(material[16..<32]), challenge + answer) == message
            outbox.append((.control, [valid ? 0x21 : 0x23, 0, 0, 0]))
        default: break
        }
    }

    func receive(timeout: TimeInterval) throws -> (Channel, Bytes)? { outbox.isEmpty ? nil : outbox.removeFirst() }
}

func runSelfTest() throws {
    func check(_ ok: Bool, _ what: String) throws {
        guard ok else { throw ToolError("FAILED: \(what)") }
        print("ok  \(what)")
    }
    // RFC 3610, packet vector 1.
    let sealed = ccmEncrypt(key: Array(0xc0...0xcf), nonce: unhex("00000003020100a0a1a2a3a4a5")!,
                            aad: Array(0...7), plaintext: Array(8...0x1e), tagLength: 8)
    try check(hex(sealed) == "588c979a61c663d2f066d0c2c0f989806d5f6b61dac38417e8d12cfdf926e0", "AES-CCM matches RFC 3610")
    // RFC 5869, test case 3 (empty salt and info), first 42 bytes.
    let derived = hkdf(Bytes(repeating: 0x0b, count: 22), salt: [], info: "")
    try check(hex(Bytes(derived.prefix(42))) ==
        "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8", "HKDF matches RFC 5869")

    for single in [false, true] {
        let mode = single ? "single-packet" : "fragmented"
        let sensor = FakeSensor(single: single)
        let session = XiaomiSession(sensor)
        session.settleTime = 0
        if !single {
            let agreed = try session.negotiate()
            try check(agreed && sensor.sizeAgreed, "\(mode): packet size agreed")
        }
        try check(try session.deviceInfo().deviceId.isEmpty, "\(mode): new sensor has no device ID")
        let id = randomDeviceId()
        var saved = Bytes()
        let keys = try session.register(deviceId: id) { saved = $0.token }
        try check(keys.token == sensor.token && keys.bindKey == sensor.bindKey, "\(mode): both sides derive the same keys")
        try check(sensor.deviceId == id && saved == keys.token, "\(mode): device ID received, keys saved before commit")
        try session.login(token: keys.token)
        try check(true, "\(mode): login works with the new token")
        do {
            try XiaomiSession(sensor).login(token: randomBytes(12))
            throw ToolError("FAILED: \(mode): a wrong token was accepted")
        } catch let error as ToolError where error.description.contains("does not match") {
            try check(true, "\(mode): a wrong token is rejected")
        }
    }
}
