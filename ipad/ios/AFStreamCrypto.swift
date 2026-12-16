//
//  AFStreamCrypto.swift
//  Afar
//
//  iPad v0.6 Direct Stream transport & crypto engine:
//  - HKDF-SHA256 key derivation (byte-exact with Mac af_session_direct.c)
//  - UDP ChaCha20-Poly1305 video channel with interleaved XOR FEC (af_vid_udp.c),
//    HELLO/KEEPALIVE/BYE control, receiver loss feedback, and WMM VI QoS
//  - UDP ChaCha20-Poly1305 bidirectional input/control channel using MIT
//    af_direct_proto.c replay window, reliable txq, dynamic RTO, 300ms ping
//

import CryptoKit
import Foundation
import Network

@objcMembers
public final class AFStreamCrypto: NSObject, AFStreamInputSink {
  private static let kSeqMaxSafe: UInt64 = UInt64.max - 1024
  private static let kVidRxBufCap = 2 * 1024 * 1024
  private static let kVidMinWireLen =
    Int(AF_DP_UDP_OUTER_LEN) + Int(AF_DP_AEAD_TAG_LEN) + Int(AF_DP_VID_CTL_LEN)
  private static let kInPlainMax =
    Int(AF_DP_UDP_MTU_MAX) - Int(AF_DP_UDP_OUTER_LEN) - Int(AF_DP_AEAD_TAG_LEN)
  private static let kUdpMinWireLen =
    Int(AF_DP_UDP_OUTER_LEN) + Int(AF_DP_AEAD_TAG_LEN) + Int(AF_DP_IN_HDR_LEN)
  private static let kMoveCoalesceMs: UInt64 = 2
  private static let kAbsCoalesceMs: UInt64 = 4
  private static let kRtxTickMs: UInt32 = 12
  private static let kRtoMinMs: Double = 25.0
  private static let kRtoMaxMs: Double = 120.0
  private static let kMaxInflightAbs = 6
  private static let kPingIntervalMs = 300
  private static let kVidHelloIntervalMs = 50
  private static let kVidKeepaliveTicks = 10
  private static let kVidAuthTimeoutMs = 10_000
  private static let kPeerDeadTimeoutMs: UInt64 = 5_000
  private static let kLossIdrMinMs: UInt64 = 200
  private static let kTxqSoftLimit: UInt32 = 48
  private static let kAbsTxqSoftLimit: UInt32 = 32
  static let kReleaseAllRetries = 3
  private static let kFinalFlushTimeoutMs = 40
  private static let kUdpRearmDelayMs = 20

  let config: AFStreamSessionConfig
  private weak var delegate: AFStreamCryptoDelegate?
  let ioQueue = DispatchQueue(label: "com.afar.stream.crypto.io", qos: .userInteractive)

  private var started = false, disconnectedNotified = false
  var stopped = false
  private var connectNotified = false, receivedAnyVideoFrame = false
  private var vidReady = false, vidReceiving = false
  private var udpReady = false, udpReceiving = false
  private var relDirty = false, moveFlushScheduled = false
  private var absDirty = false, absFlushScheduled = false

  private var keys = AFDerivedKeys()
  private var vidConn: NWConnection?, udpConn: NWConnection?
  private var vidRx: UnsafeMutablePointer<af_dp_vid_rx_t>?
  private var vidBuf0: UnsafeMutablePointer<UInt8>?, vidBuf1: UnsafeMutablePointer<UInt8>?
  private var vidRxReplay = af_dp_replay_t()
  private var vidTxSeq: UInt64 = 1
  private var vidTickCount = 0
  private var winFramesOk: UInt32 = 0, winFramesLost: UInt32 = 0
  private var lastLossIdrMs: UInt64 = 0, lastPeerActivityMs: UInt64 = 0

  private var udpTxSeq: UInt64 = 1, lastMoveTxMs: UInt64 = 0, lastAbsTxMs: UInt64 = 0
  var srttMs: Double = 25.0
  var diag = AFStreamCryptoDiag()
  private var latestAbsNx: Float = 0, latestAbsNy: Float = 0
  private var cumDx: UInt32 = 0, cumDy: UInt32 = 0, cumWx: UInt32 = 0, cumWy: UInt32 = 0
  var releaseAllRetryLeft = 0
  private var lastM2iEvSeq: UInt32 = 0

  var txq = af_dp_txq_t()
  private var rxReplay = af_dp_replay_t()
  private var rtxTimer: DispatchSourceTimer?, pingTimer: DispatchSourceTimer?
  private var vidCtlTimer: DispatchSourceTimer?, vidAuthTimer: DispatchSourceTimer?

