//
//  AFStreamAudioCrypto.swift
//  Afar
//
//  iPad independent UDP audio crypto & AUDIO_CTL control state machine:
//  - Owns an isolated copy of AFStreamSessionConfig and clears its secrets right after HKDF
//  - Derives keyAudM2I (dir=5) & keyAudI2M (dir=6) via AFStreamCrypto.hkdfDerive
//  - Dedicated serial audIoQueue + NWConnection UDP (.interactiveVoice WMM VO)
//  - 64-bit replay protection + HELLO/SET_STATE/KEEPALIVE/BYE/ACK 250ms idempotent retries
//

import CryptoKit
import Foundation
import Network

@objcMembers
public final class AFStreamAudioCrypto: NSObject {
  private static let kSeqMaxSafe: UInt64 = UInt64.max - 1024
  private static let kCtlMinWireLen =
    Int(AF_DP_UDP_OUTER_LEN) + Int(AF_DP_AEAD_TAG_LEN) + Int(AF_DP_AUD_CTL_LEN)
  private static let kCtlTickMs = 250
  private static let kMaxPendingRetries = 16
  private static let kKeepaliveActiveTicks = 2   // 500ms while down audio is active
  private static let kKeepaliveIdleTicks = 4     // 1000ms while idle
  private static let kFinalFlushTimeoutMs = 40
  private static let kUdpRearmDelayMs = 20

  private let config: AFStreamSessionConfig
  private let audioSync: AFStreamAudioSync
  private weak var delegate: AFStreamAudioCryptoDelegate?
  private let audIoQueue = DispatchQueue(label: "com.afar.stream.audio.crypto", qos: .userInteractive)

  private var started = false
  private var stopped = false
  private var connReady = false
  private var receiving = false

  private var sidBe8: [UInt8] = []
  private var keyAudM2I: SymmetricKey?
  private var keyAudI2M: SymmetricKey?
  private var txSeq: UInt64 = 1
  private var rxReplay = af_dp_replay_t()

  private var userWantsDown = false
  private var userWantsUp = false
  private var bgPaused = false
  private var peerDownActive = false
  private var peerUpActive = false
  private var helloAcked = false
  private var loggedFirstDownAudio = false
  private var lastStatusCode: UInt8 = UInt8(AF_AUD_STATUS_OK)
  private var txUpAudSeq: UInt32 = 1

  private var nextCtlSeq: UInt32 = 1
  private var pendingCtlOp: UInt8 = 0
  private var pendingCtlSeq: UInt32 = 0
  private var pendingTargetDown = false
  private var pendingTargetUp = false
  private var pendingRetriesLeft = 0
  private var lastAckedCtlSeq: UInt32 = 0
  private var keepaliveTicks = 0

  private var udpConn: NWConnection?
  private var ctlTimer: DispatchSourceTimer?
  private var testTxHook: ((Data) -> Void)?

  @objc public var onUplinkStateChanged: ((Bool, UInt8) -> Void)?

  private var effectiveDesiredDown: Bool { userWantsDown && !bgPaused }
  private var effectiveDesiredUp: Bool { userWantsUp && !bgPaused }
  private var effectiveDesiredFlags: UInt8 {
    (effectiveDesiredDown ? UInt8(AF_AUD_STATE_DOWN_ON) : 0) |
      (effectiveDesiredUp ? UInt8(AF_AUD_STATE_UP_ON) : 0)
  }
  private var peerActiveFlags: UInt8 {
    (peerDownActive ? UInt8(AF_AUD_STATE_DOWN_ON) : 0) |
      (peerUpActive ? UInt8(AF_AUD_STATE_UP_ON) : 0)
  }
  private var pendingTargetFlags: UInt8 {
    (pendingTargetDown ? UInt8(AF_AUD_STATE_DOWN_ON) : 0) |
      (pendingTargetUp ? UInt8(AF_AUD_STATE_UP_ON) : 0)
  }

  @objc public init(
    config: AFStreamSessionConfig,
    audioSync: AFStreamAudioSync,
    delegate: AFStreamAudioCryptoDelegate?
  ) {
    self.config = (config.copy() as? AFStreamSessionConfig) ?? config
    self.audioSync = audioSync
    self.delegate = delegate
    super.init()
    af_dp_replay_init(&rxReplay)
  }

