//
//  AFStreamCryptoHelpers.swift
//  Afar
//
//  Pure helpers for AFStreamCrypto.
//

import CryptoKit
import Foundation

let kStreamCryptoErrorDomain = "com.example.afar.stream.crypto"

enum AFStreamCryptoErrCode: Int {
  case invalidConfig = 1001, tlsPinMismatch = 1002, authRejected = 1003
  case protocolViolation = 1004, payloadTooLarge = 1005, sequenceExhausted = 1006
  case connectionClosed = 1007
}

struct AFDerivedKeys {
  var sidBe8: [UInt8] = []
  var keyVid: SymmetricKey?, keyI2M: SymmetricKey?, keyM2I: SymmetricKey?

  mutating func wipe() {
    for i in sidBe8.indices { sidBe8[i] = 0 }
    sidBe8.removeAll(keepingCapacity: false)
    keyVid = nil; keyI2M = nil; keyM2I = nil
  }
}

struct AFStreamCryptoDiag {
  var startMs: UInt64 = 0
  var rxVidPkts: UInt64 = 0
  var rxVidFrames: UInt64 = 0
  var rxVidLost: UInt64 = 0
  var rxInPkts: UInt64 = 0
  var aeadFail: UInt64 = 0
  var replayDrop: UInt64 = 0
  var txqDrop: UInt64 = 0
  var txqEvict: UInt64 = 0
  var idrReq: UInt64 = 0
  var lastAeadWarnMs: UInt64 = 0
  var lastTxqWarnMs: UInt64 = 0
}

extension AFStreamCrypto {
  static func sealVidCtl(
    type: UInt8, lossPm: UInt32, sidBe8: [UInt8], keyVid: SymmetricKey, seq: UInt64
  ) -> Data? {
    var ctl = af_dp_vid_ctl_t(type: type, loss_permille: lossPm)
    var plain = [UInt8](repeating: 0, count: Int(AF_DP_VID_CTL_LEN))
    guard af_dp_vid_ctl_encode(&plain, &ctl) == AF_DP_OK else { return nil }
    var outer = [UInt8](repeating: 0, count: Int(AF_DP_UDP_OUTER_LEN))
    guard af_dp_udp_outer_encode(&outer, sidBe8, seq) == AF_DP_OK else { return nil }
    var nonceBytes = [UInt8](repeating: 0, count: Int(AF_DP_AEAD_NONCE_LEN))
    af_dp_aead_nonce(&nonceBytes, AF_DP_DIR_VID_I2M, seq)
    let outerData = Data(outer)
    guard let nonce = try? ChaChaPoly.Nonce(data: nonceBytes),
      let sealed = try? ChaChaPoly.seal(Data(plain), using: keyVid, nonce: nonce, authenticating: outerData)
    else { return nil }
    var wire = Data(capacity: outerData.count + sealed.ciphertext.count + sealed.tag.count)
    wire.append(outerData); wire.append(sealed.ciphertext); wire.append(sealed.tag)
    return wire
  }

  static func openAeadDatagram(
    _ data: Data, expectedSid: [UInt8], key: SymmetricKey, dir: UInt32
  ) -> (pktSeq: UInt64, plain: Data)? {
    let outerLen = Int(AF_DP_UDP_OUTER_LEN), tagLen = Int(AF_DP_AEAD_TAG_LEN)
    var rxSid = [UInt8](repeating: 0, count: 8), pktSeq: UInt64 = 0
    let outerRc = withBytes(data) { af_dp_udp_outer_decode(&rxSid, &pktSeq, $0) } ?? AF_DP_ERR_ARG
    guard outerRc == AF_DP_OK, constantTimeEqual(rxSid, expectedSid) else { return nil }
    var nonceBytes = [UInt8](repeating: 0, count: Int(AF_DP_AEAD_NONCE_LEN))
    af_dp_aead_nonce(&nonceBytes, dir, pktSeq)
    let outerData = data.subdata(in: 0..<outerLen), cipherEnd = data.count - tagLen
    guard let nonce = try? ChaChaPoly.Nonce(data: nonceBytes),
      let box = try? ChaChaPoly.SealedBox(
        nonce: nonce, ciphertext: data.subdata(in: outerLen..<cipherEnd),
        tag: data.subdata(in: cipherEnd..<data.count)
      ),
      let plain = try? ChaChaPoly.open(box, using: key, authenticating: outerData)
    else { return nil }
    return (pktSeq, plain)
  }
  func makeError(_ code: AFStreamCryptoErrCode, _ message: String) -> NSError {
    NSError(domain: kStreamCryptoErrorDomain, code: code.rawValue,
            userInfo: [NSLocalizedDescriptionKey: message])
  }

