// Exercise the public AVFoundation export path in a fresh process. Do not
// enumerate codecs or create a Metal device on behalf of the application.
import AVFoundation
import CoreVideo
import Foundation
import VideoToolbox

private func report(_ row: [String: Any]) {
    if let bytes = try? JSONSerialization.data(withJSONObject: row, options: .sortedKeys) {
        FileHandle.standardOutput.write(bytes)
        print()
    }
}

#if compiler(>=6.2)
@available(macOS 26.0, *)
private enum Movie {
    static let width = 1280, height = 720, count = 90
    static let format = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
    static func stamp(_ frame: Int) -> CMTime { CMTime(value: Int64(frame), timescale: 30) }

    static func frame(_ index: Int) throws -> CVReadOnlyPixelBuffer {
        var raw: CVPixelBuffer?
        let attrs = [kCVPixelBufferIOSurfacePropertiesKey: [:] as NSDictionary] as CFDictionary
        let rc = CVPixelBufferCreate(nil, width, height, format, attrs, &raw)
        guard rc == 0, let image = raw, CVPixelBufferLockBaseAddress(image, []) == 0 else {
            throw NSError(domain: "CVPixelBufferCreate/Lock", code: Int(rc))
        }
        for plane in 0..<2 {
            let base = CVPixelBufferGetBaseAddressOfPlane(image, plane)!
            let pitch = CVPixelBufferGetBytesPerRowOfPlane(image, plane)
            for y in 0..<CVPixelBufferGetHeightOfPlane(image, plane) {
                let row = base.advanced(by: pitch * y)
                if plane == 1 {
                    memset(row, 128, width)
                } else {
                    for stripe in 0..<8 {
                        let level = 32 + 24 * ((index + stripe) % 8)
                        memset(row.advanced(by: stripe * width / 8), Int32(level), width / 8)
                    }
                }
            }
        }
        guard CVPixelBufferUnlockBaseAddress(image, []) == 0 else {
            throw NSError(domain: "CVPixelBufferUnlock", code: 1)
        }
        return CVReadOnlyPixelBuffer(unsafeBuffer: image)
    }

    static func matches(_ sample: CMSampleBuffer, index: Int) -> Bool {
        guard let image = sample.imageBuffer,
              CVPixelBufferGetWidth(image) == width, CVPixelBufferGetHeight(image) == height,
              CVPixelBufferGetPixelFormatType(image) == format,
              CVPixelBufferLockBaseAddress(image, .readOnly) == 0 else { return false }
        defer { CVPixelBufferUnlockBaseAddress(image, .readOnly) }
        guard let base = CVPixelBufferGetBaseAddressOfPlane(image, 0) else { return false }
        let y = base.advanced(by: height / 2 * CVPixelBufferGetBytesPerRowOfPlane(image, 0))
        for stripe in 0..<8 {
            let actual = y.load(fromByteOffset: (2 * stripe + 1) * width / 16, as: UInt8.self)
            if abs(Int(actual) - (32 + 24 * ((index + stripe) % 8))) > 10 { return false }
        }
        return true
    }

    static func writeWhenReady(_ input: AVAssetWriterInput, _ writer: AVAssetWriter,
                               _ sink: AVAssetWriterInput.PixelBufferReceiver) async throws {
        // KVO can deliver readiness on any thread. Buffer at most one signal
        // and keep frame creation and all appends on this single task.
        let (readiness, signals) = AsyncStream<Void>.makeStream(bufferingPolicy: .bufferingNewest(1))
        let observer = input.observe(\.isReadyForMoreMediaData, options: [.initial, .new]) { _, change in
            if change.newValue == true { signals.yield(()) }
        }
        let status = writer.observe(\.status, options: [.initial, .new]) { current, _ in
            if current.status == .failed || current.status == .cancelled { signals.finish() }
        }
        defer {
            observer.invalidate()
            status.invalidate()
            signals.finish()
        }
        var next = 0
        for await _ in readiness {
            while input.isReadyForMoreMediaData && next < count {
                let buffer = try frame(next)
                guard try sink.appendImmediately(buffer, with: stamp(next)) else { break }
                next += 1
            }
            if next == count { return }
        }
        throw writer.error ?? NSError(domain: "AVAssetWriter stopped", code: next)
    }