  deinit {
    ctlTimer?.cancel()
    ctlTimer = nil
    udpConn?.cancel()
    udpConn = nil
    wipeKeysLocked()
  }

  // MARK: - Lifecycle & Desired State

  @objc public func start() {
    audIoQueue.async { [weak self] in self?.startLocked() }
  }

  @objc public func stop() {
    audIoQueue.async { [weak self] in self?.stopLocked(sendBye: true) }
  }

  @objc public func setDesiredDownEnabled(_ enabled: Bool) {
    audIoQueue.async { [weak self] in
      guard let self = self, !self.stopped else { return }
      self.userWantsDown = enabled
      self.reconcileDesiredStateLocked()
    }
  }

  @objc public func setDesiredUpEnabled(_ enabled: Bool) {
    audIoQueue.async { [weak self] in
      guard let self = self, !self.stopped else { return }
      self.userWantsUp = enabled
      if !enabled { self.txUpAudSeq = 1 }
      self.reconcileDesiredStateLocked()
    }
  }

  @objc public var isUpActive: Bool {
    return audIoQueue.sync { self.peerUpActive }
  }

  @objc public func sendUplinkOpusPacket(
    _ opusData: Data, sampleCount: UInt16, channels: UInt8, captureUs: UInt64, flags: UInt8
  ) {
    audIoQueue.async { [weak self] in
      guard let self = self else { return }
      self.sendUplinkOpusLocked(
        opusData, sampleCount: sampleCount, channels: channels, captureUs: captureUs, flags: flags
      )
    }
  }

  @objc public func setAppBackgroundPaused(_ paused: Bool) {
    audIoQueue.async { [weak self] in
      guard let self = self, !self.stopped, self.bgPaused != paused else { return }
      self.bgPaused = paused
      self.reconcileDesiredStateLocked()
    }
  }

  private func startLocked() {
    guard !started, !stopped else { return }
    started = true
    guard config.audioPort != 0, prepareKeysLocked() else {
      stopLocked(sendBye: false)
      return
    }
    let cleanHost = AFStreamCrypto.normalizeHost(config.host)
    guard !cleanHost.isEmpty, let port = NWEndpoint.Port(rawValue: config.audioPort) else {
      stopLocked(sendBye: false)
      return
    }
    let params = NWParameters.udp
    params.serviceClass = .interactiveVoice
    let conn = NWConnection(host: NWEndpoint.Host(cleanHost), port: port, using: params)
    udpConn = conn
    conn.stateUpdateHandler = { [weak self] state in
      guard let self = self, !self.stopped else { return }
      switch state {
      case .ready:
        self.connReady = true
        if !self.receiving { self.receiveMessageLocked() }
        self.beginHelloLocked()
      case .failed(let err):
        self.connReady = false
        NSLog("[AFStreamAudioCrypto] UDP conn failed: %@", err.localizedDescription)
      default:
        break
      }
    }
    conn.start(queue: audIoQueue)
    startCtlTimerLocked()
  }

  private func stopLocked(sendBye: Bool) {
    let wasStopped = stopped
    let finalConn = (sendBye && !wasStopped && connReady) ? udpConn : nil
    let byeWire = finalConn != nil ? sealControlLocked(
      op: UInt8(AF_AUD_CTL_BYE), stateFlags: 0, statusCode: UInt8(AF_AUD_STATUS_OK),
      ctlSeq: 0, lossPermille: 0
    ) : nil

    stopped = true
    connReady = false
    receiving = false
    peerDownActive = false
    peerUpActive = false
    userWantsUp = false
    helloAcked = false
    loggedFirstDownAudio = false
    pendingCtlOp = 0
    pendingCtlSeq = 0
    pendingRetriesLeft = 0
    keepaliveTicks = 0
    ctlTimer?.cancel()
    ctlTimer = nil

    udpConn?.stateUpdateHandler = nil
    if let conn = finalConn, let wire = byeWire {
      udpConn = nil
      flushFinalByeAndCancel(conn: conn, wire: wire)
    } else {
      udpConn?.cancel()
      udpConn = nil
    }
    af_dp_replay_init(&rxReplay)
    wipeKeysLocked()
    config.clearSecrets()
  }

