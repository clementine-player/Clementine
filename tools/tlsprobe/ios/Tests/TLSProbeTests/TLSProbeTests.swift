// Connects to tools/tlsprobe/refserver.sh's ports and prints one "TLSPROBE {json}" line per case.
// Set TLSPROBE_HOST to the server's address (default 127.0.0.1, which a simulator shares with
// its Mac). The test never fails on a refused handshake: refusals are results.
import Foundation
import Network
import Security
import XCTest

private let psk: [UInt8] = Array(0..<32)
private let exporterLabel = "EXPORTER-clementine-probe"

struct Case {
    let port: UInt16
    let name: String
    var tls13Only = true
    var psk: PSKMode = .none
    var www = true
    enum PSKMode { case none, tls13, tls12 }
}

private let cases: [Case] = [
    Case(port: 4400, name: "baseline", tls13Only: false),
    Case(port: 4401, name: "group-X25519MLKEM768"),
    Case(port: 4402, name: "group-SecP256r1MLKEM768"),
    Case(port: 4403, name: "group-SecP384r1MLKEM1024"),
    Case(port: 4404, name: "group-MLKEM512"),
    Case(port: 4405, name: "group-MLKEM768"),
    Case(port: 4406, name: "group-MLKEM1024"),
    Case(port: 4407, name: "group-X25519"),
    Case(port: 4408, name: "group-secp256r1"),
    Case(port: 4411, name: "cert-ecdsa"),
    Case(port: 4412, name: "cert-rsa"),
    Case(port: 4413, name: "cert-ed25519"),
    Case(port: 4414, name: "cert-mldsa44"),
    Case(port: 4415, name: "cert-mldsa65"),
    Case(port: 4416, name: "cert-mldsa87"),
    Case(port: 4421, name: "psk13", psk: .tls13),
    Case(port: 4422, name: "psk12", tls13Only: false, psk: .tls12),
    Case(port: 4423, name: "psk13-mlkem1024", psk: .tls13),
    Case(port: 4430, name: "exporter", www: false),
]

private func host() -> String {
    ProcessInfo.processInfo.environment["TLSPROBE_HOST"] ?? "127.0.0.1"
}

private func emit(_ fields: [String: Any]) {
    var f = fields
    f["os"] = ProcessInfo.processInfo.operatingSystemVersionString
    #if targetEnvironment(simulator)
    f["platform"] = "ios-simulator"
    #elseif os(iOS)
    f["platform"] = "ios-device"
    #else
    f["platform"] = "macos"
    #endif
    let data = try! JSONSerialization.data(withJSONObject: f, options: [.sortedKeys])
    print("TLSPROBE " + String(decoding: data, as: UTF8.self))
}

/// Picks out the lines of s_server's -www page that describe the client's offer and the session.
private func summarize(page: String) -> [String: String] {
    var out: [String: String] = [:]
    for line in page.split(separator: "\n") {
        for key in ["Supported groups", "Shared groups", "Signature Algorithms",
                    "Shared Signature Algorithms", "Protocol", "Cipher"] {
            let prefix = key + ":"
            let trimmed = line.trimmingCharacters(in: .whitespaces)
            if trimmed.hasPrefix(prefix), out[key] == nil {
                out[key] = String(trimmed.dropFirst(prefix.count)).trimmingCharacters(in: .whitespaces)
            }
        }
    }
    return out
}

private func dispatchData(_ bytes: [UInt8]) -> __DispatchData {
    bytes.withUnsafeBytes { DispatchData(bytes: $0) } as __DispatchData
}

final class TLSProbeTests: XCTestCase {
    func testNetworkFramework() {
        for c in cases { runNW(c) }
    }

    func testURLSession() {
        for c in cases where c.psk == .none && c.www { runURLSession(c) }
    }