  static func hkdfDerive(ikm: SymmetricKey, salt: Data, info: String) -> SymmetricKey {
    HKDF<SHA256>.deriveKey(inputKeyMaterial: ikm, salt: salt, info: Data(info.utf8), outputByteCount: 32)
  }

  static func withBytes<R>(_ data: Data, _ body: (UnsafePointer<UInt8>) -> R) -> R? {
    data.withUnsafeBytes { raw in
      guard let base = raw.baseAddress?.assumingMemoryBound(to: UInt8.self) else { return nil }
      return body(base)
    }
  }

  static let kTxqUnsent: UInt64 = UInt64.max

  static func pendingAbsCount(in txq: inout af_dp_txq_t) -> Int {
    guard txq.count > 0 else { return 0 }
    let cap = Int(AF_DP_TXQ_CAP)
    let absKind = UInt8(AF_EV_MOUSE_ABS.rawValue)
    return withUnsafePointer(to: &txq.items) { tuplePtr in
      tuplePtr.withMemoryRebound(to: af_dp_txq_item_t.self, capacity: cap) { ptr in
        var n = 0
        for i in 0..<cap where ptr[i].active && ptr[i].ev.kind == absKind { n += 1 }
        return n
      }
    }
  }

  static func coalesceTailUnsentAbs(in txq: inout af_dp_txq_t, nx: Float, ny: Float) -> Bool {
    guard txq.count > 0 else { return false }
    let cap = Int(AF_DP_TXQ_CAP)
    let absKind = UInt8(AF_EV_MOUSE_ABS.rawValue)
    return withUnsafeMutablePointer(to: &txq.items) { tuplePtr in
      tuplePtr.withMemoryRebound(to: af_dp_txq_item_t.self, capacity: cap) { ptr in
        var tailIdx = -1
        var tailSeq: UInt32 = 0
        for i in 0..<cap where ptr[i].active {
          let seq = ptr[i].ev.ev_seq
          if tailIdx < 0 || Int32(bitPattern: seq &- tailSeq) > 0 {
            tailIdx = i
            tailSeq = seq
          }
        }
        guard tailIdx >= 0,
          ptr[tailIdx].ev.kind == absKind,
          ptr[tailIdx].last_tx_ms == Self.kTxqUnsent
        else { return false }
        ptr[tailIdx].ev.u.abs.nx = nx
        ptr[tailIdx].ev.u.abs.ny = ny
        return true
      }
    }
  }

  @objc public static func coalesceTailUnsentAbsForTest(
    _ txqRaw: UnsafeMutableRawPointer, nx: Float, ny: Float
  ) -> Bool {
    let txqPtr = txqRaw.assumingMemoryBound(to: af_dp_txq_t.self)
    return coalesceTailUnsentAbs(in: &txqPtr.pointee, nx: nx, ny: ny)
  }

  static func isDroppableTxqEvent(_ ev: af_dp_ev_t) -> Bool {
    switch ev.kind {
    case UInt8(AF_EV_MOUSE_ABS.rawValue): return true
    case UInt8(AF_EV_TOUCH.rawValue): return ev.u.touch.phase == UInt8(AF_TOUCH_MOVE.rawValue)
    case UInt8(AF_EV_PENCIL.rawValue):
      return ev.u.pencil.phase == UInt8(AF_PENCIL_MOVE.rawValue) ||
        ev.u.pencil.phase == UInt8(AF_PENCIL_HOVER.rawValue)
    default: return false
    }
  }

  private static func prevEvSeq(_ seq: UInt32) -> UInt32 {
    seq <= 1 ? UInt32.max : (seq - 1)
  }