  private func flushFinalByeAndCancel(conn: NWConnection, wire: Data) {
    var cancelled = false
    let fallback = DispatchWorkItem {
      guard !cancelled else { return }
      cancelled = true
      conn.cancel()
    }
    audIoQueue.asyncAfter(deadline: .now() + .milliseconds(Self.kFinalFlushTimeoutMs), execute: fallback)
    conn.send(content: wire, completion: .contentProcessed { _ in
      fallback.cancel()
      guard !cancelled else { return }
      cancelled = true
      conn.cancel()
    })
  }

  // MARK: - Key Derivation & Zeroing

  private func prepareKeysLocked() -> Bool {
    var sidBytes = [UInt8](repeating: 0, count: 8)
    guard config.sessionIdHex.withCString({ af_dp_sid_from_hex($0, &sidBytes) }) == AF_DP_OK else {
      config.clearSecrets()
      return false
    }
    let b64 = config.masterKeyB64.trimmingCharacters(in: .whitespacesAndNewlines)
    guard var masterData = Data(base64Encoded: b64), masterData.count == 32 else {
      config.clearSecrets()
      return false
    }
    defer { masterData.resetBytes(in: 0..<masterData.count) }

    let ikm = SymmetricKey(data: masterData)
    let salt = Data(sidBytes)
    keyAudM2I = AFStreamCrypto.hkdfDerive(ikm: ikm, salt: salt, info: AF_DP_HKDF_INFO_AUD_M2I)
    keyAudI2M = AFStreamCrypto.hkdfDerive(ikm: ikm, salt: salt, info: AF_DP_HKDF_INFO_AUD_I2M)
    sidBe8 = sidBytes
    config.clearSecrets()
    return true
  }

  private func wipeKeysLocked() {
    for i in sidBe8.indices { sidBe8[i] = 0 }
    sidBe8.removeAll(keepingCapacity: false)
    keyAudM2I = nil
    keyAudI2M = nil
  }

  // MARK: - Control State Machine & Timers

  private func allocCtlSeqLocked() -> UInt32 {
    let seq = nextCtlSeq
    nextCtlSeq = nextCtlSeq &+ 1
    if nextCtlSeq == 0 { nextCtlSeq = 1 }
    return seq
  }

  private func beginHelloLocked() {
    pendingCtlOp = UInt8(AF_AUD_CTL_HELLO)
    pendingCtlSeq = allocCtlSeqLocked()
    pendingTargetDown = effectiveDesiredDown
    pendingTargetUp = effectiveDesiredUp
    pendingRetriesLeft = Self.kMaxPendingRetries
    keepaliveTicks = 0
    sendPendingControlLocked()
  }

  private func reconcileDesiredStateLocked() {
    guard started, !stopped, connReady else { return }
    let wantDown = effectiveDesiredDown
    let wantUp = effectiveDesiredUp
    if !helloAcked {
      if pendingCtlOp == UInt8(AF_AUD_CTL_HELLO) &&
        pendingTargetDown == wantDown && pendingTargetUp == wantUp && pendingRetriesLeft > 0 {
        return
      }
      beginHelloLocked()
      return
    }
    if pendingCtlOp == UInt8(AF_AUD_CTL_SET_STATE) &&
      pendingTargetDown == wantDown && pendingTargetUp == wantUp && pendingRetriesLeft > 0 {
      return
    }
    if wantDown != peerDownActive || wantUp != peerUpActive ||
      (pendingCtlOp == UInt8(AF_AUD_CTL_SET_STATE) &&
        (pendingTargetDown != wantDown || pendingTargetUp != wantUp)) {
      pendingCtlOp = UInt8(AF_AUD_CTL_SET_STATE)
      pendingCtlSeq = allocCtlSeqLocked()
      pendingTargetDown = wantDown
      pendingTargetUp = wantUp
      pendingRetriesLeft = Self.kMaxPendingRetries
      sendPendingControlLocked()
    }
  }

  private func startCtlTimerLocked() {
    let timer = DispatchSource.makeTimerSource(queue: audIoQueue)
    timer.schedule(
      deadline: .now() + .milliseconds(Self.kCtlTickMs),
      repeating: .milliseconds(Self.kCtlTickMs),
      leeway: .milliseconds(25)
    )
    timer.setEventHandler { [weak self] in self?.onCtlTickLocked() }
    timer.resume()
    ctlTimer = timer
  }