    private func runNW(_ c: Case) {
        let tls = NWProtocolTLS.Options()
        let opts = tls.securityProtocolOptions
        sec_protocol_options_set_min_tls_protocol_version(opts, c.tls13Only || c.psk == .tls13 ? .TLSv13 : .TLSv12)
        if c.psk == .tls12 { sec_protocol_options_set_max_tls_protocol_version(opts, .TLSv12) }
        sec_protocol_options_set_verify_block(opts, { _, _, complete in complete(true) }, .global())
        if c.psk != .none {
            sec_protocol_options_add_pre_shared_key(opts, dispatchData(psk), dispatchData(Array("clementine".utf8)))
            if c.psk == .tls12 {
                // TLS_PSK_WITH_AES_128_GCM_SHA256, which tls_ciphersuite_t may not name.
                if let suite = tls_ciphersuite_t(rawValue: 0x00A8) {
                    sec_protocol_options_append_tls_ciphersuite(opts, suite)
                }
            }
        }
        let params = NWParameters(tls: tls, tcp: NWProtocolTCP.Options())
        let conn = NWConnection(host: NWEndpoint.Host(host()), port: NWEndpoint.Port(rawValue: c.port)!, using: params)
        let done = DispatchSemaphore(value: 0)
        var result: [String: Any] = ["api": "Network.framework", "case": c.name, "port": Int(c.port)]
        var finished = false
        let queue = DispatchQueue(label: "probe")
        func finish(_ extra: [String: Any]) {
            if finished { return }
            finished = true
            result.merge(extra) { $1 }
            conn.cancel()
            done.signal()
        }
        conn.stateUpdateHandler = { state in
            switch state {
            case .ready:
                var r: [String: Any] = ["ok": true]
                if let meta = conn.metadata(definition: NWProtocolTLS.definition) as? NWProtocolTLS.Metadata {
                    let m = meta.securityProtocolMetadata
                    r["version"] = String(describing: sec_protocol_metadata_get_negotiated_tls_protocol_version(m).rawValue)
                    r["ciphersuite"] = String(format: "0x%04X", sec_protocol_metadata_get_negotiated_tls_ciphersuite(m).rawValue)
                    let label = Array(exporterLabel.utf8)
                    if let secret = label.withUnsafeBufferPointer({ buf in
                        sec_protocol_metadata_create_secret(m, buf.count, buf.baseAddress!, 32)
                    }) {
                        let bytes = [UInt8](secret as DispatchData)
                        r["exporter"] = bytes.map { String(format: "%02X", $0) }.joined()
                    } else {
                        r["exporter"] = NSNull()
                    }
                }
                let request = c.www ? "GET / HTTP/1.0\r\n\r\n" : "probe\n"
                conn.send(content: request.data(using: .utf8), completion: .contentProcessed { _ in })
                if !c.www {
                    queue.asyncAfter(deadline: .now() + 1) { finish(r) }
                    return
                }
                var page = Data()
                func read() {
                    conn.receive(minimumIncompleteLength: 1, maximumLength: 65536) { data, _, isComplete, error in
                        if let data { page.append(data) }
                        if isComplete || error != nil {
                            r["server_view"] = summarize(page: String(decoding: page, as: UTF8.self))
                            finish(r)
                        } else { read() }
                    }
                }
                read()
            case .failed(let error):
                finish(["ok": false, "error": String(describing: error)])
            case .waiting(let error):
                finish(["ok": false, "error": "waiting: " + String(describing: error)])
            default: break
            }
        }
        conn.start(queue: queue)
        if done.wait(timeout: .now() + 15) == .timedOut {
            queue.sync { finish(["ok": false, "error": "timeout"]) }
        }
        emit(result)
    }

    private func runURLSession(_ c: Case) {
        final class TrustAll: NSObject, URLSessionDelegate {
            func urlSession(_ session: URLSession, didReceive challenge: URLAuthenticationChallenge,
                            completionHandler: @escaping (URLSession.AuthChallengeDisposition, URLCredential?) -> Void) {
                if let trust = challenge.protectionSpace.serverTrust {
                    completionHandler(.useCredential, URLCredential(trust: trust))
                } else {
                    completionHandler(.performDefaultHandling, nil)
                }
            }
        }
        let config = URLSessionConfiguration.ephemeral
        config.timeoutIntervalForRequest = 10
        if c.tls13Only { config.tlsMinimumSupportedProtocolVersion = .TLSv13 }
        let session = URLSession(configuration: config, delegate: TrustAll(), delegateQueue: nil)
        let done = DispatchSemaphore(value: 0)
        var result: [String: Any] = ["api": "URLSession", "case": c.name, "port": Int(c.port)]
        let url = URL(string: "https://\(host()):\(c.port)/")!
        session.dataTask(with: url) { data, _, error in
            if let error {
                result["ok"] = false
                result["error"] = String(describing: error)
            } else {
                result["ok"] = true
                result["server_view"] = summarize(page: String(decoding: data ?? Data(), as: UTF8.self))
            }
            done.signal()
        }.resume()
        _ = done.wait(timeout: .now() + 20)
        session.invalidateAndCancel()
        emit(result)
    }
}
