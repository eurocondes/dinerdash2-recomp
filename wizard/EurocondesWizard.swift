import AppKit
import Foundation
import SwiftUI
import UniformTypeIdentifiers

private let euBlue = Color(red: 0.0 / 255.0, green: 51.0 / 255.0, blue: 153.0 / 255.0)
private let euYellow = Color(red: 255.0 / 255.0, green: 204.0 / 255.0, blue: 0.0 / 255.0)
private let closeRed = Color(red: 255.0 / 255.0, green: 95.0 / 255.0, blue: 87.0 / 255.0)

enum WizardPhase: Equatable {
    case idle
    case missingTools
    case building
    case success(appPath: String)
    case failure(message: String)
}

@MainActor
final class WizardModel: ObservableObject {
    @Published var phase: WizardPhase = .idle
    @Published var progress: Double = 0.0
    @Published var statusText: String = ""
    @Published var logLines: [String] = []
    @Published var showLog: Bool = false
    @Published var copiedLog: Bool = false
    @Published var showLicense: Bool = false
    @Published var isHoveringDrop: Bool = false
    @Published var selectedSourcePath: String = ""
    @Published var destinationAppPath: String = WizardModel.defaultOutputPath()

    static func defaultOutputPath() -> String {
        let sysApps = "/Applications"
        if FileManager.default.isWritableFile(atPath: sysApps) {
            return "/Applications/Diner Dash 2.app"
        }
        let userApps = NSHomeDirectory() + "/Applications"
        return userApps + "/Diner Dash 2.app"
    }

    var payloadURL: URL? {
        if let res = Bundle.main.resourceURL {
            let p = res.appendingPathComponent("payload")
            if FileManager.default.fileExists(atPath: p.path) {
                return p
            }
        }
        return nil
    }

    var logoImage: NSImage? {
        if let url = Bundle.main.url(forResource: "eurocondes_logo", withExtension: "png") {
            return NSImage(contentsOf: url)
        }
        return nil
    }

    var licenseText: String {
        if let url = Bundle.main.url(forResource: "LICENSE", withExtension: "md"),
           let txt = try? String(contentsOf: url, encoding: .utf8) {
            return txt
        }
        if let payload = payloadURL {
            let url = payload.appendingPathComponent("LICENSE.md")
            if let txt = try? String(contentsOf: url, encoding: .utf8) {
                return txt
            }
        }
        return "Revista Gentes License Agreement (see LICENSE.md in repository)."
    }

    func browseForInstallFolder() {
        let panel = NSOpenPanel()
        panel.title = "Select Diner Dash 2: Restaurant Rescue Folder"
        panel.message = "Choose the folder containing DinerDash2.exe, pflib.dll, and assets/"
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.allowsMultipleSelection = false
        if panel.runModal() == .OK, let url = panel.url {
            startBuild(installURL: url)
        }
    }

    func chooseDestinationApp() {
        let panel = NSSavePanel()
        panel.title = "Save Diner Dash 2.app"
        panel.nameFieldStringValue = "Diner Dash 2.app"
        panel.allowedContentTypes = [.applicationBundle]
        panel.directoryURL = URL(fileURLWithPath: destinationAppPath).deletingLastPathComponent()
        if panel.runModal() == .OK, let url = panel.url {
            var p = url.path
            if !p.hasSuffix(".app") {
                p += ".app"
            }
            destinationAppPath = p
        }
    }