  @objc public init(config: AFStreamSessionConfig, delegate: AFStreamCryptoDelegate?) {
    self.config = config
    self.delegate = delegate
    super.init()
    af_dp_txq_init(&txq)
    af_dp_replay_init(&rxReplay)
    af_dp_replay_init(&vidRxReplay)
  }

  deinit {
    cancelTimersLocked()
    vidConn?.cancel()
    udpConn?.cancel()
    freeVidRxLocked()
    keys.wipe()
  }

  // MARK: - Lifecycle

  @objc public func start() {
    ioQueue.async { [weak self] in self?.startLocked() }
  }

  @objc public func stop() {
    ioQueue.async { [weak self] in
      self?.stopLocked(
        notifyError: nil, authFailed: false, shouldNotify: false, sendFinalRelease: true, reason: "user_stop"
      )
    }
  }

  private func startLocked() {
    guard !started, !stopped else { return }
    started = true
    diag = AFStreamCryptoDiag()
    diag.startMs = Self.monotonicMs()
    guard preparePinsAndKeysLocked() else {
      let err = makeError(.invalidConfig, "Invalid session key, session ID, or certificate pin")
      stopLocked(
        notifyError: err, authFailed: true, shouldNotify: true, sendFinalRelease: false, reason: "invalid_config"
      )
      return
    }
    let cleanHost = Self.normalizeHost(config.host)
    guard !cleanHost.isEmpty,
      let vidPort = NWEndpoint.Port(rawValue: config.videoPort),
      let inPort = NWEndpoint.Port(rawValue: config.inputPort)
    else {
      stopLocked(
        notifyError: makeError(.invalidConfig, "Invalid host or ports"),
        authFailed: false, shouldNotify: true, sendFinalRelease: false, reason: "invalid_endpoint"
      )
      return
    }
    logStartLocked()
    allocVidRxLocked()
    let host = NWEndpoint.Host(cleanHost)
    startVidUdpLocked(host: host, port: vidPort)
    startUdpLocked(host: host, port: inPort)
    startTimersLocked()
  }

  private func allocVidRxLocked() {
    freeVidRxLocked()
    let rx = UnsafeMutablePointer<af_dp_vid_rx_t>.allocate(capacity: 1)
    let b0 = UnsafeMutablePointer<UInt8>.allocate(capacity: Self.kVidRxBufCap)
    let b1 = UnsafeMutablePointer<UInt8>.allocate(capacity: Self.kVidRxBufCap)
    af_dp_vid_rx_init(rx, b0, b1, Self.kVidRxBufCap)
    vidRx = rx; vidBuf0 = b0; vidBuf1 = b1
  }

  private func freeVidRxLocked() {
    vidRx?.deallocate(); vidRx = nil
    vidBuf0?.deallocate(); vidBuf0 = nil
    vidBuf1?.deallocate(); vidBuf1 = nil
  }

  private func stopLocked(
    notifyError: NSError?,
    authFailed: Bool,
    shouldNotify: Bool,
    sendFinalRelease: Bool,
    reason: String
  ) {
    let wasStopped = stopped
    if started && !wasStopped {
      logStopSummaryLocked(reason: reason, authFailed: authFailed)
    }
    let finalInConn = (sendFinalRelease && !wasStopped && udpReady) ? udpConn : nil
    let finalInWire = finalInConn != nil ? buildFinalReleaseWireLocked() : nil
    let finalVidConn = (sendFinalRelease && !wasStopped && vidReady) ? vidConn : nil
    let finalVidWire = finalVidConn != nil ? sealVidCtlLocked(type: UInt8(AF_DP_VID_CTL_BYE), lossPm: 0) : nil

    stopped = true; vidReady = false; vidReceiving = false
    udpReady = false; udpReceiving = false; releaseAllRetryLeft = 0
    cancelTimersLocked()
    vidConn?.stateUpdateHandler = nil
    if let vc = finalVidConn, let vw = finalVidWire {
      vidConn = nil
      flushFinalUdpAndCancel(conn: vc, wire: vw)
    } else {
      vidConn?.cancel(); vidConn = nil
    }
    udpConn?.stateUpdateHandler = nil
    if let conn = finalInConn, let wire = finalInWire {
      udpConn = nil
      flushFinalUdpAndCancel(conn: conn, wire: wire)
    } else {
      udpConn?.cancel(); udpConn = nil
    }

    freeVidRxLocked()
    lastM2iEvSeq = 0; srttMs = 25.0; lastPeerActivityMs = 0
    af_dp_txq_init(&txq); af_dp_replay_init(&rxReplay); af_dp_replay_init(&vidRxReplay)
    keys.wipe()
    config.clearSecrets()

    if shouldNotify && !disconnectedNotified && !wasStopped {
      disconnectedNotified = true
      let del = delegate
      DispatchQueue.main.async {
        del?.streamCryptoDidDisconnectWithError(notifyError, authFailed: authFailed)
      }
    }
  }

