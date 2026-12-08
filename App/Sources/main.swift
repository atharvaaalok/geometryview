import AppKit
import GeometryViewEngine

// --navigation-check runs the back-and-forward cases it is given and exits, with no window.
if NavigationCheck.isRequested {
    exit(NavigationCheck.run())
}
// --beside-check runs the cases for the layers beside a model, as the web viewer finds them.
if BesideCheck.isRequested {
    exit(BesideCheck.run())
}
// --focus-step-check runs the cases for stepping the focus, as the engine and the web viewer step.
if FocusStepCheck.isRequested {
    exit(FocusStepCheck.run())
}

MainActor.assumeIsolated {
    geo_trace_memory("main")
    // A check or picture run leaves the person's settings as it found them.
    Automation.keepSettings()
    let application = NSApplication.shared
    let delegate = AppDelegate()
    application.delegate = delegate
    application.setActivationPolicy(.regular)
    withExtendedLifetime(delegate) {
        application.run()
    }
}