  @discardableResult
  static func evictOldestDroppable(in txq: inout af_dp_txq_t) -> Bool {
    guard txq.count > 0 else { return false }
    let cap = Int(AF_DP_TXQ_CAP)
    let evicted: Bool = withUnsafeMutablePointer(to: &txq.items) { tuplePtr in
      tuplePtr.withMemoryRebound(to: af_dp_txq_item_t.self, capacity: cap) { ptr in
        var hasSent = false, maxSentSeq: UInt32 = 0
        for i in 0..<cap where ptr[i].active && ptr[i].last_tx_ms != Self.kTxqUnsent {
          let seq = ptr[i].ev.ev_seq
          if !hasSent || Int32(bitPattern: seq &- maxSentSeq) > 0 { hasSent = true; maxSentSeq = seq }
        }
        var unsentIdx = -1, unsentSeq: UInt32 = 0
        for i in 0..<cap where ptr[i].active && isDroppableTxqEvent(ptr[i].ev) {
          let seq = ptr[i].ev.ev_seq
          if ptr[i].last_tx_ms == Self.kTxqUnsent &&
            (!hasSent || Int32(bitPattern: seq &- maxSentSeq) > 0) {
            if unsentIdx < 0 || Int32(bitPattern: seq &- unsentSeq) < 0 { unsentIdx = i; unsentSeq = seq }
          }
        }
        guard unsentIdx >= 0 else { return false }
        ptr[unsentIdx].active = false
        for i in 0..<cap where ptr[i].active && Int32(bitPattern: ptr[i].ev.ev_seq &- unsentSeq) > 0 {
          ptr[i].ev.ev_seq = prevEvSeq(ptr[i].ev.ev_seq)
        }
        return true
      }
    }
    guard evicted else { return false }
    if txq.count > 0 { txq.count -= 1 }
    txq.next_ev_seq = prevEvSeq(txq.next_ev_seq)
    return true
  }

  @objc public static func evictOldestDroppableForTest(_ txqRaw: UnsafeMutableRawPointer) -> Bool {
    let txqPtr = txqRaw.assumingMemoryBound(to: af_dp_txq_t.self)
    return evictOldestDroppable(in: &txqPtr.pointee)
  }

  @objc public func pushDiscreteEventForTest(_ evRaw: UnsafeRawPointer, droppable: Bool) -> UInt32 {
    let ev = evRaw.assumingMemoryBound(to: af_dp_ev_t.self).pointee
    return ioQueue.sync {
      pushDiscreteEventLocked(ev, droppable: droppable)
      return txq.count
    }
  }

  @objc public func copyTxqForTest(_ txqOut: UnsafeMutableRawPointer) {
    ioQueue.sync { txqOut.assumingMemoryBound(to: af_dp_txq_t.self).pointee = txq }
  }

  static func packetContainsAbs(_ pkt: inout af_dp_in_pkt_t) -> Bool {
    let evCnt = min(Int(pkt.hdr.ev_cnt), Int(AF_DP_IN_MAX_EVS))
    guard evCnt > 0 else { return false }
    return withUnsafePointer(to: &pkt.evs) { tuplePtr in
      tuplePtr.withMemoryRebound(to: af_dp_ev_t.self, capacity: Int(AF_DP_IN_MAX_EVS)) { ptr in
        for i in 0..<evCnt where ptr[i].kind == UInt8(AF_EV_MOUSE_ABS.rawValue) { return true }
        return false
      }
    }
  }

  static func buildExpectedPins(
    expectedMacFpHex: String, tlsCertSha256Hex: String
  ) -> [[UInt8]]? {
    let fpTrim = expectedMacFpHex.trimmingCharacters(in: .whitespacesAndNewlines)
    let certTrim = tlsCertSha256Hex.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !fpTrim.isEmpty, !certTrim.isEmpty,
      let fpPin = decodeSha256Hex(fpTrim), let certPin = decodeSha256Hex(certTrim),
      constantTimeEqual(fpPin, certPin)
    else { return nil }
    return [fpPin, certPin]
  }

  static func decodeSha256Hex(_ hex: String) -> [UInt8]? {
    let chars = Array(hex.replacingOccurrences(of: ":", with: "").utf8)
    guard chars.count == 64 else { return nil }
    var out = [UInt8](repeating: 0, count: 32)
    for i in 0..<32 {
      guard let hi = hexVal(chars[i * 2]), let lo = hexVal(chars[i * 2 + 1]) else { return nil }
      out[i] = (hi << 4) | lo
    }
    return out
  }

  static func hexVal(_ c: UInt8) -> UInt8? {
    switch c {
    case 48...57: return c - 48
    case 65...70: return c - 55
    case 97...102: return c - 87
    default: return nil
    }
  }

  static func constantTimeEqual(_ a: [UInt8], _ b: [UInt8]) -> Bool {
    guard a.count == b.count, !a.isEmpty else { return false }
    var diff: UInt8 = 0
    for i in 0..<a.count { diff |= a[i] ^ b[i] }
    return diff == 0
  }

  static func normalizeHost(_ host: String) -> String {
    var s = host.trimmingCharacters(in: .whitespacesAndNewlines)
    if s.hasPrefix("[") && s.hasSuffix("]") && s.count >= 2 { s.removeFirst(); s.removeLast() }
    return s
  }