  private func buildFinalReleaseWireLocked() -> Data? {
    var pkt = af_dp_in_pkt_t()
    pkt.hdr.ver = UInt8(AF_DP_IN_VER)
    pkt.hdr.flags = UInt8(AF_IN_FLAG_RELEASE_ALL)
    if txq.count > 0 { _ = af_dp_txq_pack(&txq, Self.monotonicMs(), 0, &pkt) }
    return sealUdpWireLocked(&pkt)
  }

  private func flushFinalUdpAndCancel(conn: NWConnection, wire: Data) {
    var cancelled = false
    let fallback = DispatchWorkItem {
      guard !cancelled else { return }
      cancelled = true; conn.cancel()
    }
    ioQueue.asyncAfter(deadline: .now() + .milliseconds(Self.kFinalFlushTimeoutMs), execute: fallback)
    conn.send(content: wire, completion: .contentProcessed { _ in
      fallback.cancel()
      guard !cancelled else { return }
      cancelled = true; conn.cancel()
    })
  }

  // MARK: - Key Derivation & Pin Check

  private func preparePinsAndKeysLocked() -> Bool {
    guard Self.buildExpectedPins(
      expectedMacFpHex: config.expectedMacFpHex, tlsCertSha256Hex: config.tlsCertSha256Hex
    ) != nil else { return false }

    var sidBytes = [UInt8](repeating: 0, count: 8)
    guard config.sessionIdHex.withCString({ af_dp_sid_from_hex($0, &sidBytes) }) == AF_DP_OK else {
      return false
    }
    let b64 = config.masterKeyB64.trimmingCharacters(in: .whitespacesAndNewlines)
    guard var masterData = Data(base64Encoded: b64), masterData.count == 32 else { return false }
    defer { masterData.resetBytes(in: 0..<masterData.count) }

    let ikm = SymmetricKey(data: masterData), salt = Data(sidBytes)
    let vidKey = Self.hkdfDerive(ikm: ikm, salt: salt, info: AF_DP_HKDF_INFO_VID_AUTH)
    let i2mKey = Self.hkdfDerive(ikm: ikm, salt: salt, info: AF_DP_HKDF_INFO_IN_I2M)
    let m2iKey = Self.hkdfDerive(ikm: ikm, salt: salt, info: AF_DP_HKDF_INFO_CTL_M2I)
    keys = AFDerivedKeys(sidBe8: sidBytes, keyVid: vidKey, keyI2M: i2mKey, keyM2I: m2iKey)
    config.clearSecrets()
    return true
  }

  // MARK: - UDP ChaCha20-Poly1305 + Interleaved XOR FEC Video Channel

  private func startVidUdpLocked(host: NWEndpoint.Host, port: NWEndpoint.Port) {
    let params = NWParameters.udp
    params.serviceClass = .interactiveVideo
    let conn = NWConnection(host: host, port: port, using: params)
    vidConn = conn
    conn.stateUpdateHandler = { [weak self] state in
      guard let self = self, !self.stopped else { return }
      switch state {
      case .ready:
        self.vidReady = true
        if !self.vidReceiving { self.receiveVidMessageLocked() }
        self.sendVidCtlLocked(type: UInt8(AF_DP_VID_CTL_HELLO), lossPm: 0)
      case .failed(let nwErr):
        let isAuth = !self.receivedAnyVideoFrame
        self.stopLocked(
          notifyError: self.makeError(.connectionClosed, nwErr.localizedDescription),
          authFailed: isAuth, shouldNotify: true, sendFinalRelease: false, reason: "vid_nw_failed"
        )
      default: break
      }
    }
    conn.start(queue: ioQueue)
  }

  private func sealVidCtlLocked(type: UInt8, lossPm: UInt32) -> Data? {
    guard let keyVid = keys.keyVid, keys.sidBe8.count == 8, vidTxSeq < Self.kSeqMaxSafe else {
      return nil
    }
    let seq = vidTxSeq; vidTxSeq += 1
    return Self.sealVidCtl(type: type, lossPm: lossPm, sidBe8: keys.sidBe8, keyVid: keyVid, seq: seq)
  }

  private func sendVidCtlLocked(type: UInt8, lossPm: UInt32) {
    guard !stopped, vidReady, let conn = vidConn else { return }
    guard let wire = sealVidCtlLocked(type: type, lossPm: lossPm) else { return }
    conn.send(content: wire, completion: .idempotent)
  }

