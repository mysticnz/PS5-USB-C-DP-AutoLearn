#include "controller/usb_c_controller.hpp"

#include "hardware/ps5.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <new>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysctl.h>

namespace usbc::controller {
namespace {

using hardware::DisplayHardware;
using hardware::delay_ms;
using hardware::monotonic_ms;

struct PortList {
    uint8_t count;
    uint8_t reserved[3];
    uint8_t entries[4][4];
};

struct PortModeRequest {
    uint8_t port;
    uint8_t mode;
    uint8_t reserved[2];
};

struct ConnectionQuery {
    uint32_t port;
    uint32_t reserved;
    uint32_t* result;
};

constexpr auto GetPorts = _IOR(0xb9, 2, PortList);
constexpr auto SetPortMode = _IOW(0xb9, 14, PortModeRequest);
constexpr auto GetPortMode = _IOWR(0xb9, 15, PortModeRequest);
constexpr auto SetSupportedDevices = _IOW(0xb9, 23, SupportedDevices);
constexpr auto GetConnection = _IOWR(0x9a, 0x20, ConnectionQuery);
static_assert(GetPorts == 0x4014b902UL && SetPortMode == 0x8004b90eUL &&
              GetPortMode == 0xc004b90fUL && SetSupportedDevices == 0x8064b917UL &&
              GetConnection == 0xc0109a20UL);
static_assert(offsetof(PortModeRequest, mode) == 1);

constexpr unsigned SampleIntervalMs = 250;
constexpr unsigned InitialSamples = 5;
constexpr unsigned AfterRegistrationSamples = 16;
constexpr unsigned NormalModeSamples = 8;
constexpr int64_t InitialObservationLimitMs = 3000;
constexpr int64_t AfterRegistrationLimitMs = 6000;

bool known_controller(Report& report) {
    // Upstream pinned one exact EMC version (firmware 11.60). Log the actual
    // version and accept any readable one so newer firmware can be tested;
    // the remaining startup/port checks still gate every write.
    static constexpr const char* Fields[]{"major", "minor", "branch",
                                          "revision", "modify", "edition"};
    bool readable = true;
    for (const char* name : Fields) {
        char key[64];
        std::snprintf(key, sizeof key, "machdep.aeolia.emc.version.%s", name);
        uint32_t value = 0;
        size_t size = sizeof value;
        const bool ok = sysctlbyname(key, &value, &size, nullptr, 0) == 0 &&
                        size == sizeof value;
        report.write("emc_version_%s=%s%u\n", name, ok ? "" : "unreadable:", value);
        readable = readable && ok;
    }
    static_cast<void>(report.flush());
    return readable;
}

struct StartupHistory {
    bool error = false;
    bool version_found = false;
    int version = 0;
};

int hex_digit(char character) {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    return -1;
}

int hex_byte(std::string_view text) {
    const int high = hex_digit(text[0]);
    const int low = hex_digit(text[1]);
    return high < 0 || low < 0 ? -1 : high * 16 + low;
}

// Inspect only USB-C diagnostics. The kernel log is never copied into a report.
StartupHistory inspect_startup(std::string_view messages) {
    constexpr std::string_view VersionPrefix = "[USBC] GET_VERSION [OK] ";
    constexpr std::string_view VersionSuffix = " => USBC version(OK)";
    constexpr std::string_view VersionError = "[USBC][ERR] GET_VERSION [NG]";
    constexpr std::string_view ListError = "[USBC][ERR] SET_SUPPORTED_DEVICE_LIST [NG]";
    StartupHistory history;

    while (!messages.empty()) {
        const auto position = messages.find('[');
        if (position == std::string_view::npos) break;
        messages.remove_prefix(position);
        if (messages.starts_with(VersionError) || messages.starts_with(ListError)) {
            history.error = true;
        } else if (messages.starts_with(VersionPrefix)) {
            const auto version = messages.substr(VersionPrefix.size());
            const auto end = 5 + VersionSuffix.size();
            if (version.size() <= end || version[2] != '.' ||
                !version.substr(5).starts_with(VersionSuffix) ||
                (version[end] != '\r' && version[end] != '\n' && version[end] != '\0')) {
                history.error = true;
                break;
            }
            const int major = hex_byte(version);
            const int minor = hex_byte(version.substr(3));
            const int code = major * 256 + minor;
            if (major < 0 || minor < 0 || (history.version_found && history.version != code))
                history.error = true;
            history.version = code;
            history.version_found = true;
        }
        messages.remove_prefix(1);
    }
    return history;
}

bool startup_allows_configuration(Report& report) {
    size_t size = 0;
    constexpr size_t MaximumLogSize = 1024 * 1024;
    if (sysctlbyname("kern.msgbuf", nullptr, &size, nullptr, 0) != 0 ||
        size == 0 || size > MaximumLogSize) return false;

    const size_t capacity = size;
    std::unique_ptr<char[]> messages{new (std::nothrow) char[capacity]};
    if (!messages) return false;
    if (sysctlbyname("kern.msgbuf", messages.get(), &size, nullptr, 0) != 0 ||
        size == 0 || size > capacity) return false;

    const auto history = inspect_startup({messages.get(), size});
    report.write("service_version_logged=%d\n", history.version_found);
    // Boot messages roll off. An absent version leaves validation to the driver;
    // an explicit failure, conflicting version, or old service blocks writes.
    return !history.error && (!history.version_found || history.version >= 0x0103);
}

} // namespace

// Native front-port status. These are controller codes, not bools. The driver
// has separate codes for disconnected, attached, and negotiating states.
struct UsbCController::PortState {
    uint8_t port{};
    uint8_t connection{};
    uint8_t type{};
    uint8_t vconn{};
    uint8_t power{};
    uint8_t mux{};
    uint8_t orientation{};
    uint8_t alternate_mode{};
    uint8_t pin_assignment{};
    uint8_t hotplug_detect{};
    uint8_t reserved[2]{};