  private func onCtlTickLocked() {
    guard !stopped, connReady else { return }
    if pendingCtlOp != 0 && pendingRetriesLeft > 0 {
      pendingRetriesLeft -= 1
      sendPendingControlLocked()
      if !helloAcked { return }
    } else if !helloAcked {
      keepaliveTicks += 1
      if keepaliveTicks >= Self.kKeepaliveIdleTicks {
        keepaliveTicks = 0
        if pendingCtlOp == UInt8(AF_AUD_CTL_HELLO) {
          sendPendingControlLocked()
        } else {
          beginHelloLocked()
        }
      }
      return
    }
    keepaliveTicks += 1
    let anyActive = peerDownActive || peerUpActive
    let threshold = anyActive ? Self.kKeepaliveActiveTicks : Self.kKeepaliveIdleTicks
    if keepaliveTicks >= threshold {
      keepaliveTicks = 0
      let flags = peerActiveFlags
      let lossPm: UInt32
      if peerDownActive, let rawSync = audioSync.rawSync {
        lossPm = af_aud_sync_take_loss_permille(rawSync)
      } else {
        lossPm = 0
      }
      if let wire = sealControlLocked(
        op: UInt8(AF_AUD_CTL_KEEPALIVE), stateFlags: flags,
        statusCode: UInt8(AF_AUD_STATUS_OK), ctlSeq: 0, lossPermille: lossPm
      ) {
        transmitWireLocked(wire)
      }
    }
  }

  private func sendPendingControlLocked() {
    guard pendingCtlOp != 0 else { return }
    if let wire = sealControlLocked(
      op: pendingCtlOp, stateFlags: pendingTargetFlags, statusCode: UInt8(AF_AUD_STATUS_OK),
      ctlSeq: pendingCtlSeq, lossPermille: 0
    ) {
      transmitWireLocked(wire)
    }
  }

  private func sendUplinkOpusLocked(
    _ opusData: Data, sampleCount: UInt16, channels: UInt8, captureUs: UInt64, flags: UInt8
  ) {
    guard !stopped, connReady, effectiveDesiredUp,
      let txKey = keyAudI2M, sidBe8.count == 8, txSeq < Self.kSeqMaxSafe
    else { return }
    let audSeq = txUpAudSeq
    txUpAudSeq = txUpAudSeq &+ 1
    if txUpAudSeq == 0 { txUpAudSeq = 1 }
    var hdr = af_dp_aud_data_hdr_t(
      flags: flags, channels: channels, sample_count: sampleCount, seq: audSeq, capture_us: captureUs
    )
    var plain = [UInt8](repeating: 0, count: Int(AF_DP_AUD_DATA_HDR_LEN) + opusData.count)
    var outLen = plain.count
    let rc: Int32 = opusData.withUnsafeBytes { rawBuf in
      let ptr = rawBuf.baseAddress?.assumingMemoryBound(to: UInt8.self)
      return af_dp_aud_data_encode(&hdr, ptr, opusData.count, &plain, &outLen)
    }
    guard rc == AF_DP_OK, outLen <= plain.count else { return }
    let pktSeq = txSeq
    txSeq += 1
    if let wire = Self.sealAeadDatagram(
      plain: Data(plain.prefix(outLen)), sidBe8: sidBe8, key: txKey,
      dir: AF_DP_DIR_AUD_I2M, pktSeq: pktSeq
    ) {
      transmitWireLocked(wire)
    }
  }

  private func transmitWireLocked(_ wire: Data) {
    if let hook = testTxHook {
      hook(wire)
      return
    }
    guard !stopped, connReady, let conn = udpConn else { return }
    conn.send(content: wire, completion: .idempotent)
  }

  // MARK: - UDP Receive & AEAD Framing