  private func onVidCtlTickLocked() {
    guard !stopped, vidReady else { return }
    if !receivedAnyVideoFrame {
      sendVidCtlLocked(type: UInt8(AF_DP_VID_CTL_HELLO), lossPm: 0)
      return
    }
    vidTickCount += 1
    guard vidTickCount >= Self.kVidKeepaliveTicks else { return }
    vidTickCount = 0
    let tot = winFramesOk &+ winFramesLost
    let lossPm: UInt32 = tot > 0 ? min(1000, (winFramesLost &* 1000) / tot) : 0
    winFramesOk = 0; winFramesLost = 0
    sendVidCtlLocked(type: UInt8(AF_DP_VID_CTL_KEEPALIVE), lossPm: lossPm)

    let nowMs = Self.monotonicMs()
    if lastPeerActivityMs != 0 && nowMs > lastPeerActivityMs &&
      (nowMs - lastPeerActivityMs) >= Self.kPeerDeadTimeoutMs {
      stopLocked(
        notifyError: makeError(.connectionClosed, "Video peer timed out"),
        authFailed: false, shouldNotify: true, sendFinalRelease: false, reason: "peer_timeout"
      )
    }
  }

  private func receiveVidMessageLocked() {
    guard !stopped, !vidReceiving, let conn = vidConn else { return }
    vidReceiving = true
    conn.receiveMessage { [weak self] data, _, _, error in
      guard let self = self else { return }
      self.vidReceiving = false
      guard !self.stopped else { return }
      if let data = data, !data.isEmpty { self.handleVidDatagramLocked(data) }
      if error == nil {
        self.receiveVidMessageLocked()
      } else {
        self.ioQueue.asyncAfter(deadline: .now() + .milliseconds(Self.kUdpRearmDelayMs)) {
          [weak self] in
          guard let self = self, !self.stopped, self.vidReady else { return }
          self.receiveVidMessageLocked()
        }
      }
    }
  }

  private func handleVidDatagramLocked(_ data: Data) {
    guard data.count >= Self.kVidMinWireLen, data.count <= Int(AF_DP_VID_UDP_MTU),
      let keyVid = keys.keyVid, let rx = vidRx, keys.sidBe8.count == 8
    else { return }
    guard let opened = Self.openAeadDatagram(
      data, expectedSid: keys.sidBe8, key: keyVid, dir: AF_DP_DIR_VID_M2I
    ) else {
      recordAeadFailLocked(channel: "vid")
      return
    }
    let pktSeq = opened.pktSeq, plainData = opened.plain

    var isNewest: Int32 = 0
    guard af_dp_replay_check(&vidRxReplay, pktSeq, &isNewest) == AF_DP_OK else {
      diag.replayDrop &+= 1
      return
    }
    diag.rxVidPkts &+= 1
    lastPeerActivityMs = Self.monotonicMs()

    if plainData.count == Int(AF_DP_VID_CTL_LEN) {
      var ctl = af_dp_vid_ctl_t()
      let crc = Self.withBytes(plainData) { af_dp_vid_ctl_decode(&ctl, $0, plainData.count) } ?? AF_DP_ERR_ARG
      if crc == AF_DP_OK && ctl.type == UInt8(AF_DP_VID_CTL_BYE) {
        stopLocked(
          notifyError: makeError(.connectionClosed, "Video stream closed by peer"),
          authFailed: false, shouldNotify: true, sendFinalRelease: false, reason: "peer_bye"
        )
      }
      return
    }

    var readySlot: UnsafeMutablePointer<af_dp_vid_rx_slot_t>?
    let pushRc = Self.withBytes(plainData) {
      af_dp_vid_rx_push(rx, $0, plainData.count, &readySlot)
    } ?? AF_DP_ERR_ARG

    if rx.pointee.evicted_incomplete {
      winFramesLost &+= 1
      diag.rxVidLost &+= 1
      let nowMs = Self.monotonicMs()
      if nowMs >= lastLossIdrMs + Self.kLossIdrMinMs {
        lastLossIdrMs = nowMs
        diag.idrReq &+= 1
        sendUdpPacketLocked(extraFlags: UInt8(AF_IN_FLAG_REQ_IDR), packTxq: true)
      }
    }
    guard pushRc == AF_DP_VID_RX_READY, let slot = readySlot?.pointee else { return }
    winFramesOk &+= 1
    diag.rxVidFrames &+= 1
    if !receivedAnyVideoFrame {
      receivedAnyVideoFrame = true
      vidAuthTimer?.cancel(); vidAuthTimer = nil
      logFirstFrameLocked(seq: slot.frame_seq, bytes: Int(slot.frame_len))
      if !connectNotified {
        connectNotified = true
        let del = delegate
        DispatchQueue.main.async { del?.streamCryptoDidConnect() }
      }
      sendUdpPacketLocked(extraFlags: UInt8(AF_IN_FLAG_PING_PONG), packTxq: true)
    }
    let frameData: Data
    if slot.frame_len > 0, let ptr = slot.data_buf {
      frameData = Data(bytes: ptr, count: Int(slot.frame_len))
    } else {
      frameData = Data()
    }
    delegate?.streamCryptoDidReceiveVideoFrame(
      frameData, flags: slot.flags, frameSeq: slot.frame_seq, captureUs: slot.capture_us
    )
  }