  static func sanitize(_ v: Float, lo: Float, hi: Float) -> Float {
    v.isFinite ? min(max(v, lo), hi) : lo
  }

  static func sliceUtf8Chunks(_ text: String, maxBytes: Int) -> [Data] {
    guard maxBytes > 0 else { return [] }
    var chunks: [Data] = [], current = Data()
    current.reserveCapacity(min(maxBytes, text.utf8.count))
    for scalar in text.unicodeScalars where scalar.value != 0 {
      let bytes = Array(String(scalar).utf8)
      if bytes.count > maxBytes { continue }
      if current.count + bytes.count > maxBytes && !current.isEmpty {
        chunks.append(current); current = Data(); current.reserveCapacity(maxBytes)
      }
      current.append(contentsOf: bytes)
    }
    if !current.isEmpty { chunks.append(current) }
    return chunks
  }

  static func monotonicUs() -> UInt64 { DispatchTime.now().uptimeNanoseconds / 1000 }
  static func monotonicMs() -> UInt64 { DispatchTime.now().uptimeNanoseconds / 1_000_000 }

  static let kDiagWarnWindowMs: UInt64 = 3_000

  static func shouldAllowDiagWarn(lastMs: UInt64, nowMs: UInt64, windowMs: UInt64) -> Bool {
    if lastMs == 0 {
      return true
    }
    if nowMs < lastMs {
      return false
    }
    return (nowMs - lastMs) >= windowMs
  }

  static func diagElapsedMs(since startMs: UInt64, now nowMs: UInt64) -> UInt64 {
    if startMs == 0 || nowMs < startMs {
      return 0
    }
    return nowMs - startMs
  }

  static func formatDiagStopSummary(
    diag: AFStreamCryptoDiag,
    reason: String,
    authFailed: Bool,
    srttMs: Double,
    nowMs: UInt64
  ) -> String {
    let safeReason = reason.isEmpty ? "unknown" : reason
    let durMs = diagElapsedMs(since: diag.startMs, now: nowMs)
    let rtt = srttMs.isFinite ? Int(srttMs.rounded()) : 0
    return "[AFCrypto] stop reason=\(safeReason) auth_fail=\(authFailed ? 1 : 0) " +
      "dur_ms=\(durMs) rx_vid_pkts=\(diag.rxVidPkts) rx_frames=\(diag.rxVidFrames) " +
      "lost=\(diag.rxVidLost) rx_in=\(diag.rxInPkts) aead_fail=\(diag.aeadFail) " +
      "replay_drop=\(diag.replayDrop) txq_drop=\(diag.txqDrop) " +
      "txq_evict=\(diag.txqEvict) idr_req=\(diag.idrReq) srtt_ms=\(rtt)"
  }

  func logStartLocked() {
    let msg = "[AFCrypto] start vport=\(config.videoPort) iport=\(config.inputPort) " +
      "\(config.width)x\(config.height)@\(config.fps)fps 444=\(config.chroma444 ? 1 : 0)"
    NSLog("%@", msg as NSString)
  }

  func logFirstFrameLocked(seq: UInt32, bytes: Int) {
    let elapsed = Self.diagElapsedMs(since: diag.startMs, now: Self.monotonicMs())
    let msg = "[AFCrypto] first_frame seq=\(seq) bytes=\(bytes) elapsed_ms=\(elapsed)"
    NSLog("%@", msg as NSString)
  }

  func recordAeadFailLocked(channel: String) {
    diag.aeadFail &+= 1
    let nowMs = Self.monotonicMs()
    if Self.shouldAllowDiagWarn(lastMs: diag.lastAeadWarnMs, nowMs: nowMs, windowMs: Self.kDiagWarnWindowMs) {
      diag.lastAeadWarnMs = nowMs
      let msg = "[AFCrypto] warn aead_fail ch=\(channel) total=\(diag.aeadFail)"
      NSLog("%@", msg as NSString)
    }
  }

  func recordTxqDropLocked(kind: UInt8, droppable: Bool) {
    diag.txqDrop &+= 1
    let nowMs = Self.monotonicMs()
    if Self.shouldAllowDiagWarn(lastMs: diag.lastTxqWarnMs, nowMs: nowMs, windowMs: Self.kDiagWarnWindowMs) {
      diag.lastTxqWarnMs = nowMs
      let msg = "[AFCrypto] warn txq_drop kind=\(kind) drop=\(droppable ? 1 : 0) " +
        "txq=\(txq.count) total=\(diag.txqDrop) evict=\(diag.txqEvict)"
      NSLog("%@", msg as NSString)
    }
  }

