// Media over TLS 1.3 PSK, the way the remotes would do it: an HTTP/1.1 client on an NWConnection
// with the pairing secret as PSK, plugged into URLSession (URLProtocol) for downloads and into
// AVPlayer (AVAssetResourceLoaderDelegate) for streaming. The server is pskproxy in front of
// media/rangeserver.py. Prints "MEDIAPROBE {json}" lines; checks fail the test.
import AVFoundation
import CryptoKit
import Foundation
import Network
import UniformTypeIdentifiers
import XCTest

private let mediaPort = UInt16(ProcessInfo.processInfo.environment["TLSPROBE_MEDIA_PORT"] ?? "8700")!
private let mediaHost = ProcessInfo.processInfo.environment["TLSPROBE_HOST"] ?? "127.0.0.1"
/// Where make-media.sh wrote the files, to check downloads against (same Mac as the simulator).
private let mediaDir = ProcessInfo.processInfo.environment["TLSPROBE_MEDIA_DIR"] ?? "/tmp/tlsprobe-media"

private func log(_ fields: [String: Any]) {
    var f = fields
    f["os"] = ProcessInfo.processInfo.operatingSystemVersionString
    let data = try! JSONSerialization.data(withJSONObject: f, options: [.sortedKeys])
    print("MEDIAPROBE " + String(decoding: data, as: UTF8.self))
}

// MARK: - HTTP/1.1 over a PSK NWConnection

final class PSKHTTPClient {
    struct Head {
        let status: Int
        let headers: [String: String]  // Lowercased names.
    }

    final class Request {
        fileprivate var connection: NWConnection?
        func cancel() { connection?.cancel() }
    }

    static let shared = PSKHTTPClient()
    private let queue = DispatchQueue(label: "psk-http")
    private(set) var negotiated: [String] = []

    private func parameters() -> NWParameters {
        let tls = NWProtocolTLS.Options()
        let opts = tls.securityProtocolOptions
        sec_protocol_options_set_min_tls_protocol_version(opts, .TLSv13)
        let key = Array<UInt8>(0..<32)
        let keyData = key.withUnsafeBytes { DispatchData(bytes: $0) } as __DispatchData
        let idData = Array("clementine".utf8).withUnsafeBytes { DispatchData(bytes: $0) } as __DispatchData
        sec_protocol_options_add_pre_shared_key(opts, keyData, idData)
        return NWParameters(tls: tls, tcp: NWProtocolTCP.Options())
    }

    /// GET path, with an optional Range header value. Calls back on its own queue.
    @discardableResult
    func get(_ path: String, range: String?, onHead: @escaping (Head) -> Void,
             onData: @escaping (Data) -> Void, onDone: @escaping (Error?) -> Void) -> Request {
        let request = Request()
        let conn = NWConnection(host: NWEndpoint.Host(mediaHost), port: NWEndpoint.Port(rawValue: mediaPort)!,
                                using: parameters())
        request.connection = conn
        var buffer = Data()
        var head: Head?
        var finished = false
        func finish(_ error: Error?) {
            if finished { return }
            finished = true
            conn.cancel()
            onDone(error)
        }
        func receive() {
            conn.receive(minimumIncompleteLength: 1, maximumLength: 256 * 1024) { data, _, isComplete, error in
                if let data {
                    if head == nil {
                        buffer.append(data)
                        if let end = buffer.range(of: Data("\r\n\r\n".utf8)) {
                            let text = String(decoding: buffer[..<end.lowerBound], as: UTF8.self)
                            var lines = text.components(separatedBy: "\r\n")
                            let status = Int(lines.removeFirst().split(separator: " ").dropFirst().first ?? "") ?? 0
                            var headers: [String: String] = [:]
                            for line in lines {
                                if let colon = line.firstIndex(of: ":") {
                                    headers[line[..<colon].lowercased()] =
                                        line[line.index(after: colon)...].trimmingCharacters(in: .whitespaces)
                                }
                            }
                            head = Head(status: status, headers: headers)
                            onHead(head!)
                            let rest = buffer[end.upperBound...]
                            if !rest.isEmpty { onData(Data(rest)) }
                            buffer = Data()
                        }
                    } else {
                        onData(data)
                    }
                }
                if let error {
                    finish(error)
                } else if isComplete {
                    finish(head == nil ? URLError(.badServerResponse) : nil)
                } else {
                    receive()
                }
            }
        }
        conn.stateUpdateHandler = { [weak self] state in
            switch state {
            case .ready:
                if let meta = conn.metadata(definition: NWProtocolTLS.definition) as? NWProtocolTLS.Metadata {
                    let m = meta.securityProtocolMetadata
                    let suite = String(format: "0x%04X", sec_protocol_metadata_get_negotiated_tls_ciphersuite(m).rawValue)
                    self?.negotiated.append(suite)
                }
                var req = "GET \(path) HTTP/1.1\r\nHost: \(mediaHost)\r\nConnection: close\r\n"
                if let range { req += "Range: \(range)\r\n" }
                req += "\r\n"
                conn.send(content: Data(req.utf8), completion: .contentProcessed { _ in })
                receive()
            case .failed(let error):
                finish(error)
            case .waiting(let error):
                finish(error)
            case .cancelled:
                finish(URLError(.cancelled))
            default:
                break
            }
        }
        conn.start(queue: queue)
        return request
    }
}

