#include "display/display_session.hpp"

#include "config/device_configuration.hpp"
#include "controller/usb_c_controller.hpp"
#include "hardware/ps5.hpp"

#include <cstdio>
#include <fcntl.h>
#include <unistd.h>

namespace usbc::display {
namespace {

using controller::UsbCController;
using hardware::delay_ms;
using hardware::monotonic_ms;
using hardware::notify;
using hardware::DisplayHardware;

constexpr unsigned AttachTimeoutSeconds = 180;
constexpr unsigned ConnectedTimeoutSeconds = 30;
constexpr unsigned TrainingTimeoutSeconds = 10;
constexpr unsigned ReceiverPollMs = 500;
constexpr unsigned MonitorPollMs = 1000;

} // namespace

bool DisplaySession::stop(const char* reason) {
    report_.write("stop=%s\n", reason);
    static_cast<void>(report_.flush());
    return false;
}


// Auto-learn: the PS5 cannot read the adapter's USB-PD identity, but the
// controller accepts a whole product range per vendor. Probe candidate
// vendor IDs in batches of five, binary-search a batch that starts a
// DisplayPort link, then save VID:0000-ffff as the config. Candidate list
// follows ps5-linux probe_vendors plus common dock/display vendors.
bool DisplaySession::learn_adapter() {
    // XR glasses first, then PD/hub/display controller chips, then brands
    // that ship docks and adapters under their own vendor ID.
    static constexpr uint16_t Candidates[] = {
        0x35ca, 0x3318, 0x1bbb, 0x3941, 0x04d2, 0x0b05,
        0x2109, 0x0bda, 0x04b4, 0x0451, 0x048d, 0x0424,
        0x1fc9, 0x1f29, 0x17e9, 0x0b95, 0x1a40, 0x0c45,
        0x04f2, 0x0cf3, 0x343c, 0x32ac, 0x2b89, 0x2188,
        0x057e, 0x05ac, 0x413c, 0x17ef, 0x03f0, 0x5986,
        0x8087, 0x8086, 0x0471, 0x04e8, 0x1004, 0x18d1,
        0x2717, 0x12d1, 0x22b8, 0x0fce, 0x2a70, 0x0bb4,
        0x19d2, 0x2e8a, 0x1d6b, 0x046d, 0x1532, 0x1038,
        0x1b1c, 0x0951, 0x0781, 0x152d, 0x174c, 0x1b73,
        0x2c7c, 0x0403, 0x10c4, 0x067b, 0x1a86, 0x303a,
        0x239a, 0x16c0, 0x03eb, 0x0483, 0x1eaf, 0x2f04,
        0x04d8, 0x06cb, 0x27c6, 0x0a5c,
    };
    constexpr unsigned BatchSize = 5;
    constexpr unsigned Count = sizeof(Candidates) / sizeof(Candidates[0]);
    notify("Connect the USB-C display adapter now. Keep HDMI connected.");
    if (!controller_.wait_for_adapter(AttachTimeoutSeconds)) {
        report_.write("learn=no_adapter_attached\n");
        notify("No USB-C adapter seen. Plug it in and run again.");
        return false;
    }
    notify("Adapter seen. Auto-learning, this can take a minute.");
    report_.write("learn=candidates count=%u\n", Count);

    auto trial = [&](unsigned start, unsigned count) {
        auto devices = config::DeviceConfiguration::reference_devices();
        for (unsigned i = 0; i < count; ++i) {
            devices.entries[devices.count++] = {Candidates[start + i], 0, 0xffff, 0, 0};
            report_.write("learn_trial_vendor=%04x\n", Candidates[start + i]);
        }
        static_cast<void>(report_.flush());
        return controller_.trial_link(devices);
    };

    for (unsigned start = 0; start < Count; start += BatchSize) {
        unsigned count = Count - start < BatchSize ? Count - start : BatchSize;
        if (!trial(start, count)) continue;
        while (count > 1) {
            const unsigned half = count / 2;
            if (trial(start, half)) {
                count = half;
            } else {
                start += half;
                count -= half;
            }
        }
        const uint16_t vendor = Candidates[start];
        report_.write("learned_vendor=%04x\n", vendor);
        char text[128];
        const int length = std::snprintf(
            text, sizeof text,
            "# Auto-learned by ps5-usbc-dp learn mode.\n%04x:0000-ffff\n", vendor);
        const int fd = open("/data/ps5-usbc-dp.conf", O_CREAT | O_WRONLY | O_TRUNC, 0600);
        bool saved = fd >= 0 && length > 0 &&
                     write(fd, text, static_cast<size_t>(length)) == length;
        if (fd >= 0) saved = close(fd) == 0 && saved;
        report_.write("learn_config_saved=%d\n", saved);
        static_cast<void>(report_.flush());
        char message[128];
        std::snprintf(message, sizeof message,
                      "Adapter vendor %04x learned%s.", vendor,
                      saved ? " and saved" : " (config save failed)");
        notify(message);
        return true;
    }
    report_.write("learn=none_matched\n");
    notify("Auto-learn found no matching adapter vendor. Check the report.");
    return false;
}

bool DisplaySession::run(std::optional<std::string_view> configuration_path) {
    const auto route = display_.current_route();
    Receiver receiver{};

    // A second run can adopt an existing link without disturbing negotiation.
    if (route == DisplayRoute::UsbC) return monitor_usb();
    if (route != DisplayRoute::Hdmi || !display_.hdmi_ready())
        return stop("unknown_hdmi_baseline");

    const auto link = display_.read_receiver(receiver);
    if (link == LinkState::Error) return stop("receiver_read_failed");
    unsigned timeout_seconds = TrainingTimeoutSeconds;

    // Registration is needed only without a link. An in-progress negotiation
    // gets time to finish before we consider the attempt unsuccessful.
    if (link == LinkState::Disconnected) {
        if (!configuration_path) {
            if (!learn_adapter()) return stop("learn_failed");
            timeout_seconds = ConnectedTimeoutSeconds;
        } else {
        SupportedDevices devices{};
        if (!config::DeviceConfiguration::load(report_, configuration_path, devices))
            return stop("invalid_configuration");
        report_.write("configured_devices=%u\n", devices.count);
        if (!report_.flush()) return stop("report_write_failed");

        switch (controller_.configure(devices)) {
            case SetupResult::Failed:
                return stop("controller_setup_failed");
            case SetupResult::NormalModeUnconfirmed:
                notify("USB-C normal mode unconfirmed. Check the payload report.");
                return stop("normal_mode_unconfirmed");
            case SetupResult::EmptyPort:
                timeout_seconds = AttachTimeoutSeconds;
                notify("Connect the USB-C display adapter now.");
                break;
            case SetupResult::AdapterAttached:
                timeout_seconds = ConnectedTimeoutSeconds;
                notify("Keep the USB-C adapter connected. Waiting for DisplayPort.");
                break;
            case SetupResult::LinkTraining:
                timeout_seconds = ConnectedTimeoutSeconds;
                break;
        }
        }
    }

    if (!wait_for_receiver(receiver, timeout_seconds)) return false;
    report_.write("display=valid lanes=%u rate_code=%u\n", receiver.lanes, receiver.rate);
    if (!delay_ms(ReceiverPollMs)) return stop("receiver_wait_failed");
    return activate_usb(receiver);
}

bool DisplaySession::wait_for_receiver(Receiver& receiver, unsigned timeout_seconds) {
    report_.write("waiting_for_display timeout_seconds=%u\n", timeout_seconds);
    if (!report_.flush()) return stop("report_write_failed");
    const auto started = monotonic_ms();
    if (started < 0) return stop("clock_read_failed");
    auto previous = started;

    for (;;) {
        const auto link = display_.read_receiver(receiver);
        if (link == LinkState::Error) return stop("receiver_read_failed");
        if (link == LinkState::Ready && receiver.valid()) return true;

        const auto now = monotonic_ms();
        if (now < previous) return stop("clock_read_failed");
        if (now - started >= static_cast<int64_t>(timeout_seconds) * 1000)
            return stop("display_timeout");
        previous = now;
        if (!delay_ms(ReceiverPollMs)) return stop("receiver_wait_failed");
    }
}

bool DisplaySession::receiver_matches(const Receiver& expected) {
    Receiver current{};
    return display_.read_receiver(current) == LinkState::Ready &&
           current.valid() && current == expected;
}

bool DisplaySession::wait_for_route(DisplayRoute expected) {
    unsigned matching_samples = 0;
    for (unsigned sample = 0; sample < 6; ++sample) {
        if (!delay_ms(500)) return false;
        const auto route = display_.current_route();
        matching_samples = route == expected ? matching_samples + 1 : 0;
        if (matching_samples == 2) return true;
    }
    return false;
}

bool DisplaySession::activate_usb(const Receiver& receiver) {
    if (!receiver_matches(receiver)) return stop("receiver_changed_before_switch");
    if (display_.current_route() != DisplayRoute::Hdmi || !display_.hdmi_ready())
        return stop("hdmi_baseline_changed");
    if (!report_.flush()) return stop("report_write_failed");

    const int result = display_.select_route(DisplayRoute::UsbC);
    report_.write("request=usb_c result=0x%08x\n", static_cast<unsigned>(result));
    // Trust the observed route even if the request reported an error. The
    // monitor allows the link to retrain after the output transition.
    if (wait_for_route(DisplayRoute::UsbC)) return monitor_usb();

    // Even a failed request may have changed the route. Always recover once a
    // USB-C selection has been attempted, regardless of its return code.
    restore_hdmi();
    return stop("usb_c_selection_failed");
}

bool DisplaySession::monitor_usb() {
    report_.write("state=monitoring_usb_c\n");
    static_cast<void>(report_.flush());
    notify("USB-C selected. Monitoring the display link.");

    constexpr unsigned UnreadySampleLimit = TrainingTimeoutSeconds * 1000 / MonitorPollMs;
    unsigned unready_samples = 0;
    for (;;) {
        if (!delay_ms(MonitorPollMs)) return stop("monitor_wait_failed");
        if (display_.current_route() == DisplayRoute::Hdmi) {
            report_.write("monitor=finished reason=hdmi_already_selected\n");
            return true;
        }

        Receiver current{};
        const auto link = display_.read_receiver(current);
        if (link == LinkState::Disconnected) {
            report_.write("recovery_reason=usb_c_disconnected\n");
            break;
        }
        if (link == LinkState::Ready && current.valid()) {
            // A new EDID, lane count or link rate is fine while the link works.
            unready_samples = 0;
            continue;
        }

        // Display-mode changes can briefly interrupt training or readback.
        // Recover only if the link fails to become usable within this window.
        if (++unready_samples >= UnreadySampleLimit) {
            report_.write("recovery_reason=usb_c_link_failed\n");
            break;
        }
    }
    return restore_hdmi();
}

bool DisplaySession::restore_hdmi() {
    const int result = display_.select_route(DisplayRoute::Hdmi);
    // Read back even after a failed call: hardware state is more useful than
    // the acknowledgement when deciding whether recovery actually completed.
    const bool restored = wait_for_route(DisplayRoute::Hdmi);
    report_.write("request=hdmi result=0x%08x recovery=%s\n",
                  static_cast<unsigned>(result), restored ? "verified" : "unconfirmed");
    static_cast<void>(report_.flush());
    notify(restored ? "HDMI selected." : "HDMI recovery unconfirmed. Check the payload report.");
    return restored;
}

} // namespace usbc::display