    bool operator==(const PortState&) const = default;
};

// One port observation: the controller state together with the AV receiver
// connection read from /dev/av_control.
struct UsbCController::PortSample {
    PortState state;
    bool video_connected;
};

bool UsbCController::open_devices() {
    controller_ = FileDescriptor{open("/dev/usbc", O_RDWR | O_NONBLOCK | O_NOFOLLOW)};
    if (!controller_.valid()) {
        report_.write("open_usbc_errno=%d\n", errno);
        return false;
    }
    av_control_ = FileDescriptor{open("/dev/av_control", O_RDONLY | O_NONBLOCK | O_NOFOLLOW)};
    struct stat attributes{};
    if (!av_control_.valid() || fstat(controller_.get(), &attributes) != 0 ||
        !S_ISCHR(attributes.st_mode) || (attributes.st_mode & 0777) != 0600) {
        report_.write("setup=unexpected_device\n");
        return false;
    }
    if (display_.current_route() != DisplayRoute::Hdmi || !display_.hdmi_ready()) {
        report_.write("setup=route_changed\n");
        return false;
    }

    constexpr PortList expected{.count = 1, .reserved = {}, .entries = {{0, 1, 0, 0}}};
    PortList ports{};
    if (ioctl(controller_.get(), GetPorts, &ports) != 0 ||
        std::memcmp(&ports, &expected, sizeof ports) != 0) {
        report_.write("port_error=layout\n");
        return false;
    }
    return true;
}

std::optional<UsbCController::Mode> UsbCController::read_mode() const {
    PortModeRequest request{};
    if (ioctl(controller_.get(), GetPortMode, &request) != 0 ||
        request.port != 0 || request.reserved[0] != 0 || request.reserved[1] != 0)
        return std::nullopt;
    return static_cast<Mode>(request.mode);
}

std::optional<UsbCController::PortSample> UsbCController::read_sample() const {
    PortState state{};
    constexpr auto GetState = _IOWR(0xb9, 13, PortState);
    static_assert(sizeof(PortState) == 12 && GetState == 0xc00cb90dUL);
    if (ioctl(controller_.get(), GetState, &state) != 0) return std::nullopt;

    uint32_t connection = UINT32_MAX;
    const ConnectionQuery query{1, 0, &connection};
    if (ioctl(av_control_.get(), GetConnection, &query) != 0 || connection > 1)
        return std::nullopt;
    return PortSample{state, connection == 1};
}

int UsbCController::set_mode(Mode mode) const {
    const PortModeRequest request{0, static_cast<uint8_t>(mode), {0, 0}};
    return ioctl(controller_.get(), SetPortMode, &request);
}

SetupResult UsbCController::classify(const PortState& state, bool video_connected) {
    if (state.port != 0 || state.reserved[0] != 0 || state.reserved[1] != 0)
        return SetupResult::Failed;
    if (video_connected || state.alternate_mode == 2) return SetupResult::LinkTraining;

    // Match the two observed stable profiles. Unknown or transitional profiles
    // must settle before registration or a software reconnect can be attempted.
    constexpr PortState empty{
        .port = 0, .connection = 1, .type = 0, .vconn = 1, .power = 1,
        .mux = 1, .orientation = 1, .alternate_mode = 1,
        .pin_assignment = 1, .hotplug_detect = 1, .reserved = {},
    };
    const PortState attached{
        .port = 0, .connection = 3, .type = 1, .vconn = 1, .power = 2,
        .mux = 2, .orientation = state.orientation, .alternate_mode = 1,
        .pin_assignment = 1, .hotplug_detect = 1, .reserved = {},
    };
    if (state == empty) return SetupResult::EmptyPort;
    if ((state.orientation == 1 || state.orientation == 2) && state == attached)
        return SetupResult::AdapterAttached;
    return SetupResult::Failed;
}

void UsbCController::log_port(unsigned sample, const PortState& state, bool video_connected) const {
    report_.write("sample=%u conn=%u type=%u vconn=%u power=%u mux=%u orientation=%u "
                  "alt=%u pin=%u hpd=%u av=%d\n", sample, state.connection, state.type,
                  state.vconn, state.power, state.mux, state.orientation,
                  state.alternate_mode, state.pin_assignment, state.hotplug_detect, video_connected);
}

SetupResult UsbCController::observe_port(PortState& initial, Observation phase) {
    const bool after_registration = phase == Observation::AfterRegistration;
    const unsigned samples = after_registration ? AfterRegistrationSamples : InitialSamples;
    const int64_t limit = after_registration ? AfterRegistrationLimitMs : InitialObservationLimitMs;
    const int64_t start = monotonic_ms();
    if (start < 0) return SetupResult::Failed;

    int64_t first_sample = -1;
    int64_t last_sample = start;
    SetupResult result = SetupResult::Failed;
    for (unsigned sample = 0; sample < samples; ++sample) {
        if ((sample > 0 || after_registration) && !delay_ms(SampleIntervalMs))
            return SetupResult::Failed;

        const auto mode = read_mode();
        if (!mode) {
            report_.write("port_error=mode_read_failed\n");
            return SetupResult::Failed;
        }
        if (*mode != Mode::Normal) {
            report_.write("port_error=not_normal_mode\n");
            return SetupResult::Failed;
        }

        const auto reading = read_sample();
        if (!reading) {
            report_.write("port_error=state_read_failed\n");
            return SetupResult::Failed;
        }

        result = classify(reading->state, reading->video_connected);
        if (!after_registration && sample == 0) initial = reading->state;
        const bool changed = reading->state != initial;
        if (!after_registration || sample == 0 || sample == samples - 1 || changed || reading->video_connected)
            log_port(sample + (after_registration ? InitialSamples + 1 : 1),
                     reading->state, reading->video_connected);
        if (result == SetupResult::LinkTraining) return result;
        if (changed || result == SetupResult::Failed) {
            report_.write("port_error=changed_or_unknown\n");
            return SetupResult::Failed;
        }

        const int64_t now = monotonic_ms();
        if (now < last_sample || now - start > limit) return SetupResult::Failed;
        if (sample == 0) first_sample = now;
        last_sample = now;
    }
    return last_sample - first_sample >= 1000 ? result : SetupResult::Failed;
}

SetupResult UsbCController::recheck_before_write(const PortState& initial) {
    // Reporting and VideoOut can be slow. Read the port again after those calls.
    if (!report_.flush()) return SetupResult::Failed;
    if (display_.current_route() != DisplayRoute::Hdmi) {
        report_.write("port_error=hdmi_not_selected\n");
        return SetupResult::Failed;
    }
    if (!display_.hdmi_ready()) {
        report_.write("port_error=hdmi_baseline_changed\n");
        return SetupResult::Failed;
    }
    const auto mode = read_mode();
    if (!mode) {
        report_.write("port_error=mode_read_failed\n");
        return SetupResult::Failed;
    }
    if (*mode != Mode::Normal) {
        report_.write("port_error=not_normal_mode\n");
        return SetupResult::Failed;
    }
    const auto reading = read_sample();
    if (!reading) {
        report_.write("port_error=state_read_failed\n");
        return SetupResult::Failed;
    }
    const auto result = classify(reading->state, reading->video_connected);
    if (result == SetupResult::LinkTraining) return result;
    if (reading->state != initial) {
        report_.write("port_error=attachment_changed\n");
        return SetupResult::Failed;
    }
    return result;
}

SetupResult UsbCController::reconnect_adapter() {
    // Even an unsuccessful ioctl may reach the controller. Always request normal
    // mode before reporting or returning; only that recovery request is retried.
    const int detect = set_mode(Mode::DetectOnly);
    const int detect_error = detect != 0 ? errno : 0;
    const bool waited = detect == 0 && delay_ms(1000);
    int normal = set_mode(Mode::Normal);
    const int normal_error = normal != 0 ? errno : 0;
    bool retried = normal != 0;
    if (retried) {
        (void)delay_ms(SampleIntervalMs);
        normal = set_mode(Mode::Normal);
    }

    unsigned last_mode = 0;
    bool verified = false;
    for (unsigned sample = 0; sample < NormalModeSamples; ++sample) {
        (void)delay_ms(SampleIntervalMs);
        const auto observed = read_mode();
        if (!observed) continue;
        last_mode = static_cast<unsigned>(*observed);
        if (*observed == Mode::Normal) {
            verified = true;
            break;
        }
        if (*observed == Mode::DetectOnly && sample >= 3 && sample < NormalModeSamples - 1 && !retried) {
            retried = true;
            normal = set_mode(Mode::Normal);
        }
    }
    report_.write("request=detect mode=3 rc=%d errno=%d waited=%d\n", detect, detect_error, waited);
    report_.write("request=normal mode=5 rc=%d first_errno=%d retried=%d\n", normal, normal_error, retried);
    report_.write("verified_normal=%d last_mode=%u\n", verified, last_mode);
    if (!verified) return SetupResult::NormalModeUnconfirmed;
    return detect != 0 || normal != 0 || !waited ? SetupResult::Failed : SetupResult::AdapterAttached;
}

SetupResult UsbCController::prepare(const SupportedDevices& devices, bool force_reconnect) {
    PortState initial{};
    auto result = observe_port(initial, Observation::BeforeRegistration);
    if (force_reconnect && result == SetupResult::LinkTraining) {
        // Drop the existing link so this trial's list is what gets negotiated.
        if (reconnect_adapter() != SetupResult::AdapterAttached)
            return SetupResult::Failed;
        result = observe_port(initial, Observation::BeforeRegistration);
    }
    if (result == SetupResult::LinkTraining) report_.write("setup=link_starting no_write=1\n");
    if (result != SetupResult::AdapterAttached && result != SetupResult::EmptyPort) return result;
    report_.write("setup=%s\n", result == SetupResult::EmptyPort ? "empty" : "attached");

    const auto checked = recheck_before_write(initial);
    if (checked != result) return checked;
    SupportedDevices request = devices;
    const int status = ioctl(controller_.get(), SetSupportedDevices, &request);
    const int error = status != 0 ? errno : 0;
    report_.write("list_request=%d errno=%d readback=unavailable\n", status, error);
    if (status != 0) return SetupResult::Failed;

    // Give registration four seconds to start negotiation itself. A new or
    // training link must be left alone rather than interrupted by a mode cycle.
    if (result == SetupResult::AdapterAttached)
        result = observe_port(initial, Observation::AfterRegistration);
    if (result != SetupResult::AdapterAttached) return result;
    result = recheck_before_write(initial);
    return result == SetupResult::AdapterAttached ? reconnect_adapter() : result;
}

SetupResult UsbCController::configure(const SupportedDevices& devices) {
    if (!known_controller(report_)) {
        report_.write("setup=unsupported_controller\n");
        return SetupResult::Failed;
    }
    if (!startup_allows_configuration(report_)) {
        report_.write("setup=history_unavailable_or_unsafe\n");
        return SetupResult::Failed;
    }
    auto result = open_devices() ? prepare(devices) : SetupResult::Failed;
    const bool av_closed = av_control_.close();
    const bool controller_closed = controller_.close();
    if ((!av_closed || !controller_closed) && result != SetupResult::NormalModeUnconfirmed)
        result = SetupResult::Failed;
    return result;
}

bool UsbCController::trial_link(const SupportedDevices& devices) {
    if (!known_controller(report_) || !startup_allows_configuration(report_)) return false;
    bool linked = false;
    if (open_devices()) {
        // Register this trial's list first, then force renegotiation, so the
        // observed link can only be credited to this list. prepare() cannot
        // be reused here: it leaves an already-training link untouched.
        SupportedDevices request = devices;
        const int status = ioctl(controller_.get(), SetSupportedDevices, &request);
        report_.write("trial_list_request=%d errno=%d\n", status, status != 0 ? errno : 0);
        if (status == 0 && reconnect_adapter() == SetupResult::AdapterAttached) {
            for (unsigned sample = 0; sample < 32 && !linked; ++sample) {
                if (!delay_ms(250)) break;
                Receiver receiver{};
                const auto link = display_.read_receiver(receiver);
                linked = link == LinkState::Training ||
                         (link == LinkState::Ready && receiver.valid());
                const auto reading = read_sample();
                if (reading && reading->state.alternate_mode == 2) linked = true;
            }
        }
    }
    static_cast<void>(av_control_.close());
    static_cast<void>(controller_.close());
    report_.write("trial_linked=%d\n", linked);
    static_cast<void>(report_.flush());
    return linked;
}

bool UsbCController::wait_for_adapter(unsigned timeout_seconds) {
    bool attached = false;
    if (open_devices()) {
        const int64_t started = monotonic_ms();
        while (started >= 0 && monotonic_ms() - started <
                                   static_cast<int64_t>(timeout_seconds) * 1000) {
            const auto reading = read_sample();
            if (reading) {
                const auto result = classify(reading->state, reading->video_connected);
                if (result == SetupResult::AdapterAttached ||
                    result == SetupResult::LinkTraining) {
                    attached = true;
                    break;
                }
            }
            if (!delay_ms(500)) break;
        }
    }
    static_cast<void>(av_control_.close());
    static_cast<void>(controller_.close());
    report_.write("wait_for_adapter=%d\n", attached);
    static_cast<void>(report_.flush());
    return attached;
}

} // namespace usbc::controller