// MARK: - URLSession: URLProtocol for clementine-psk:// URLs

final class PSKURLProtocol: URLProtocol {
    static let scheme = "clementine-psk"
    private var request_: PSKHTTPClient.Request?

    override class func canInit(with request: URLRequest) -> Bool { request.url?.scheme == scheme }
    override class func canonicalRequest(for request: URLRequest) -> URLRequest { request }

    override func startLoading() {
        guard let url = request.url else { return }
        let path = url.path + (url.query.map { "?" + $0 } ?? "")
        request_ = PSKHTTPClient.shared.get(path, range: request.value(forHTTPHeaderField: "Range"),
            onHead: { [weak self] head in
                guard let self else { return }
                let response = HTTPURLResponse(url: url, statusCode: head.status, httpVersion: "HTTP/1.1",
                                               headerFields: head.headers)!
                self.client?.urlProtocol(self, didReceive: response, cacheStoragePolicy: .notAllowed)
            },
            onData: { [weak self] data in
                guard let self else { return }
                self.client?.urlProtocol(self, didLoad: data)
            },
            onDone: { [weak self] error in
                guard let self else { return }
                if let error { self.client?.urlProtocol(self, didFailWithError: error) }
                else { self.client?.urlProtocolDidFinishLoading(self) }
            })
    }

    override func stopLoading() { request_?.cancel() }
}

// MARK: - AVPlayer: resource loader for clementine-psk:// URLs

final class PSKResourceLoader: NSObject, AVAssetResourceLoaderDelegate {
    private var active: [ObjectIdentifier: PSKHTTPClient.Request] = [:]
    private let lock = NSLock()
    private(set) var ranges: [String] = []
    private(set) var contentTypes: [String] = []

    func resourceLoader(_ resourceLoader: AVAssetResourceLoader,
                        shouldWaitForLoadingOfRequestedResource loadingRequest: AVAssetResourceLoadingRequest) -> Bool {
        guard let url = loadingRequest.request.url else { return false }
        var range: String?
        if let dr = loadingRequest.dataRequest {
            let start = dr.requestedOffset
            if dr.requestsAllDataToEndOfResource {
                range = "bytes=\(start)-"
            } else {
                range = "bytes=\(start)-\(start + Int64(dr.requestedLength) - 1)"
            }
        }
        lock.lock(); ranges.append(range ?? "none"); lock.unlock()
        let id = ObjectIdentifier(loadingRequest)
        let req = PSKHTTPClient.shared.get(url.path, range: range,
            onHead: { [weak self] head in
                guard let info = loadingRequest.contentInformationRequest else { return }
                let mime = head.headers["content-type"] ?? "application/octet-stream"
                let uti = UTType(mimeType: mime)?.identifier ?? mime
                self?.lock.lock(); self?.contentTypes.append("\(mime)=>\(uti)"); self?.lock.unlock()
                info.contentType = uti
                info.isByteRangeAccessSupported = head.headers["accept-ranges"] == "bytes"
                if let cr = head.headers["content-range"], let total = cr.split(separator: "/").last.flatMap({ Int64($0) }) {
                    info.contentLength = total
                } else if let len = head.headers["content-length"].flatMap({ Int64($0) }) {
                    info.contentLength = len
                }
            },
            onData: { data in
                loadingRequest.dataRequest?.respond(with: data)
            },
            onDone: { [weak self] error in
                self?.lock.lock(); self?.active[id] = nil; self?.lock.unlock()
                if loadingRequest.isCancelled { return }
                if let error, (error as? URLError)?.code != .cancelled {
                    loadingRequest.finishLoading(with: error)
                } else {
                    loadingRequest.finishLoading()
                }
            })
        lock.lock(); active[id] = req; lock.unlock()
        return true
    }

