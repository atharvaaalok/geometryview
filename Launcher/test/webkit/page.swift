// Loads a page in WebKit (a WKWebView, as Safari and the iPhone shell run the viewer), runs a
// script once it has loaded, and prints what the script leaves in `window.__result`, as JSON.
// Built and run by webkit.test.mjs: `page <url> <script file> [seconds]`.

import AppKit
import WebKit

let arguments = CommandLine.arguments
guard arguments.count >= 3, let url = URL(string: arguments[1]),
    let script = try? String(contentsOfFile: arguments[2], encoding: .utf8)
else {
    FileHandle.standardError.write(Data("page <url> <script file> [seconds]\n".utf8))
    exit(2)
}
let seconds = arguments.count > 3 ? Double(arguments[3]) ?? 60 : 60

let app = NSApplication.shared
app.setActivationPolicy(.prohibited)
let configuration = WKWebViewConfiguration()
configuration.websiteDataStore = .nonPersistent()
let view = WKWebView(frame: NSRect(x: 0, y: 0, width: 1200, height: 800), configuration: configuration)
let window = NSWindow(contentRect: view.frame, styleMask: [.borderless], backing: .buffered, defer: false)
window.contentView = view

final class Loaded: NSObject, WKNavigationDelegate {
    let script: String
    let seconds: Double

    init(script: String, seconds: Double) {
        self.script = script
        self.seconds = seconds
    }

    func webView(_ webView: WKWebView, didFinish navigation: WKNavigation!) {
        webView.evaluateJavaScript(script + ";0") { _, error in
            if let error {
                print(#"{"error": "the script: \#(error.localizedDescription)"}"#)
                exit(1)
            }
        }
        poll(Date().addingTimeInterval(seconds))
    }

    func webView(_ webView: WKWebView, didFailProvisionalNavigation navigation: WKNavigation!, withError error: Error) {
        print(#"{"error": "the page: \#(error.localizedDescription)"}"#)
        exit(1)
    }

    func poll(_ end: Date) {
        view.evaluateJavaScript("JSON.stringify(window.__result ?? null)") { value, _ in
            let text = value as? String ?? "null"
            if text != "null" {
                print(text)
                exit(0)
            }
            if Date() > end {
                print(#"{"error": "no result in time"}"#)
                exit(1)
            }
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.1) { self.poll(end) }
        }
    }
}

let loaded = Loaded(script: script, seconds: seconds)
view.navigationDelegate = loaded
view.load(URLRequest(url: url))
app.run()
