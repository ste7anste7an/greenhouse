import CommonCrypto
import CryptoKit
import Foundation

typealias Bytes = [UInt8]

struct ToolError: Error, CustomStringConvertible {
    let description: String
    init(_ text: String) { description = text }
}

func hex(_ bytes: Bytes) -> String { bytes.map { String(format: "%02x", $0) }.joined() }

func unhex(_ text: String) -> Bytes? {
    let digits = Array(text.utf8)
    guard digits.count % 2 == 0 else { return nil }
    var out = Bytes()
    for i in stride(from: 0, to: digits.count, by: 2) {
        guard let pair = String(bytes: digits[i...i + 1], encoding: .ascii),
              pair.allSatisfy(\.isHexDigit), let value = UInt8(pair, radix: 16) else { return nil }
        out.append(value)
    }
    return out
}

func randomBytes(_ count: Int) -> Bytes {
    var generator = SystemRandomNumberGenerator()
    return (0..<count).map { _ in UInt8.random(in: 0...255, using: &generator) }
}

func hkdf(_ secret: Bytes, salt: Bytes, info: String) -> Bytes {
    let key = HKDF<SHA256>.deriveKey(inputKeyMaterial: SymmetricKey(data: secret), salt: salt,
                                     info: Array(info.utf8), outputByteCount: 64)
    return key.withUnsafeBytes { Bytes($0) }
}

func hmac(_ key: Bytes, _ message: Bytes) -> Bytes {
    Bytes(HMAC<SHA256>.authenticationCode(for: message, using: SymmetricKey(data: key)))
}

private func aesBlock(_ key: Bytes, _ block: Bytes) -> Bytes {
    var out = Bytes(repeating: 0, count: 16)
    var moved = 0
    let status = CCCrypt(CCOperation(kCCEncrypt), CCAlgorithm(kCCAlgorithmAES), CCOptions(kCCOptionECBMode),
                         key, key.count, nil, block, 16, &out, 16, &moved)
    precondition(status == kCCSuccess && moved == 16)
    return out
}

/// AES-CCM encryption (RFC 3610). Apple's public crypto libraries do not offer CCM.
func ccmEncrypt(key: Bytes, nonce: Bytes, aad: Bytes, plaintext: Bytes, tagLength: Int) -> Bytes {
    let lengthBytes = 15 - nonce.count
    func lengthField(_ value: Int) -> Bytes {
        (0..<lengthBytes).map { i in
            let shift = 8 * (lengthBytes - 1 - i)
            return shift < 64 ? UInt8(truncatingIfNeeded: value >> shift) : 0
        }
    }
    let flags = UInt8((aad.isEmpty ? 0 : 64) + ((tagLength - 2) / 2) * 8 + lengthBytes - 1)
    var blocks = [flags] + nonce + lengthField(plaintext.count)
    func pad() { while blocks.count % 16 != 0 { blocks.append(0) } }
    if !aad.isEmpty {
        blocks += [UInt8(aad.count >> 8), UInt8(aad.count & 255)] + aad
        pad()
    }
    blocks += plaintext
    pad()
    var mac = Bytes(repeating: 0, count: 16)
    for start in stride(from: 0, to: blocks.count, by: 16) {
        mac = aesBlock(key, zip(mac, blocks[start..<start + 16]).map { $0 ^ $1 })
    }
    func stream(_ counter: Int) -> Bytes { aesBlock(key, [UInt8(lengthBytes - 1)] + nonce + lengthField(counter)) }
    var out = Bytes()
    for start in stride(from: 0, to: plaintext.count, by: 16) {
        let part = plaintext[start..<min(start + 16, plaintext.count)]
        out += zip(part, stream(start / 16 + 1)).map { $0 ^ $1 }
    }
    return out + zip(mac, stream(0)).prefix(tagLength).map { $0 ^ $1 }
}
