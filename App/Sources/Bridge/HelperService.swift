/// The app's helper service (App/HelperService/main.c), which starts the processes that parse
/// files, offline: the app holds the network, for WebKit, and a child inherits its parent's sandbox
/// (ADR 0023, X5).
enum HelperService {
    static let name = "com.aalok.geometryview.helpers"
    /// The importer, as the engine names one a service starts (Engine/ipc/helper_process.h).
    static let importer = "xpc:\(name)/geometryview-import"
}