  private func receiveMessageLocked() {
    guard !stopped, !receiving, let conn = udpConn else { return }
    receiving = true
    conn.receiveMessage { [weak self] data, _, _, error in
      guard let self = self else { return }
      self.receiving = false
      guard !self.stopped else { return }
      if let data = data, !data.isEmpty {
        _ = self.handleDatagramLocked(data)
      }
      if error == nil {
        self.receiveMessageLocked()
      } else {
        self.audIoQueue.asyncAfter(deadline: .now() + .milliseconds(Self.kUdpRearmDelayMs)) {
          [weak self] in
          guard let self = self, !self.stopped, self.connReady else { return }
          self.receiveMessageLocked()
        }
      }
    }
  }

  @discardableResult
  private func handleDatagramLocked(_ data: Data) -> Bool {
    guard data.count >= Self.kCtlMinWireLen, data.count <= Int(AF_DP_UDP_MTU_MAX),
      let rxKey = keyAudM2I, sidBe8.count == 8,
      let opened = AFStreamCrypto.openAeadDatagram(
        data, expectedSid: sidBe8, key: rxKey, dir: AF_DP_DIR_AUD_M2I
      )
    else { return false }

    var isNewest: Int32 = 0
    guard af_dp_replay_check(&rxReplay, opened.pktSeq, &isNewest) == AF_DP_OK else { return false }

    let pktType = AFStreamCrypto.withBytes(opened.plain) {
      af_dp_aud_peek_type($0, opened.plain.count)
    } ?? 0

    if pktType == UInt8(AF_AUD_PKT_DATA) {
      return handleAudioDataPlainLocked(opened.plain)
    }
    if pktType == UInt8(AF_AUD_PKT_CTL) {
      return handleAudioCtlPlainLocked(opened.plain)
    }
    return false
  }

  private func handleAudioDataPlainLocked(_ plain: Data) -> Bool {
    var hdr = af_dp_aud_data_hdr_t()
    var opusPtr: UnsafePointer<UInt8>?
    var opusLen = 0
    let rc = AFStreamCrypto.withBytes(plain) { ptr -> Int32 in
      let decRc = af_dp_aud_data_decode(&hdr, ptr, plain.count, &opusPtr, &opusLen)
      if decRc == AF_DP_OK, let rawSync = self.audioSync.rawSync {
        if !self.loggedFirstDownAudio {
          self.loggedFirstDownAudio = true
          NSLog("[AFStreamAudioCrypto] first downlink audio pkt seq=%u bytes=%ld ch=%u",
                hdr.seq, Int(opusLen), hdr.channels)
        }
        _ = af_aud_sync_push_packet(rawSync, &hdr, opusPtr, opusLen)
      }
      return decRc
    } ?? AF_DP_ERR_ARG
    return rc == AF_DP_OK
  }

