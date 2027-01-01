#include "config/device_configuration.hpp"
#include "controller/usb_c_controller.hpp"
#include "core/instance_lock.hpp"
#include "core/report.hpp"
#include "display/display_session.hpp"
#include "hardware/ps5.hpp"

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <optional>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

namespace {

constexpr char ConfigurationPath[] = "/data/ps5-usbc-dp.conf";
constexpr char LockPath[] = "/data/ps5-usbc-dp.lock";
constexpr char ReportPath[] = "/data/ps5-usbc-dp.log";

} // namespace

int main() {
    // Lock before the report: with a fixed report path a second instance
    // would otherwise truncate the running instance's report.
    usbc::InstanceLock lock(LockPath);
    if (!lock.acquired()) {
        char message[128];
        std::snprintf(message, sizeof(message),
                      "USB-C display is already running or its lock is unavailable (errno=%d).", errno);
        usbc::hardware::notify(message);
        return EXIT_FAILURE;
    }

    // One report, replaced each run: the file always holds the latest run.
    const int descriptor = open(ReportPath, O_CREAT | O_WRONLY | O_TRUNC | O_NOFOLLOW, 0600);
    if (descriptor < 0) {
        usbc::hardware::notify("Cannot create the USB-C display report in /data.");
        return EXIT_FAILURE;
    }
    FILE* stream = fdopen(descriptor, "w");
    if (!stream) {
        close(descriptor);
        usbc::hardware::notify("Cannot open the USB-C display report.");
        return EXIT_FAILURE;
    }
    usbc::Report report(stream);
    report.write("payload=ps5-usbc-dp report=%s\n", ReportPath);

    // Only a genuinely absent config selects the built-in adapter. An existing
    // but unreadable file must reach the parser and fail instead of being ignored.
    struct stat configuration_status{};
    const bool config_absent = lstat(ConfigurationPath, &configuration_status) != 0 && errno == ENOENT;

    usbc::hardware::DisplayHardware display;
    usbc::controller::UsbCController controller(report, display);
    usbc::display::DisplaySession session(report, display, controller);
    const bool completed =
        session.run(config_absent ? std::nullopt : std::optional<std::string_view>{ConfigurationPath});

    const bool unlocked = lock.release();
    report.write("complete=%d lock_released=%d\n", completed, unlocked);
    const bool report_saved = report.close();
    if (!completed || !unlocked || !report_saved) {
        usbc::hardware::notify("USB-C display stopped. Check /data/ps5-usbc-dp.log.");
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}