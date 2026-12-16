//
//  AFReviewPresenter.swift
//  Afar
//
//  iOS-only StoreKit review prompt presenter extracted from AFStreamCryptoHelpers .
//

#if os(iOS)
import Foundation
import StoreKit
import UIKit

@objc(AFReviewPresenter)
public final class AFReviewPresenter: NSObject {
  @MainActor
  @objc public static func requestReview(in scene: UIWindowScene) {
    AppStore.requestReview(in: scene)
  }
}
#endif
