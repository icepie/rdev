import AppKit
import XCTest
@testable import TailRemote

final class StatusBadgeAppearanceTests: XCTestCase {
    private struct RGBA {
        let r: CGFloat
        let g: CGFloat
        let b: CGFloat
        let a: CGFloat
    }

    private func srgb(_ color: NSColor?, in appearance: NSAppearance) -> RGBA? {
        guard let color else { return nil }
        var out: RGBA?
        appearance.performAsCurrentDrawingAppearance {
            guard let rgb = color.usingColorSpace(.sRGB) else { return }
            out = RGBA(r: rgb.redComponent, g: rgb.greenComponent, b: rgb.blueComponent, a: rgb.alphaComponent)
        }
        return out
    }

    private func srgb(_ cgColor: CGColor?) -> RGBA? {
        guard let cgColor, let rgb = NSColor(cgColor: cgColor)?.usingColorSpace(.sRGB) else { return nil }
        return RGBA(r: rgb.redComponent, g: rgb.greenComponent, b: rgb.blueComponent, a: rgb.alphaComponent)
    }

    private func composite(_ fg: RGBA, over bg: RGBA) -> RGBA {
        let a = fg.a
        return RGBA(
            r: fg.r * a + bg.r * (1 - a),
            g: fg.g * a + bg.g * (1 - a),
            b: fg.b * a + bg.b * (1 - a),
            a: 1
        )
    }

    private func relativeLuminance(_ c: RGBA) -> CGFloat {
        func linear(_ v: CGFloat) -> CGFloat {
            v <= 0.03928 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4)
        }
        return 0.2126 * linear(c.r) + 0.7152 * linear(c.g) + 0.0722 * linear(c.b)
    }

    private func contrastRatio(_ fg: RGBA, against bg: RGBA) -> CGFloat {
        let l1 = relativeLuminance(composite(fg, over: bg))
        let l2 = relativeLuminance(bg)
        return (max(l1, l2) + 0.05) / (min(l1, l2) + 0.05)
    }

    private func makeReadyState(connections: Int) -> HubState {
        HubState(
            languageCode: "en",
            deviceName: "Test Mac",
            remoteURL: nil,
            networkError: nil,
            displayError: nil,
            screenRecording: true,
            accessibility: true,
            launchAtLogin: false,
            lockScreenAccess: false,
            connections: connections,
            peers: [],
            incomingPeerIDs: [],
            connectingPeerIDs: [],
            wakingPeerIDs: [],
            peerWakeFeedback: [:],
            copiedPeerID: nil,
            discovering: false,
            discoveryError: nil,
            copied: false,
            directEnabled: true,
            directPort: 7444,
            directToken: "tok123",
            directInterfaces: [],
            selectedDirectAddress: "",
            directError: nil,
            directCopied: false,
            shareTab: .direct,
            aiCopiedTarget: nil,
            updaterState: .idle,
            appVersion: "2.2.0"
        )
    }

    @MainActor
    func testStatusBadgeAdaptsAcrossAppearanceTransitionsWithUnchangedState() throws {
        _ = NSApplication.shared
        let dark = try XCTUnwrap(NSAppearance(named: .darkAqua))
        let light = try XCTUnwrap(NSAppearance(named: .aqua))

        let model = HubViewModel(
            host: HostController(),
            onSyncTailnet: { $0() },
            onOpenPeer: { _ in },
            onPeersUpdated: { _ in },
            readRecent: { [:] }
        )
        let vc = HubViewController(model: model)
        let window = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: HubTheme.windowWidth, height: HubTheme.initialHeight),
            styleMask: [.titled, .closable],
            backing: .buffered,
            defer: false
        )
        window.contentViewController = vc
        _ = vc.view

        let transitions: [(NSAppearance, NSAppearance, Bool)] = [
            (dark, light, false),
            (light, dark, true)
        ]

        for connections in [0, 1] {
            let state = makeReadyState(connections: connections)
            for (initial, target, expectLightText) in transitions {
                window.appearance = initial
                initial.performAsCurrentDrawingAppearance {
                    vc.render(state, force: true)
                }
                window.layoutIfNeeded()

                window.appearance = target
                vc.render(state)
                window.layoutIfNeeded()

                let textColor = try XCTUnwrap(srgb(vc.statusLabel.textColor, in: vc.statusLabel.effectiveAppearance))
                let rootBg = try XCTUnwrap(srgb(vc.rootView.layer?.backgroundColor))
                let pillFill = try XCTUnwrap(srgb(vc.statusPill.layer?.backgroundColor))
                let pillBg = composite(pillFill, over: rootBg)
                let textLum = relativeLuminance(textColor)
                let contrast = contrastRatio(textColor, against: pillBg)

                if expectLightText {
                    XCTAssertGreaterThan(textLum, 0.7, "Expected light badge text in dark mode (connections=\(connections))")
                } else {
                    XCTAssertLessThan(textLum, 0.2, "Expected dark badge text in light mode (connections=\(connections))")
                }
                XCTAssertGreaterThanOrEqual(
                    contrast,
                    7.0,
                    "Expected WCAG AAA contrast >= 7.0 (got \(contrast), connections=\(connections), target=\(target.name.rawValue))"
                )
            }
        }
    }

    @MainActor
    func testInactiveShareTabAndOfflinePeerDotsAdaptAcrossAppearanceTransitions() throws {
        _ = NSApplication.shared
        let dark = try XCTUnwrap(NSAppearance(named: .darkAqua))
        let light = try XCTUnwrap(NSAppearance(named: .aqua))

        let tab = ShareTabButton(title: "Direct", onSelect: {})
        let offlinePeer = DesktopPeer(
            id: "peer-offline",
            name: "Sleeping Mac",
            available: false,
            deviceType: "desktop"
        )
        let peerRow = PeerRow(
            peer: offlinePeer,
            incoming: false,
            isConnecting: false,
            onConnect: { _ in },
            onWake: { _ in },
            onCopyURL: { _ in },
            onOpenTroubleshooting: {}
        )

        let container = NSView(frame: NSRect(x: 0, y: 0, width: 320, height: 120))
        container.addSubview(tab.control)
        container.addSubview(peerRow.view)
        let window = NSWindow(
            contentRect: container.frame,
            styleMask: [.titled],
            backing: .buffered,
            defer: false
        )
        window.contentView = container

        for (initial, target, expectLightDot) in [(dark, light, false), (light, dark, true)] {
            window.appearance = initial
            initial.performAsCurrentDrawingAppearance {
                tab.update(selected: false, active: false)
                peerRow.update(
                    peer: offlinePeer,
                    incoming: false,
                    isConnecting: false,
                    isWaking: false,
                    wakeFeedback: nil,
                    copiedURL: false,
                    lang: AppLanguage.shared
                )
            }
            window.layoutIfNeeded()

            window.appearance = target
            window.layoutIfNeeded()

            let tabDotColor = try XCTUnwrap(srgb(tab.dot.layer?.backgroundColor))
            let peerDotColor = try XCTUnwrap(srgb(peerRow.statusDot.layer?.backgroundColor))

            if expectLightDot {
                XCTAssertGreaterThan(relativeLuminance(tabDotColor), 0.7)
                XCTAssertGreaterThan(relativeLuminance(peerDotColor), 0.7)
            } else {
                XCTAssertLessThan(relativeLuminance(tabDotColor), 0.2)
                XCTAssertLessThan(relativeLuminance(peerDotColor), 0.2)
            }
        }
    }
}