  private func handleAudioCtlPlainLocked(_ plain: Data) -> Bool {
    var ctl = af_dp_aud_ctl_t()
    let rc = AFStreamCrypto.withBytes(plain) {
      af_dp_aud_ctl_decode(&ctl, $0, plain.count)
    } ?? AF_DP_ERR_ARG
    guard rc == AF_DP_OK else { return false }

    if ctl.op == UInt8(AF_AUD_CTL_BYE) {
      let wasUp = peerUpActive
      peerDownActive = false
      peerUpActive = false
      pendingCtlOp = 0
      pendingCtlSeq = 0
      pendingRetriesLeft = 0
      notifyActiveOnMain(false, statusCode: ctl.status_code)
      if wasUp { notifyUplinkOnMain(false, statusCode: ctl.status_code) }
      return true
    }
    if ctl.op != UInt8(AF_AUD_CTL_ACK) {
      return true
    }

    if ctl.ctl_seq != 0 {
      if ctl.ctl_seq == lastAckedCtlSeq && ctl.ctl_seq != pendingCtlSeq {
        return true // Duplicate ACK ignored
      }
      if pendingCtlOp != 0 && ctl.ctl_seq == pendingCtlSeq {
        pendingCtlOp = 0
        pendingCtlSeq = 0
        pendingRetriesLeft = 0
        lastAckedCtlSeq = ctl.ctl_seq
        helloAcked = true
      } else if pendingCtlOp != 0 {
        return true // Stale ACK for superseded transaction
      } else {
        lastAckedCtlSeq = ctl.ctl_seq
        helloAcked = true
      }
    }

    let newActive = (ctl.state_flags & UInt8(AF_AUD_STATE_DOWN_ON)) != 0
    let newUpActive = (ctl.state_flags & UInt8(AF_AUD_STATE_UP_ON)) != 0
    let prevDownActive = peerDownActive
    let prevUpActive = peerUpActive
    let prevStatus = lastStatusCode
    lastStatusCode = ctl.status_code
    peerDownActive = newActive
    peerUpActive = newUpActive
    if newActive != prevDownActive || newUpActive != prevUpActive || ctl.status_code != prevStatus {
      NSLog("[AFStreamAudioCrypto] ACK state down=%d up=%d status=%u (wantDown=%d wantUp=%d)",
            Int32(newActive ? 1 : 0), Int32(newUpActive ? 1 : 0), ctl.status_code,
            Int32(effectiveDesiredDown ? 1 : 0), Int32(effectiveDesiredUp ? 1 : 0))
    }
    notifyActiveOnMain(newActive, statusCode: ctl.status_code)
    if newUpActive != prevUpActive ||
      (effectiveDesiredUp && !newUpActive && ctl.status_code == UInt8(AF_AUD_STATUS_UNSUPPORTED)) {
      notifyUplinkOnMain(newUpActive, statusCode: ctl.status_code)
    }

    if ctl.status_code == UInt8(AF_AUD_STATUS_NO_OUTPUT_DEVICE) &&
      prevStatus != UInt8(AF_AUD_STATUS_NO_OUTPUT_DEVICE) {
      let del = delegate
      DispatchQueue.main.async { del?.streamAudioCryptoDidEncounterNoOutputDevice() }
    } else if prevStatus == UInt8(AF_AUD_STATUS_NO_OUTPUT_DEVICE) &&
      ctl.status_code == UInt8(AF_AUD_STATUS_OK) {
      let del = delegate
      DispatchQueue.main.async { del?.streamAudioCryptoDidRecoverOutputDevice() }
    }

    if pendingCtlOp == 0 && helloAcked &&
      ctl.status_code == UInt8(AF_AUD_STATUS_OK) &&
      (effectiveDesiredDown != peerDownActive || effectiveDesiredUp != peerUpActive) {
      reconcileDesiredStateLocked()
    }
    return true
  }

  private func notifyActiveOnMain(_ active: Bool, statusCode: UInt8) {
    let del = delegate
    DispatchQueue.main.async {
      del?.streamAudioCryptoDidUpdateActive(active, statusCode: statusCode)
    }
  }

  private func notifyUplinkOnMain(_ upActive: Bool, statusCode: UInt8) {
    let cb = onUplinkStateChanged
    guard let cb = cb else { return }
    DispatchQueue.main.async { cb(upActive, statusCode) }
  }

  private func sealControlLocked(
    op: UInt8, stateFlags: UInt8, statusCode: UInt8, ctlSeq: UInt32, lossPermille: UInt32
  ) -> Data? {
    guard let txKey = keyAudI2M, sidBe8.count == 8, txSeq < Self.kSeqMaxSafe else { return nil }
    var ctl = af_dp_aud_ctl_t(
      op: op, state_flags: stateFlags, status_code: statusCode,
      ctl_seq: ctlSeq, loss_permille: lossPermille
    )
    var plain = [UInt8](repeating: 0, count: Int(AF_DP_AUD_CTL_LEN))
    guard af_dp_aud_ctl_encode(&plain, &ctl) == AF_DP_OK else { return nil }
    let seq = txSeq
    txSeq += 1
    return Self.sealAeadDatagram(
      plain: Data(plain), sidBe8: sidBe8, key: txKey, dir: AF_DP_DIR_AUD_I2M, pktSeq: seq
    )
  }