    func hasClangTools() -> Bool {
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: "/usr/bin/xcode-select")
        proc.arguments = ["-p"]
        proc.standardOutput = Pipe()
        proc.standardError = Pipe()
        do {
            try proc.run()
            proc.waitUntilExit()
            return proc.terminationStatus == 0 && FileManager.default.isExecutableFile(atPath: "/usr/bin/clang")
        } catch {
            return false
        }
    }

    func installCommandLineTools() {
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: "/usr/bin/xcode-select")
        proc.arguments = ["--install"]
        try? proc.run()
    }

    func retryAfterTools() {
        guard !selectedSourcePath.isEmpty else {
            phase = .idle
            return
        }
        startBuild(installURL: URL(fileURLWithPath: selectedSourcePath))
    }

    func startBuild(installURL: URL) {
        selectedSourcePath = installURL.path
        if !hasClangTools() {
            phase = .missingTools
            return
        }
        guard let payload = payloadURL else {
            phase = .failure(message: "Internal payload directory is missing from the Wizard bundle.")
            return
        }
        let scriptPath = payload.appendingPathComponent("tools/recomp_from_install.py").path
        let outApp = destinationAppPath
        let srcFolder = installURL.path
        let payloadPath = payload.path

        phase = .building
        progress = 0.02
        statusText = "Starting static recompilation..."
        logLines = ["Source: \(srcFolder)", "Destination: \(outApp)"]
        showLog = false

        DispatchQueue.global(qos: .userInitiated).async {
            let proc = Process()
            proc.executableURL = URL(fileURLWithPath: "/usr/bin/python3")
            proc.arguments = [
                scriptPath,
                "--install-dir", srcFolder,
                "--output-app", outApp,
                "--payload-dir", payloadPath,
            ]
            let pipe = Pipe()
            proc.standardOutput = pipe
            proc.standardError = pipe
            var env = ProcessInfo.processInfo.environment
            env["PYTHONUNBUFFERED"] = "1"
            proc.environment = env

            do {
                try proc.run()
            } catch {
                let errMsg = "Failed to launch Python compiler: \(error.localizedDescription)"
                Task { @MainActor in
                    self.logLines.append(errMsg)
                    self.phase = .failure(message: errMsg)
                }
                return
            }

            try? pipe.fileHandleForWriting.close()
            let handle = pipe.fileHandleForReading
            var buffer = Data()
            var lastErrorLine: String = ""

            while true {
                let chunk = handle.availableData
                if chunk.isEmpty { break }
                buffer.append(chunk)
                while let nl = buffer.firstIndex(of: 0x0A) {
                    let lineData = buffer.subdata(in: 0..<nl)
                    buffer.removeSubrange(0...nl)
                    if let line = String(data: lineData, encoding: .utf8)?.trimmingCharacters(in: .whitespacesAndNewlines),
                       !line.isEmpty {
                        if line.hasPrefix("PROGRESS:") {
                            let parts = line.dropFirst("PROGRESS:".count).split(separator: ":", maxSplits: 1)
                            if parts.count == 2, let pct = Double(parts[0]) {
                                let msg = String(parts[1])
                                Task { @MainActor in
                                    self.progress = min(max(pct / 100.0, 0.0), 1.0)
                                    self.statusText = msg
                                    self.logLines.append(msg)
                                }
                            }
                        } else {
                            if line.hasPrefix("ERROR:") {
                                lastErrorLine = String(line.dropFirst("ERROR:".count))
                            }
                            Task { @MainActor in
                                self.logLines.append(line)
                            }
                        }
                    }
                }
            }

            proc.waitUntilExit()
            let exitCode = proc.terminationStatus
            Task { @MainActor in
                if exitCode == 0 {
                    self.progress = 1.0
                    self.statusText = "Diner Dash 2.app is ready!"
                    self.phase = .success(appPath: outApp)
                } else {
                    let msg = lastErrorLine.isEmpty
                        ? "Build failed (exit code \(exitCode)). Open Build Log for details."
                        : lastErrorLine
                    self.phase = .failure(message: msg)
                }
            }
        }
    }

    func copyLogToClipboard() {
        let text = logLines.joined(separator: "\n")
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(text, forType: .string)
        copiedLog = true
        DispatchQueue.main.asyncAfter(deadline: .now() + 2.0) { [weak self] in
            self?.copiedLog = false
        }
    }

    func launchBuiltApp(_ path: String) {
        NSWorkspace.shared.openApplication(
            at: URL(fileURLWithPath: path),
            configuration: NSWorkspace.OpenConfiguration()
        )
    }

    func revealInFinder(_ path: String) {
        NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: path)])
    }
}

struct WizardView: View {
    @StateObject private var model = WizardModel()

