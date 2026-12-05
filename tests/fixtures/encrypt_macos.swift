// Fixture credentials use the same IV, ciphertext, tag layout as the app.
import CryptoKit
import Foundation

let key = SymmetricKey(data: Data(CommandLine.arguments[1].utf8))
let box = try AES.GCM.seal(Data("isolated-upgrade-fixture".utf8), using: key)
print("v1:" + (Data(box.nonce) + box.ciphertext + box.tag).base64EncodedString())