  func logStopSummaryLocked(reason: String, authFailed: Bool) {
    let msg = Self.formatDiagStopSummary(
      diag: diag, reason: reason, authFailed: authFailed, srttMs: srttMs, nowMs: Self.monotonicMs()
    )
    NSLog("%@", msg as NSString)
  }

  @objc(shouldAllowDiagWarnForTestLastMs:nowMs:windowMs:)
  public static func shouldAllowDiagWarnForTest(
    lastMs: UInt64, nowMs: UInt64, windowMs: UInt64
  ) -> Bool {
    shouldAllowDiagWarn(lastMs: lastMs, nowMs: nowMs, windowMs: windowMs)
  }

  @objc(diagStopSummaryForTestReason:authFailed:)
  public func diagStopSummaryForTest(reason: String, authFailed: Bool) -> String {
    ioQueue.sync {
      Self.formatDiagStopSummary(
        diag: diag, reason: reason, authFailed: authFailed, srttMs: srttMs, nowMs: Self.monotonicMs()
      )
    }
  }

  @objc(diagSnapshotForTest)
  public func diagSnapshotForTest() -> NSDictionary {
    ioQueue.sync {
      [
        "rx_vid_pkts": NSNumber(value: diag.rxVidPkts),
        "rx_frames": NSNumber(value: diag.rxVidFrames),
        "lost": NSNumber(value: diag.rxVidLost),
        "rx_in": NSNumber(value: diag.rxInPkts),
        "aead_fail": NSNumber(value: diag.aeadFail),
        "replay_drop": NSNumber(value: diag.replayDrop),
        "txq_drop": NSNumber(value: diag.txqDrop),
        "txq_evict": NSNumber(value: diag.txqEvict),
        "idr_req": NSNumber(value: diag.idrReq),
      ]
    }
  }

  // MARK: - AFStreamInputSink Discrete & Chord Helpers

  @objc public func sendKeyHidUsage(_ hidUsage: UInt16, down: Bool) {
    ioQueue.async { [weak self] in
      var ev = af_dp_ev_t(); ev.kind = UInt8(AF_EV_KEY.rawValue)
      ev.u.key.hid_usage = hidUsage; ev.u.key.down = down ? 1 : 0
      self?.pushDiscreteEventLocked(ev, droppable: false)
    }
  }

  private func sendAtomicChord(modUsage: UInt16, keyUsage: UInt16, count: Int) {
    ioQueue.async { [weak self] in
      guard let self = self, !self.stopped else { return }
      let need = (modUsage != 0 ? 2 : 0) + 2 * count
      guard Int(AF_DP_TXQ_CAP) - Int(self.txq.count) >= need else {
        self.recordTxqDropLocked(kind: UInt8(AF_EV_KEY.rawValue), droppable: false)
        self.flushDueTxqLocked()
        return
      }
      self.releaseAllRetryLeft = 0
      let pushKey: (UInt16, UInt8) -> Void = { usage, down in
        var ev = af_dp_ev_t(); ev.kind = UInt8(AF_EV_KEY.rawValue)
        ev.u.key.hid_usage = usage; ev.u.key.down = down
        var seq: UInt32 = 0; _ = af_dp_txq_push(&self.txq, &ev, &seq)
      }
      if modUsage != 0 { pushKey(modUsage, 1) }
      for _ in 0..<count { pushKey(keyUsage, 1); pushKey(keyUsage, 0) }
      if modUsage != 0 { pushKey(modUsage, 0) }
      self.flushDueTxqLocked()
    }
  }

  @objc public func sendZoomSteps(_ steps: Int32) {
    guard steps != 0 else { return }
    let modUsage: UInt16 = self.config.isMacHost ? UInt16(AF_HID_KEY_LGUI) : UInt16(AF_HID_KEY_LCTRL)
    sendAtomicChord(modUsage: modUsage, keyUsage: steps > 0 ? 0x2E : 0x2D, count: min(abs(Int(steps)), 4))
  }

  @objc public func sendCopyChord() {
    let modUsage: UInt16 = self.config.isMacHost ? UInt16(AF_HID_KEY_LGUI) : UInt16(AF_HID_KEY_LCTRL)
    sendAtomicChord(modUsage: modUsage, keyUsage: 0x06, count: 1)
  }