  // MARK: - UDP ChaCha20-Poly1305 Input & Control Channel

  private func startUdpLocked(host: NWEndpoint.Host, port: NWEndpoint.Port) {
    let udpParams = NWParameters.udp
    udpParams.serviceClass = .interactiveVoice
    let conn = NWConnection(host: host, port: port, using: udpParams)
    udpConn = conn
    conn.stateUpdateHandler = { [weak self] state in
      guard let self = self, !self.stopped else { return }
      if case .ready = state {
        self.udpReady = true
        if !self.udpReceiving { self.receiveUdpMessageLocked() }
        self.sendUdpPacketLocked(extraFlags: UInt8(AF_IN_FLAG_PING_PONG), packTxq: true)
      } else if case .failed = state {
        self.udpReady = false
      }
    }
    conn.start(queue: ioQueue)
  }

  private func receiveUdpMessageLocked() {
    guard !stopped, !udpReceiving, let conn = udpConn else { return }
    udpReceiving = true
    conn.receiveMessage { [weak self] data, _, _, error in
      guard let self = self else { return }
      self.udpReceiving = false
      guard !self.stopped else { return }
      if let data = data, !data.isEmpty { self.handleUdpDatagramLocked(data) }
      if error == nil {
        self.receiveUdpMessageLocked()
      } else {
        self.ioQueue.asyncAfter(deadline: .now() + .milliseconds(Self.kUdpRearmDelayMs)) {
          [weak self] in
          guard let self = self, !self.stopped, self.udpReady else { return }
          self.receiveUdpMessageLocked()
        }
      }
    }
  }

  private func handleUdpDatagramLocked(_ data: Data) {
    guard data.count >= Self.kUdpMinWireLen, data.count <= Int(AF_DP_UDP_MTU_MAX),
      let keyM2I = keys.keyM2I, keys.sidBe8.count == 8
    else { return }
    guard var opened = Self.openAeadDatagram(
      data, expectedSid: keys.sidBe8, key: keyM2I, dir: AF_DP_DIR_M2I
    ) else {
      recordAeadFailLocked(channel: "in")
      return
    }
    defer { opened.plain.resetBytes(in: 0..<opened.plain.count) }
    var isNewest: Int32 = 0
    guard af_dp_replay_check(&rxReplay, opened.pktSeq, &isNewest) == AF_DP_OK else {
      diag.replayDrop &+= 1
      return
    }
    diag.rxInPkts &+= 1
    lastPeerActivityMs = Self.monotonicMs()
    var pkt = af_dp_in_pkt_t()
    let decRc = Self.withBytes(opened.plain) { af_dp_in_decode(&pkt, $0, opened.plain.count) } ?? AF_DP_ERR_ARG
    guard decRc == AF_DP_OK else { return }
    processM2IPacketLocked(&pkt)
  }

  private func currentRtxMsLocked() -> UInt32 {
    let rto = min(max(srttMs * 2.0 + 10.0, Self.kRtoMinMs), Self.kRtoMaxMs)
    return UInt32(rto.rounded())
  }

  private func processM2IPacketLocked(_ pkt: inout af_dp_in_pkt_t) {
    af_dp_txq_ack(&txq, pkt.hdr.ack_ev_seq)
    if absDirty && Self.pendingAbsCount(in: &txq) < Self.kMaxInflightAbs {
      flushAbsLocked()
    }
    if (pkt.hdr.flags & UInt8(AF_IN_FLAG_PING_PONG)) != 0 && pkt.hdr.client_us != 0 {
      let nowUs = Self.monotonicUs()
      if nowUs >= pkt.hdr.client_us {
        let sampleMs = Double(nowUs - pkt.hdr.client_us) / 1000.0
        srttMs = srttMs * 0.75 + min(sampleMs, 500.0) * 0.25
        let rttMs = UInt32(min((nowUs - pkt.hdr.client_us) / 1000, UInt64(UInt32.max)))
        let del = delegate
        DispatchQueue.main.async { del?.streamCryptoDidUpdateRttMs(rttMs) }
      }
    }
    let evCnt = min(Int(pkt.hdr.ev_cnt), Int(AF_DP_IN_MAX_EVS))
    guard evCnt > 0 else { return }
    withUnsafePointer(to: &pkt.evs) { tuplePtr in
      tuplePtr.withMemoryRebound(to: af_dp_ev_t.self, capacity: Int(AF_DP_IN_MAX_EVS)) { evPtr in
        for i in 0..<evCnt {
          let ev = evPtr[i]
          guard ev.kind == UInt8(AF_EV_SEC_INPUT.rawValue), ev.ev_seq != 0 else { continue }
          if lastM2iEvSeq == 0 || Int32(bitPattern: ev.ev_seq &- lastM2iEvSeq) > 0 {
            lastM2iEvSeq = ev.ev_seq
            let active = ev.u.sec_input.active != 0, del = delegate
            DispatchQueue.main.async { del?.streamCryptoDidUpdateSecureInput(active) }
          }
        }
      }
    }
  }

