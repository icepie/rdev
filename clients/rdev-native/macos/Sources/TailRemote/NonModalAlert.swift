import AppKit
import Foundation

/// Presents an `NSAlert` asynchronously without `runModal()`.
@MainActor
final class NonModalAlert: NSObject {
    private static var active: [NonModalAlert] = []
    private let alert: NSAlert
    private let tag: String?
    private var onButton: ((NSApplication.ModalResponse, NSButton) -> Bool)?
    private let onResponse: (NSApplication.ModalResponse) -> Void
    private var completed = false

    private init(
        alert: NSAlert,
        tag: String?,
        onButton: ((NSApplication.ModalResponse, NSButton) -> Bool)?,
        onResponse: @escaping (NSApplication.ModalResponse) -> Void
    ) {
        self.alert = alert
        self.tag = tag
        self.onButton = onButton
        self.onResponse = onResponse
        super.init()
    }

    @inline(never)
    static func presentError(
        tag: String,
        title: String,
        summary: String,
        context: String,
        rawError: String,
        status: String
    ) {
        let makeOnButton: (NSAlert) -> (NSApplication.ModalResponse, NSButton) -> Bool = { alert in
            { response, button in
                guard response == .alertSecondButtonReturn else { return false }
                AITroubleshoot.copyPrompt(context: context, error: rawError, status: status)
                alert.informativeText = AppLanguage.t("ai.copied")
                button.title = AppLanguage.t("share.copied")
                button.isEnabled = false
                return true
            }
        }
        if let existing = active.first(where: { $0.tag == tag }) {
            existing.alert.messageText = title
            existing.alert.informativeText = summary
            if existing.alert.buttons.count > 1 {
                existing.alert.buttons[1].title = AppLanguage.t("ai.copy")
                existing.alert.buttons[1].isEnabled = true
            }
            existing.onButton = makeOnButton(existing.alert)
            existing.alert.layout()
            NSApp.activate(ignoringOtherApps: true)
            existing.alert.window.makeKeyAndOrderFront(nil)
            return
        }
        let alert = NSAlert()
        alert.alertStyle = .warning
        alert.messageText = title
        alert.informativeText = summary
        let okButton = alert.addButton(withTitle: AppLanguage.t("update.ok"))
        okButton.keyEquivalent = "\r"
        alert.addButton(withTitle: AppLanguage.t("ai.copy"))
        present(alert, tag: tag, onButton: makeOnButton(alert))
    }

    static func present(
        _ alert: NSAlert,
        tag: String? = nil,
        onButton: ((NSApplication.ModalResponse, NSButton) -> Bool)? = nil,
        onResponse: @escaping (NSApplication.ModalResponse) -> Void = { _ in }
    ) {
        if let tag, let existing = active.first(where: { $0.tag == tag }) {
            NSApp.activate(ignoringOtherApps: true)
            existing.alert.window.makeKeyAndOrderFront(nil)
            return
        }
        let controller = NonModalAlert(alert: alert, tag: tag, onButton: onButton, onResponse: onResponse)
        active.append(controller)
        alert.layout()
        let responses: [NSApplication.ModalResponse] = [
            .alertFirstButtonReturn,
            .alertSecondButtonReturn,
            .alertThirdButtonReturn,
        ]
        for (index, button) in alert.buttons.enumerated() {
            button.target = controller
            button.action = #selector(buttonClicked(_:))
            button.tag = index < responses.count ? responses[index].rawValue : (1000 + index)
        }
        let window = alert.window
        window.isReleasedWhenClosed = false
        NotificationCenter.default.addObserver(
            controller,
            selector: #selector(windowWillClose(_:)),
            name: NSWindow.willCloseNotification,
            object: window
        )
        window.level = .floating
        window.center()
        NSApp.activate(ignoringOtherApps: true)
        window.makeKeyAndOrderFront(nil)
    }

    @objc private func buttonClicked(_ sender: NSButton) {
        let response = NSApplication.ModalResponse(rawValue: sender.tag)
        if onButton?(response, sender) == true {
            alert.window.layoutIfNeeded()
            return
        }
        finish(response)
    }

    @objc private func windowWillClose(_ notification: Notification) {
        finish(.cancel, closeWindow: false)
    }

    private func finish(_ response: NSApplication.ModalResponse, closeWindow: Bool = true) {
        guard !completed else { return }
        completed = true
        NotificationCenter.default.removeObserver(self)
        let retainedAlert = alert
        if closeWindow {
            retainedAlert.window.orderOut(nil)
        }
        Self.active.removeAll { $0 === self }
        onResponse(response)
        DispatchQueue.main.async { _ = retainedAlert }
    }

    #if !TAILREMOTE_RELEASE_APP || TAILREMOTE_UI_TEST
    static func activeAlert(tag: String) -> NSAlert? {
        active.first(where: { $0.tag == tag })?.alert
    }

    @discardableResult
    static func clickButton(tag: String, index: Int) -> Bool {
        guard let controller = active.first(where: { $0.tag == tag }),
              index >= 0, index < controller.alert.buttons.count else {
            return false
        }
        controller.buttonClicked(controller.alert.buttons[index])
        return true
    }

    static func dismiss(tag: String) {
        active.first(where: { $0.tag == tag })?.finish(.cancel)
    }
    #endif

    deinit {
        NotificationCenter.default.removeObserver(self)
    }
}