    var body: some View {
        ZStack(alignment: .topTrailing) {
            euBlue.ignoresSafeArea()

            VStack(spacing: 0) {
                Spacer().frame(height: 18)

                if let logo = model.logoImage {
                    Image(nsImage: logo)
                        .resizable()
                        .interpolation(.high)
                        .scaledToFit()
                        .frame(maxWidth: 420, maxHeight: 138)
                        .padding(.horizontal, 24)
                } else {
                    Text("eurocondes")
                        .font(.system(size: 40, weight: .bold, design: .rounded))
                        .foregroundColor(euYellow)
                }

                Spacer().frame(height: 14)

                VStack(spacing: 3) {
                    Text("Welcome to the")
                    Text("Diner Dash 2: Restaurant Rescue")
                    Text("Runtime Wizard")
                }
                .font(.system(size: 20, weight: .regular))
                .foregroundColor(euYellow)
                .multilineTextAlignment(.center)

                Spacer().frame(height: 22)

                centerContent
                    .padding(.horizontal, 48)

                Spacer(minLength: 16)

                footerView
                    .padding(.bottom, 14)
                    .padding(.horizontal, 22)
            }

            // Top-right red close circle matching mockup
            Button(action: { NSApp.terminate(nil) }) {
                Circle()
                    .fill(closeRed)
                    .frame(width: 12, height: 12)
            }
            .buttonStyle(.plain)
            .help("Close Wizard")
            .padding(.top, 14)
            .padding(.trailing, 14)
        }
        .frame(width: 600, height: 610)
        .sheet(isPresented: $model.showLicense) {
            LicenseSheet(text: model.licenseText)
        }
    }

    @ViewBuilder
    private var centerContent: some View {
        switch model.phase {
        case .idle:
            VStack(spacing: 12) {
                dropZoneView
                destinationPickerRow
            }
        case .missingTools:
            statusCard {
                Image(systemName: "hammer.circle.fill")
                    .font(.system(size: 40))
                    .foregroundColor(euYellow)
                Text("Xcode Command Line Tools Required")
                    .font(.system(size: 16, weight: .semibold))
                    .foregroundColor(.white)
                Text("Apple's clang compiler is needed to compile the translated C code natively on your Mac.")
                    .font(.system(size: 13))
                    .foregroundColor(.white.opacity(0.9))
                    .multilineTextAlignment(.center)
                HStack(spacing: 12) {
                    Button("Install Developer Tools") { model.installCommandLineTools() }
                        .buttonStyle(YellowActionButtonStyle())
                    Button("Retry") { model.retryAfterTools() }
                        .buttonStyle(OutlineActionButtonStyle())
                }
            }
        case .building:
            statusCard {
                Text(model.statusText)
                    .font(.system(size: 14, weight: .medium))
                    .foregroundColor(.white)
                    .multilineTextAlignment(.center)
                ProgressView(value: model.progress)
                    .progressViewStyle(.linear)
                    .tint(euYellow)
                    .frame(maxWidth: 400)
                Text("\(Int(model.progress * 100))%")
                    .font(.system(size: 13, weight: .semibold, design: .monospaced))
                    .foregroundColor(euYellow)
                Button(model.showLog ? "Hide Build Log" : "Show Build Log") {
                    model.showLog.toggle()
                }
                .buttonStyle(.plain)
                .font(.system(size: 12))
                .foregroundColor(.white.opacity(0.85))
                if model.showLog {
                    logScrollView
                }
            }
        case .success(let appPath):
            statusCard {
                Image(systemName: "checkmark.seal.fill")
                    .font(.system(size: 42))
                    .foregroundColor(euYellow)
                Text("Diner Dash 2.app Created!")
                    .font(.system(size: 17, weight: .bold))
                    .foregroundColor(.white)
                Text(appPath)
                    .font(.system(size: 11, design: .monospaced))
                    .foregroundColor(.white.opacity(0.85))
                    .lineLimit(2)
                    .multilineTextAlignment(.center)
                HStack(spacing: 12) {
                    Button("Launch Diner Dash 2") { model.launchBuiltApp(appPath) }
                        .buttonStyle(YellowActionButtonStyle())
                    Button("Show in Finder") { model.revealInFinder(appPath) }
                        .buttonStyle(OutlineActionButtonStyle())
                }
                Button("Build Another Copy") { model.phase = .idle }
                    .buttonStyle(.plain)
                    .font(.system(size: 12))
                    .foregroundColor(euYellow.opacity(0.9))
            }
        case .failure(let message):
            statusCard {
                Image(systemName: "exclamationmark.triangle.fill")
                    .font(.system(size: 38))
                    .foregroundColor(euYellow)
                Text("Could Not Build Runtime")
                    .font(.system(size: 16, weight: .bold))
                    .foregroundColor(.white)
                Text(message)
                    .font(.system(size: 12))
                    .foregroundColor(.white.opacity(0.95))
                    .multilineTextAlignment(.center)
                    .lineLimit(5)
                logScrollView
                Button("Try Another Folder") { model.phase = .idle }
                    .buttonStyle(YellowActionButtonStyle())
            }
        }
    }