  func sendUdpPacketLocked(extraFlags: UInt8, packTxq: Bool, rtxMs: UInt32? = nil) {
    guard !stopped, udpReady else { return }
    var pkt = af_dp_in_pkt_t()
    pkt.hdr.ver = UInt8(AF_DP_IN_VER); pkt.hdr.flags = extraFlags
    let nowMs = Self.monotonicMs()
    let effRtx = rtxMs ?? currentRtxMsLocked()
    if packTxq && txq.count > 0 { _ = af_dp_txq_pack(&txq, nowMs, effRtx, &pkt) }
    sendPacketLocked(&pkt, nowMs: nowMs)
  }

  @discardableResult
  func flushDueTxqLocked(extraFlags: UInt8 = 0, rtxMs: UInt32? = nil) -> Int {
    guard !stopped, udpReady, txq.count > 0 else { return 0 }
    let effRtx = rtxMs ?? currentRtxMsLocked()
    var sent = 0
    for _ in 0..<4 {
      var pkt = af_dp_in_pkt_t(); pkt.hdr.flags = extraFlags
      let nowMs = Self.monotonicMs()
      guard af_dp_txq_pack(&txq, nowMs, effRtx, &pkt) > 0 else { break }
      sendPacketLocked(&pkt, nowMs: nowMs)
      sent += 1
      if stopped { break }
    }
    return sent
  }

  private func onRtxTickLocked() {
    guard !stopped, udpReady else { return }
    let rtoMs = currentRtxMsLocked()
    if releaseAllRetryLeft > 0 {
      releaseAllRetryLeft -= 1
      let relFlag = UInt8(AF_IN_FLAG_RELEASE_ALL)
      if txq.count == 0 || flushDueTxqLocked(extraFlags: relFlag, rtxMs: rtoMs) == 0 {
        sendUdpPacketLocked(extraFlags: relFlag, packTxq: false)
      }
      return
    }
    flushDueTxqLocked(extraFlags: 0, rtxMs: rtoMs)
  }

  private func sendPacketLocked(_ pkt: inout af_dp_in_pkt_t, nowMs: UInt64) {
    guard !stopped, udpReady, let conn = udpConn else { return }
    if udpTxSeq >= Self.kSeqMaxSafe {
      stopLocked(
        notifyError: makeError(.sequenceExhausted, "UDP sequence ceiling reached"),
        authFailed: false, shouldNotify: true, sendFinalRelease: false, reason: "seq_exhausted"
      )
      return
    }
    guard let wire = sealUdpWireLocked(&pkt) else { return }
    relDirty = false; lastMoveTxMs = nowMs
    conn.send(content: wire, completion: .idempotent)
  }

  private func sealUdpWireLocked(_ pkt: inout af_dp_in_pkt_t) -> Data? {
    guard let keyI2M = keys.keyI2M, keys.sidBe8.count == 8, udpTxSeq < Self.kSeqMaxSafe else {
      return nil
    }
    pkt.hdr.ver = UInt8(AF_DP_IN_VER)
    if Self.packetContainsAbs(&pkt) { pkt.hdr.flags |= UInt8(AF_IN_FLAG_HAS_ABS) }
    pkt.hdr.ack_ev_seq = lastM2iEvSeq
    pkt.hdr.cum_dx = cumDx; pkt.hdr.cum_dy = cumDy
    pkt.hdr.cum_wx = cumWx; pkt.hdr.cum_wy = cumWy
    pkt.hdr.client_us = Self.monotonicUs()

    var plainBuf = [UInt8](repeating: 0, count: Self.kInPlainMax), plainLen = 0
    guard af_dp_in_encode(&pkt, &plainBuf, plainBuf.count, &plainLen) == AF_DP_OK else { return nil }
    defer { for i in 0..<plainLen { plainBuf[i] = 0 } }

    let seq = udpTxSeq; udpTxSeq += 1
    var outerBytes = [UInt8](repeating: 0, count: Int(AF_DP_UDP_OUTER_LEN))
    guard af_dp_udp_outer_encode(&outerBytes, keys.sidBe8, seq) == AF_DP_OK else { return nil }
    var nonceBytes = [UInt8](repeating: 0, count: Int(AF_DP_AEAD_NONCE_LEN))
    af_dp_aead_nonce(&nonceBytes, AF_DP_DIR_I2M, seq)

    let outerData = Data(outerBytes)
    guard let nonce = try? ChaChaPoly.Nonce(data: nonceBytes),
      let sealed = try? ChaChaPoly.seal(
        Data(plainBuf[0..<plainLen]), using: keyI2M, nonce: nonce, authenticating: outerData
      )
    else { return nil }
    var wire = Data(capacity: outerData.count + sealed.ciphertext.count + sealed.tag.count)
    wire.append(outerData); wire.append(sealed.ciphertext); wire.append(sealed.tag)
    return wire.count <= Int(AF_DP_UDP_MTU_MAX) ? wire : nil
  }