  @objc(sendKeyChordWithModifier:key:)
  public func sendKeyChord(withModifier modifierUsage: UInt16, key keyUsage: UInt16) {
    if keyUsage != 0 { sendAtomicChord(modUsage: modifierUsage, keyUsage: keyUsage, count: 1) }
  }

  @objc public func sendPencilPhase(
    _ phase: UInt8, nx: Float, ny: Float, pressure: Float, tiltX: Float, tiltY: Float
  ) {
    ioQueue.async { [weak self] in
      let clamped = min(phase, UInt8(AF_PENCIL_CANCEL.rawValue))
      var ev = af_dp_ev_t(); ev.kind = UInt8(AF_EV_PENCIL.rawValue); ev.u.pencil.phase = clamped
      ev.u.pencil.nx = Self.sanitize(nx, lo: 0.0, hi: 1.0)
      ev.u.pencil.ny = Self.sanitize(ny, lo: 0.0, hi: 1.0)
      ev.u.pencil.pressure = Self.sanitize(pressure, lo: 0.0, hi: 1.0)
      ev.u.pencil.tilt_x = Self.sanitize(tiltX, lo: -1.0, hi: 1.0)
      ev.u.pencil.tilt_y = Self.sanitize(tiltY, lo: -1.0, hi: 1.0)
      let isCont = clamped == UInt8(AF_PENCIL_HOVER.rawValue) || clamped == UInt8(AF_PENCIL_MOVE.rawValue)
      self?.pushDiscreteEventLocked(ev, droppable: isCont)
    }
  }

  @objc public func sendTouchContact(_ contactId: UInt8, phase: UInt8, nx: Float, ny: Float) {
    guard contactId < UInt8(AF_DP_TOUCH_MAX_CONTACTS) else { return }
    ioQueue.async { [weak self] in
      let clamped = min(phase, UInt8(AF_TOUCH_CANCEL.rawValue))
      var ev = af_dp_ev_t(); ev.kind = UInt8(AF_EV_TOUCH.rawValue)
      ev.u.touch.contact_id = contactId; ev.u.touch.phase = clamped
      ev.u.touch.nx = Self.sanitize(nx, lo: 0.0, hi: 1.0)
      ev.u.touch.ny = Self.sanitize(ny, lo: 0.0, hi: 1.0)
      self?.pushDiscreteEventLocked(ev, droppable: clamped == UInt8(AF_TOUCH_MOVE.rawValue))
    }
  }

  @objc public func sendTextCommit(_ utf8Text: String) {
    let chunks = Self.sliceUtf8Chunks(utf8Text, maxBytes: Int(AF_DP_TEXT_MAX_BYTES))
    guard !chunks.isEmpty else { return }
    ioQueue.async { [weak self] in
      guard let self = self, !self.stopped else { return }
      self.releaseAllRetryLeft = 0
      for chunk in chunks {
        var ev = af_dp_ev_t(); ev.kind = UInt8(AF_EV_TEXT_COMMIT.rawValue)
        ev.u.text.utf8_len = UInt16(chunk.count)
        withUnsafeMutableBytes(of: &ev.u.text.utf8) { dst in
          _ = chunk.copyBytes(to: dst, count: min(chunk.count, dst.count))
        }
        var seq: UInt32 = 0
        if af_dp_txq_push(&self.txq, &ev, &seq) == AF_DP_ERR_FULL {
          self.flushDueTxqLocked()
          if af_dp_txq_push(&self.txq, &ev, &seq) != AF_DP_OK {
            self.recordTxqDropLocked(kind: UInt8(AF_EV_TEXT_COMMIT.rawValue), droppable: false)
          }
        }
      }
      self.flushDueTxqLocked()
    }
  }

  @objc public func sendReleaseAll() {
    ioQueue.async { [weak self] in
      guard let self = self, !self.stopped else { return }
      self.releaseAllRetryLeft = Self.kReleaseAllRetries
      let relFlag = UInt8(AF_IN_FLAG_RELEASE_ALL)
      if self.txq.count == 0 || self.flushDueTxqLocked(extraFlags: relFlag, rtxMs: 0) == 0 {
        self.sendUdpPacketLocked(extraFlags: relFlag, packTxq: false)
      }
    }
  }

  @objc public func requestIdr() {
    ioQueue.async { [weak self] in
      guard let self = self, !self.stopped else { return }
      self.diag.idrReq &+= 1
      self.sendUdpPacketLocked(extraFlags: UInt8(AF_IN_FLAG_REQ_IDR), packTxq: true)
    }
  }
}