    private var dropZoneView: some View {
        Button(action: { model.browseForInstallFolder() }) {
            ZStack {
                RoundedRectangle(cornerRadius: 4)
                    .fill(Color.white.opacity(model.isHoveringDrop ? 0.34 : 0.24))
                RoundedRectangle(cornerRadius: 4)
                    .strokeBorder(
                        style: StrokeStyle(lineWidth: 1.5, dash: [6, 4])
                    )
                    .foregroundColor(model.isHoveringDrop ? euYellow : Color.black.opacity(0.45))

                VStack(spacing: 12) {
                    Image(systemName: "square.and.arrow.down")
                        .font(.system(size: 36, weight: .light))
                        .foregroundColor(euBlue.opacity(0.75))

                    Text("Browse for your\nDiner Dash 2: Restaurant Rescue\ninstallation folder")
                        .font(.system(size: 18, weight: .regular))
                        .foregroundColor(euYellow)
                        .multilineTextAlignment(.center)
                        .lineSpacing(2)
                }
                .padding(.vertical, 28)
                .padding(.horizontal, 20)
            }
            .frame(height: 198)
        }
        .buttonStyle(.plain)
        .onDrop(of: [UTType.fileURL], isTargeted: $model.isHoveringDrop) { providers in
            guard let item = providers.first else { return false }
            item.loadItem(forTypeIdentifier: UTType.fileURL.identifier, options: nil) { data, _ in
                guard let urlData = data as? Data,
                      let url = URL(dataRepresentation: urlData, relativeTo: nil) else { return }
                var isDir: ObjCBool = false
                if FileManager.default.fileExists(atPath: url.path, isDirectory: &isDir), isDir.boolValue {
                    Task { @MainActor in
                        model.startBuild(installURL: url)
                    }
                }
            }
            return true
        }
    }

    private var destinationPickerRow: some View {
        HStack(spacing: 8) {
            Text("Output:")
                .font(.system(size: 11, weight: .medium))
                .foregroundColor(.white.opacity(0.8))
            Text(model.destinationAppPath)
                .font(.system(size: 11, design: .monospaced))
                .foregroundColor(.white.opacity(0.95))
                .lineLimit(1)
                .truncationMode(.middle)
            Spacer()
            Button("Change...") { model.chooseDestinationApp() }
                .buttonStyle(.plain)
                .font(.system(size: 11, weight: .semibold))
                .foregroundColor(euYellow)
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 6)
        .background(Color.black.opacity(0.18))
        .cornerRadius(4)
    }

    private var logScrollView: some View {
        VStack(alignment: .trailing, spacing: 6) {
            ScrollView {
                Text(model.logLines.joined(separator: "\n"))
                    .font(.system(size: 10, design: .monospaced))
                    .foregroundColor(.white.opacity(0.92))
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .textSelection(.enabled)
                    .padding(6)
            }
            .frame(height: 100)
            .background(Color.black.opacity(0.35))
            .cornerRadius(4)

            Button(action: { model.copyLogToClipboard() }) {
                HStack(spacing: 4) {
                    Image(systemName: model.copiedLog ? "checkmark" : "doc.on.doc")
                    Text(model.copiedLog ? "Copied!" : "Copy Log")
                }
                .font(.system(size: 11, weight: .semibold))
                .foregroundColor(euYellow)
            }
            .buttonStyle(.plain)
        }
    }