  // MARK: - Timers & Move Coalescing

  private func startTimersLocked() {
    rtxTimer = makeTimer(intervalMs: Int(Self.kRtxTickMs), leewayMs: 2) { [weak self] in
      self?.onRtxTickLocked()
    }
    pingTimer = makeTimer(intervalMs: Self.kPingIntervalMs, leewayMs: 15) { [weak self] in
      self?.sendUdpPacketLocked(extraFlags: UInt8(AF_IN_FLAG_PING_PONG), packTxq: true)
    }
    vidCtlTimer = makeTimer(intervalMs: Self.kVidHelloIntervalMs, leewayMs: 5) { [weak self] in
      self?.onVidCtlTickLocked()
    }
    let authTmr = DispatchSource.makeTimerSource(queue: ioQueue)
    authTmr.schedule(deadline: .now() + .milliseconds(Self.kVidAuthTimeoutMs), leeway: .milliseconds(50))
    authTmr.setEventHandler { [weak self] in
      guard let self = self, !self.stopped, !self.receivedAnyVideoFrame else { return }
      self.stopLocked(
        notifyError: self.makeError(.authRejected, "Video stream auth timed out"),
        authFailed: true, shouldNotify: true, sendFinalRelease: false, reason: "auth_timeout"
      )
    }
    authTmr.resume()
    vidAuthTimer = authTmr
  }

  private func makeTimer(
    intervalMs: Int, leewayMs: Int, handler: @escaping () -> Void
  ) -> DispatchSourceTimer {
    let t = DispatchSource.makeTimerSource(queue: ioQueue)
    t.schedule(deadline: .now() + .milliseconds(intervalMs),
               repeating: .milliseconds(intervalMs), leeway: .milliseconds(leewayMs))
    t.setEventHandler(handler: handler); t.resume()
    return t
  }

  private func cancelTimersLocked() {
    rtxTimer?.cancel(); rtxTimer = nil
    pingTimer?.cancel(); pingTimer = nil
    vidCtlTimer?.cancel(); vidCtlTimer = nil
    vidAuthTimer?.cancel(); vidAuthTimer = nil
    moveFlushScheduled = false
    absFlushScheduled = false
  }

  private func scheduleMoveFlushLocked() {
    guard !stopped, relDirty else { return }
    let nowMs = Self.monotonicMs()
    if nowMs >= lastMoveTxMs + Self.kMoveCoalesceMs {
      sendUdpPacketLocked(extraFlags: 0, packTxq: true); return
    }
    guard !moveFlushScheduled else { return }
    moveFlushScheduled = true
    let delayMs = Int(lastMoveTxMs + Self.kMoveCoalesceMs - nowMs)
    ioQueue.asyncAfter(deadline: .now() + .milliseconds(max(1, delayMs))) { [weak self] in
      guard let self = self, !self.stopped else { return }
      self.moveFlushScheduled = false
      if self.relDirty { self.sendUdpPacketLocked(extraFlags: 0, packTxq: true) }
    }
  }

  func pushDiscreteEventLocked(_ ev: af_dp_ev_t, droppable: Bool) {
    guard !stopped else { return }
    releaseAllRetryLeft = 0
    if droppable && txq.count >= Self.kTxqSoftLimit {
      recordTxqDropLocked(kind: ev.kind, droppable: true)
      flushDueTxqLocked()
      return
    }
    var copy = ev, seq: UInt32 = 0
    var rc = af_dp_txq_push(&txq, &copy, &seq)
    if rc == AF_DP_ERR_FULL {
      if !droppable && Self.evictOldestDroppable(in: &txq) {
        diag.txqEvict &+= 1
        rc = af_dp_txq_push(&txq, &copy, &seq)
      }
      if rc != AF_DP_OK {
        recordTxqDropLocked(kind: ev.kind, droppable: droppable)
      }
      flushDueTxqLocked()
      return
    }
    if rc == AF_DP_OK { flushDueTxqLocked() }
  }