    func resourceLoader(_ resourceLoader: AVAssetResourceLoader, didCancel loadingRequest: AVAssetResourceLoadingRequest) {
        lock.lock(); let req = active.removeValue(forKey: ObjectIdentifier(loadingRequest)); lock.unlock()
        req?.cancel()
    }
}

// MARK: - Tests

final class MediaProbeTests: XCTestCase {
    private func session() -> URLSession {
        let config = URLSessionConfiguration.ephemeral
        config.protocolClasses = [PSKURLProtocol.self] + (config.protocolClasses ?? [])
        return URLSession(configuration: config)
    }

    private func sha256(_ data: Data) -> String { SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined() }

    /// Whole download through URLSession, then a cancelled download resumed with Range.
    func testDownloads() async throws {
        for name in ["tone.ogg", "tone.mp3", "tone.m4a"] {
            let expected = try Data(contentsOf: URL(fileURLWithPath: mediaDir + "/" + name))
            let url = URL(string: "\(PSKURLProtocol.scheme)://\(mediaHost)/\(name)")!
            let s = session()
            let t0 = Date()
            let (data, response) = try await s.data(from: url)
            let seconds = Date().timeIntervalSince(t0)
            let whole = sha256(data) == sha256(expected)
            // Resume from the middle, as a sync after an interrupted download would.
            let half = expected.count / 2
            var req = URLRequest(url: url)
            req.setValue("bytes=\(half)-", forHTTPHeaderField: "Range")
            let (tail, tailResponse) = try await s.data(for: req)
            let resumed = (tailResponse as? HTTPURLResponse)?.statusCode == 206 && tail == expected[half...]
            log(["test": "download", "file": name, "bytes": data.count, "status": (response as? HTTPURLResponse)?.statusCode ?? 0,
                 "sha256_match": whole, "seconds": seconds, "mbit_per_s": Double(data.count) * 8 / seconds / 1e6,
                 "range_resume_ok": resumed, "ciphersuites": Array(PSKHTTPClient.shared.negotiated.suffix(2))])
            XCTAssertTrue(whole, name)
            XCTAssertTrue(resumed, name)
        }
    }

    /// AVPlayer streaming through the resource loader: starts, plays, seeks, plays on.
    func testAVPlayerStreaming() throws {
        for name in ["tone.ogg", "tone.mp3", "tone.m4a"] {
            let loader = PSKResourceLoader()
            let asset = AVURLAsset(url: URL(string: "\(PSKURLProtocol.scheme)://\(mediaHost)/\(name)")!)
            asset.resourceLoader.setDelegate(loader, queue: DispatchQueue(label: "loader"))
            let item = AVPlayerItem(asset: asset)
            let player = AVPlayer(playerItem: item)
            player.isMuted = true
            let t0 = Date()
            player.play()
            let started = wait(timeout: 20) { player.currentTime().seconds > 2 }
            let startSeconds = Date().timeIntervalSince(t0)
            var seekOk = false
            var seekSeconds = 0.0
            if started {
                let t1 = Date()
                let done = expectation(description: "seek")
                player.seek(to: CMTime(seconds: 200, preferredTimescale: 600)) { _ in done.fulfill() }
                wait(for: [done], timeout: 20)
                seekOk = wait(timeout: 20) { player.currentTime().seconds > 202 }
                seekSeconds = Date().timeIntervalSince(t1)
            }
            log(["test": "avplayer", "file": name, "started": started, "start_seconds": startSeconds,
                 "seek_and_play_ok": seekOk, "seek_seconds": seekSeconds,
                 "item_status": item.status.rawValue, "item_error": item.error.map { String(describing: $0) } ?? "",
                 "duration": item.duration.seconds.isFinite ? item.duration.seconds : -1,
                 "loader_requests": loader.ranges.count, "ranges": Array(loader.ranges.prefix(12)),
                 "content_types": loader.contentTypes])
            player.pause()
            XCTAssertTrue(started, name)
            XCTAssertTrue(seekOk, name)
        }
    }

    /// Spins the run loop until the condition holds or the time runs out.
    private func wait(timeout: TimeInterval, _ condition: @escaping () -> Bool) -> Bool {
        let deadline = Date().addingTimeInterval(timeout)
        while Date() < deadline {
            if condition() { return true }
            RunLoop.main.run(until: Date().addingTimeInterval(0.2))
        }
        return condition()
    }
}
