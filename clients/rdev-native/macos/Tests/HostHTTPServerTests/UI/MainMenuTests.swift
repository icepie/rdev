import AppKit
import XCTest
@testable import TailRemote

@MainActor
final class MainMenuTests: XCTestCase {
    private final class TerminateSpy: NSObject {
        private(set) var terminateCallCount = 0

        @objc func terminate(_ sender: Any?) {
            terminateCallCount += 1
        }
    }

    override func setUp() {
        super.setUp()
        _ = NSApplication.shared
    }

    private func makeKeyEvent(
        modifiers: NSEvent.ModifierFlags,
        characters: String,
        charactersIgnoringModifiers: String,
        keyCode: UInt16
    ) throws -> NSEvent {
        try XCTUnwrap(
            NSEvent.keyEvent(
                with: .keyDown,
                location: .zero,
                modifierFlags: modifiers,
                timestamp: 0,
                windowNumber: 0,
                context: nil,
                characters: characters,
                charactersIgnoringModifiers: charactersIgnoringModifiers,
                isARepeat: false,
                keyCode: keyCode
            )
        )
    }

    func testMakeMainMenuStructure() throws {
        let spy = TerminateSpy()
        let mainMenu = AppDelegate.makeMainMenu(target: spy)

        XCTAssertNil(mainMenu.delegate)
        XCTAssertEqual(mainMenu.items.count, 1)

        let appMenu = try XCTUnwrap(mainMenu.items.first?.submenu)
        XCTAssertNil(appMenu.delegate)
        XCTAssertEqual(appMenu.items.count, 1)

        let quitItem = try XCTUnwrap(appMenu.items.first)
        XCTAssertEqual(quitItem.title, AppLanguage.t("menu.quit"))
        XCTAssertEqual(quitItem.action, #selector(NSApplication.terminate(_:)))
        XCTAssertEqual(quitItem.keyEquivalent, "q")
        XCTAssertEqual(quitItem.keyEquivalentModifierMask, .command)
        XCTAssertTrue(quitItem.target === spy)
    }

    func testCommandQAndCapsLockCommandQInvokeTerminate() throws {
        let spy = TerminateSpy()
        let mainMenu = AppDelegate.makeMainMenu(target: spy)

        let cmdQ = try makeKeyEvent(
            modifiers: .command,
            characters: "q",
            charactersIgnoringModifiers: "q",
            keyCode: 12
        )
        XCTAssertTrue(mainMenu.performKeyEquivalent(with: cmdQ))
        XCTAssertEqual(spy.terminateCallCount, 1)

        let capsCmdQ = try makeKeyEvent(
            modifiers: [.command, .capsLock],
            characters: "q",
            charactersIgnoringModifiers: "Q",
            keyCode: 12
        )
        XCTAssertTrue(mainMenu.performKeyEquivalent(with: capsCmdQ))
        XCTAssertEqual(spy.terminateCallCount, 2)
    }

    func testOtherModifiersAndKeysDoNotInvokeTerminate() throws {
        let spy = TerminateSpy()
        let mainMenu = AppDelegate.makeMainMenu(target: spy)

        let rejected: [(NSEvent.ModifierFlags, String, String, UInt16)] = [
            ([.command, .shift], "Q", "Q", 12),
            ([.command, .option], "q", "q", 12),
            ([.command, .control], "q", "q", 12),
            ([], "q", "q", 12),
            (.command, "r", "r", 15),
        ]

        for (modifiers, chars, ignoringMods, keyCode) in rejected {
            let event = try makeKeyEvent(
                modifiers: modifiers,
                characters: chars,
                charactersIgnoringModifiers: ignoringMods,
                keyCode: keyCode
            )
            XCTAssertFalse(mainMenu.performKeyEquivalent(with: event))
        }
        XCTAssertEqual(spy.terminateCallCount, 0)
    }

    func testThemedViewHandlesCommandRAndFallsThroughCommandQ() throws {
        let view = ThemedView()
        var refreshCount = 0
        view.onRefreshShortcut = { refreshCount += 1 }

        let cmdR = try makeKeyEvent(
            modifiers: .command,
            characters: "r",
            charactersIgnoringModifiers: "r",
            keyCode: 15
        )
        XCTAssertTrue(view.performKeyEquivalent(with: cmdR))
        XCTAssertEqual(refreshCount, 1)

        let cmdQ = try makeKeyEvent(
            modifiers: .command,
            characters: "q",
            charactersIgnoringModifiers: "q",
            keyCode: 12
        )
        XCTAssertFalse(view.performKeyEquivalent(with: cmdQ))
        XCTAssertEqual(refreshCount, 1)
    }

    func testInstallMainMenuDispatchesCommandQWithFocusedTextFieldAndPolicySwitch() throws {
        let originalMenu = NSApp.mainMenu
        let originalPolicy = NSApp.activationPolicy()
        defer {
            NSApp.mainMenu = originalMenu
            NSApp.setActivationPolicy(originalPolicy)
        }

        let spy = TerminateSpy()
        AppDelegate.installMainMenu(on: NSApp, target: spy)
        XCTAssertNotNil(NSApp.mainMenu)

        NSApp.setActivationPolicy(.regular)
        NSApp.setActivationPolicy(.accessory)
        NSApp.setActivationPolicy(.regular)

        let window = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 240, height: 80),
            styleMask: [.titled],
            backing: .buffered,
            defer: false
        )
        let field = NSTextField(frame: NSRect(x: 10, y: 20, width: 200, height: 24))
        window.contentView?.addSubview(field)
        XCTAssertTrue(window.makeFirstResponder(field))
        XCTAssertNotNil(window.fieldEditor(false, for: field))

        let cmdQ = try makeKeyEvent(
            modifiers: .command,
            characters: "q",
            charactersIgnoringModifiers: "q",
            keyCode: 12
        )
        XCTAssertFalse(window.performKeyEquivalent(with: cmdQ))
        XCTAssertTrue(NSApp.mainMenu?.performKeyEquivalent(with: cmdQ) ?? false)
        XCTAssertEqual(spy.terminateCallCount, 1)
    }
}