  // MARK: - AFStreamInputSink

  public func addRelativeDeltaX(_ dx: Int32, dy: Int32) {
    ioQueue.async { [weak self] in
      guard let self = self, !self.stopped else { return }
      self.releaseAllRetryLeft = 0
      self.cumDx = self.cumDx &+ UInt32(bitPattern: dx)
      self.cumDy = self.cumDy &+ UInt32(bitPattern: dy)
      self.relDirty = true; self.scheduleMoveFlushLocked()
    }
  }

  private func enqueuePendingAbsLocked() {
    guard absDirty else { return }
    absDirty = false; lastAbsTxMs = Self.monotonicMs()
    if Self.coalesceTailUnsentAbs(in: &txq, nx: latestAbsNx, ny: latestAbsNy) { return }
    var ev = af_dp_ev_t(); ev.kind = UInt8(AF_EV_MOUSE_ABS.rawValue)
    ev.u.abs.nx = latestAbsNx; ev.u.abs.ny = latestAbsNy
    var seq: UInt32 = 0
    if af_dp_txq_push(&txq, &ev, &seq) == AF_DP_ERR_FULL {
      flushDueTxqLocked()
      if af_dp_txq_push(&txq, &ev, &seq) != AF_DP_OK {
        recordTxqDropLocked(kind: ev.kind, droppable: true)
      }
    }
  }

  public func addScrollDeltaX(_ wx: Int32, wy: Int32) {
    ioQueue.async { [weak self] in
      guard let self = self, !self.stopped else { return }
      self.releaseAllRetryLeft = 0
      if self.absDirty { self.enqueuePendingAbsLocked() }
      self.cumWx = self.cumWx &+ UInt32(bitPattern: wx)
      self.cumWy = self.cumWy &+ UInt32(bitPattern: wy)
      self.relDirty = true; self.scheduleMoveFlushLocked()
    }
  }

  private func flushAbsLocked() {
    guard !stopped, absDirty else { return }
    if Self.coalesceTailUnsentAbs(in: &txq, nx: latestAbsNx, ny: latestAbsNy) {
      absDirty = false; lastAbsTxMs = Self.monotonicMs(); flushDueTxqLocked(); return
    }
    if Self.pendingAbsCount(in: &txq) >= Self.kMaxInflightAbs || txq.count >= Self.kAbsTxqSoftLimit {
      flushDueTxqLocked(); return
    }
    absDirty = false; lastAbsTxMs = Self.monotonicMs()
    var ev = af_dp_ev_t(); ev.kind = UInt8(AF_EV_MOUSE_ABS.rawValue)
    ev.u.abs.nx = latestAbsNx; ev.u.abs.ny = latestAbsNy
    pushDiscreteEventLocked(ev, droppable: true)
  }

  public func sendAbsoluteX(_ nx: Float, y ny: Float) {
    ioQueue.async { [weak self] in
      guard let self = self, !self.stopped else { return }
      self.latestAbsNx = Self.sanitize(nx, lo: 0.0, hi: 1.0); self.latestAbsNy = Self.sanitize(ny, lo: 0.0, hi: 1.0)
      self.absDirty = true
      let nowMs = Self.monotonicMs()
      if nowMs >= self.lastAbsTxMs + Self.kAbsCoalesceMs { self.flushAbsLocked(); return }
      guard !self.absFlushScheduled else { return }
      self.absFlushScheduled = true
      self.ioQueue.asyncAfter(deadline: .now() + .milliseconds(max(1, Int(self.lastAbsTxMs + Self.kAbsCoalesceMs - nowMs)))) {
        [weak self] in guard let self = self, !self.stopped else { return }
        self.absFlushScheduled = false; self.flushAbsLocked()
      }
    }
  }

  public func sendMouseButton(_ btn: UInt8, down: Bool, hasAbs: Bool, nx: Float, ny: Float) {
    ioQueue.async { [weak self] in
      guard let self = self, !self.stopped else { return }
      if hasAbs { self.absDirty = false } else if self.absDirty { self.enqueuePendingAbsLocked() }
      var ev = af_dp_ev_t(); ev.kind = UInt8(AF_EV_MOUSE_BTN.rawValue)
      ev.u.btn.btn = min(btn, 2); ev.u.btn.down = down ? 1 : 0; ev.u.btn.has_abs = hasAbs ? 1 : 0
      ev.u.btn.nx = Self.sanitize(nx, lo: 0.0, hi: 1.0)
      ev.u.btn.ny = Self.sanitize(ny, lo: 0.0, hi: 1.0)
      self.pushDiscreteEventLocked(ev, droppable: false)
    }
  }
}