  private static func sealAeadDatagram(
    plain: Data, sidBe8: [UInt8], key: SymmetricKey, dir: UInt32, pktSeq: UInt64
  ) -> Data? {
    guard sidBe8.count == 8, pktSeq > 0, pktSeq < kSeqMaxSafe else { return nil }
    var outer = [UInt8](repeating: 0, count: Int(AF_DP_UDP_OUTER_LEN))
    guard af_dp_udp_outer_encode(&outer, sidBe8, pktSeq) == AF_DP_OK else { return nil }
    var nonceBytes = [UInt8](repeating: 0, count: Int(AF_DP_AEAD_NONCE_LEN))
    af_dp_aead_nonce(&nonceBytes, dir, pktSeq)
    let outerData = Data(outer)
    guard let nonce = try? ChaChaPoly.Nonce(data: nonceBytes),
      let sealed = try? ChaChaPoly.seal(plain, using: key, nonce: nonce, authenticating: outerData)
    else { return nil }
    var wire = Data(capacity: outerData.count + sealed.ciphertext.count + sealed.tag.count)
    wire.append(outerData)
    wire.append(sealed.ciphertext)
    wire.append(sealed.tag)
    return wire.count <= Int(AF_DP_UDP_MTU_MAX) ? wire : nil
  }

  // MARK: - Pure Test Helpers (Offline AfarHostTests)

  @objc public static func deriveAudioKeysForTest(
    sessionIdHex: String, masterKeyB64: String
  ) -> [String: Data]? {
    var sidBytes = [UInt8](repeating: 0, count: 8)
    guard sessionIdHex.withCString({ af_dp_sid_from_hex($0, &sidBytes) }) == AF_DP_OK else {
      return nil
    }
    let b64 = masterKeyB64.trimmingCharacters(in: .whitespacesAndNewlines)
    guard var masterData = Data(base64Encoded: b64), masterData.count == 32 else { return nil }
    defer { masterData.resetBytes(in: 0..<masterData.count) }
    let ikm = SymmetricKey(data: masterData)
    let salt = Data(sidBytes)
    let m2i = AFStreamCrypto.hkdfDerive(ikm: ikm, salt: salt, info: AF_DP_HKDF_INFO_AUD_M2I)
    let i2m = AFStreamCrypto.hkdfDerive(ikm: ikm, salt: salt, info: AF_DP_HKDF_INFO_AUD_I2M)
    return [
      "m2i": m2i.withUnsafeBytes { Data($0) },
      "i2m": i2m.withUnsafeBytes { Data($0) },
    ]
  }

  @objc public static func sealDatagramForTest(
    plain: Data, sidBe8: Data, key: Data, dir: UInt32, pktSeq: UInt64
  ) -> Data? {
    guard sidBe8.count == 8, key.count == 32 else { return nil }
    return sealAeadDatagram(
      plain: plain, sidBe8: [UInt8](sidBe8), key: SymmetricKey(data: key), dir: dir, pktSeq: pktSeq
    )
  }

  @objc public static func openDatagramForTest(
    _ wire: Data, expectedSid: Data, key: Data, dir: UInt32
  ) -> NSDictionary? {
    guard expectedSid.count == 8, key.count == 32,
      let opened = AFStreamCrypto.openAeadDatagram(
        wire, expectedSid: [UInt8](expectedSid), key: SymmetricKey(data: key), dir: dir
      )
    else { return nil }
    return ["pktSeq": NSNumber(value: opened.pktSeq), "plain": opened.plain]
  }

  @objc public func prepareKeysOnlyForTest() -> Bool {
    return audIoQueue.sync {
      self.started = true
      return self.prepareKeysLocked()
    }
  }

  @objc public func internalConfigMasterKeyLengthForTest() -> Int {
    return audIoQueue.sync { self.config.masterKeyB64.count }
  }

  @objc public func setTestTxCapture(_ handler: ((Data) -> Void)?) {
    audIoQueue.sync { self.testTxHook = handler }
  }

  @objc public func testSimulateReady() {
    audIoQueue.sync {
      self.connReady = true
      self.beginHelloLocked()
    }
  }

  @objc public func testTickCtlTimer() {
    audIoQueue.sync { self.onCtlTickLocked() }
  }

  @objc public func testIngestDatagram(_ wire: Data) -> Bool {
    return audIoQueue.sync { self.handleDatagramLocked(wire) }
  }

  @objc public func sealControlForTest(
    op: UInt8, stateFlags: UInt8, statusCode: UInt8, ctlSeq: UInt32, lossPermille: UInt32
  ) -> Data? {
    return audIoQueue.sync {
      self.sealControlLocked(
        op: op, stateFlags: stateFlags, statusCode: statusCode,
        ctlSeq: ctlSeq, lossPermille: lossPermille
      )
    }
  }
}