    private func statusCard<Content: View>(@ViewBuilder content: () -> Content) -> some View {
        VStack(spacing: 12, content: content)
            .padding(18)
            .frame(maxWidth: .infinity)
            .background(Color.white.opacity(0.14))
            .overlay(
                RoundedRectangle(cornerRadius: 6)
                    .stroke(Color.white.opacity(0.25), lineWidth: 1)
            )
            .cornerRadius(6)
    }

    private var footerView: some View {
        VStack(spacing: 2) {
            HStack(spacing: 0) {
                Text("Proudly made by Eurocondes - ")
                Button(action: {
                    if let url = URL(string: "https://github.com/eurocondes") {
                        NSWorkspace.shared.open(url)
                    }
                }) {
                    Text("GitHub").underline()
                }
                .buttonStyle(.plain)
                .help("https://github.com/eurocondes")
                Text(" - 2026 (v1.0.4)")
            }
            Text("No original game code or assets by PlayFirst, Inc. are included.")
            Button(action: { model.showLicense = true }) {
                Text("Distributed under Revista Gentes License Agreement")
                    .underline()
            }
            .buttonStyle(.plain)
        }
        .font(.system(size: 11.5, weight: .regular))
        .foregroundColor(.white.opacity(0.95))
        .multilineTextAlignment(.center)
    }
}

struct YellowActionButtonStyle: ButtonStyle {
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.system(size: 13, weight: .semibold))
            .foregroundColor(euBlue)
            .padding(.horizontal, 14)
            .padding(.vertical, 7)
            .background(euYellow.opacity(configuration.isPressed ? 0.8 : 1.0))
            .cornerRadius(5)
    }
}

struct OutlineActionButtonStyle: ButtonStyle {
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.system(size: 13, weight: .medium))
            .foregroundColor(.white)
            .padding(.horizontal, 14)
            .padding(.vertical, 7)
            .background(Color.white.opacity(configuration.isPressed ? 0.25 : 0.14))
            .overlay(RoundedRectangle(cornerRadius: 5).stroke(Color.white.opacity(0.5), lineWidth: 1))
            .cornerRadius(5)
    }
}

struct LicenseSheet: View {
    @Environment(\.dismiss) private var dismiss
    let text: String

    var body: some View {
        VStack(spacing: 12) {
            Text("Revista Gentes License Agreement")
                .font(.headline)
            ScrollView {
                Text(text)
                    .font(.system(size: 11.5, design: .monospaced))
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .padding(10)
            }
            .background(Color(nsColor: .textBackgroundColor))
            .cornerRadius(6)
            Button("Close") { dismiss() }
                .keyboardShortcut(.cancelAction)
        }
        .padding(16)
        .frame(width: 560, height: 460)
    }
}

@MainActor
final class AppDelegate: NSObject, NSApplicationDelegate {
    var window: NSWindow?

    func applicationDidFinishLaunching(_ notification: Notification) {
        NSApp.setActivationPolicy(.regular)
        let view = WizardView()
        let hosting = NSHostingController(rootView: view)
        let win = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 600, height: 610),
            styleMask: [.borderless, .miniaturizable],
            backing: .buffered,
            defer: false
        )
        win.isMovableByWindowBackground = true
        win.backgroundColor = NSColor(red: 0.0, green: 51.0 / 255.0, blue: 153.0 / 255.0, alpha: 1.0)
        win.hasShadow = true
        win.contentViewController = hosting
        win.center()
        win.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps: true)
        self.window = win
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
        true
    }
}

@main
struct EurocondesWizardApp {
    static func main() {
        let app = NSApplication.shared
        let delegate = AppDelegate()
        app.delegate = delegate
        app.run()
    }
}