    static func export(_ codec: AVVideoCodecType, _ method: String, in directory: URL) async throws {
        let url = directory.appendingPathComponent(UUID().uuidString + ".mov")
        defer { try? FileManager.default.removeItem(at: url) }
        let writer = try AVAssetWriter(outputURL: url, fileType: .mov)
        let settings: [String: Any] = [
            AVVideoWidthKey: width, AVVideoHeightKey: height, AVVideoCodecKey: codec,
            AVVideoEncoderSpecificationKey: [kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder as String: true],
            AVVideoCompressionPropertiesKey: [AVVideoAverageBitRateKey: 4_000_000, AVVideoExpectedSourceFrameRateKey: 30]
        ]
        let input = AVAssetWriterInput(mediaType: .video, outputSettings: settings)
        guard writer.canAdd(input) else { throw NSError(domain: "AVAssetWriter.canAdd", code: 1) }
        let sink = writer.inputPixelBufferReceiver(for: input, pixelBufferAttributes: nil)
        try writer.start()
        writer.startSession(atSourceTime: .zero)
        FileHandle.standardError.write(Data("append\n".utf8))
        if method == "ready" {
            try await writeWhenReady(input, writer, sink)
        } else {
            // Keep the standard suspending API as an independent application path.
            for i in 0..<count { try await sink.append(try frame(i), with: stamp(i)) }
        }
        FileHandle.standardError.write(Data("finish\n".utf8))
        sink.finish()
        await writer.finishWriting()
        guard writer.status == .completed else {
            throw writer.error ?? NSError(domain: "AVAssetWriter.finish", code: 1)
        }

        FileHandle.standardError.write(Data("readback\n".utf8))
        let asset = AVURLAsset(url: url)
        guard let track = try await asset.loadTracks(withMediaType: .video).first,
              let desc = try await track.load(.formatDescriptions).first,
              CMFormatDescriptionGetMediaSubType(desc) == (codec == .hevc ? kCMVideoCodecType_HEVC : kCMVideoCodecType_H264)
        else { throw NSError(domain: "exported codec", code: 1) }
        let reader = try AVAssetReader(asset: asset)
        let output = AVAssetReaderTrackOutput(track: track,
            outputSettings: [kCVPixelBufferPixelFormatTypeKey as String: format])
        let source = reader.outputProvider(for: output)
        try reader.start()
        var n = 0
        while let sample = try await source.next() {
            guard sample.presentationTimeStamp == stamp(n),
                  sample.withUnsafeSampleBuffer({ matches($0, index: n) })
            else { throw NSError(domain: "AVAssetReader timestamp or luma", code: n) }
            n += 1
        }
        guard n == count, reader.status == .completed else {
            throw reader.error ?? NSError(domain: "AVAssetReader incomplete", code: n)
        }
        report(["status": "observed", "codec": codec.rawValue, "frames": n, "fps": 30, "method": method,
                "hardware_encoder_required": true, "matched_luma_samples": n * 8,
                "source": "AVAssetWriter/AVAssetReader", "resolution": [width, height]])
    }
}
#endif

@main struct ExportProbe {
    static func main() async {
        let args = CommandLine.arguments
        guard (2...4).contains(args.count), ["h264", "hevc"].contains(args[1]) else { exit(2) }
        let method = args.count > 2 ? args[2] : "async"
        guard ["async", "ready"].contains(method) else { exit(2) }
        let directory = args.count == 4 ? URL(fileURLWithPath: args[3], isDirectory: true)
                                        : FileManager.default.temporaryDirectory
        #if compiler(>=6.2)
        if #available(macOS 26.0, *) {
            do {
                try await Movie.export(args[1] == "h264" ? .h264 : .hevc, method, in: directory)
                return
            } catch {
                let e = error as NSError
                report(["status": "failed", "domain": e.domain, "code": e.code,
                        "reason": e.localizedDescription])
                exit(1)
            }
        }
        #endif
        report(["status": "unverified", "reason": "macOS 26 and Swift 6.2 required"])
        exit(2)
    }
}
