#pragma once

#include "core/report.hpp"
#include "types.hpp"

#include <optional>
#include <string_view>

namespace usbc::controller { class UsbCController; }
namespace usbc::hardware { class DisplayHardware; }

namespace usbc::display {

// One session owns the output transition and keeps USB-C selected while healthy.
// Controller configuration and native device requests live in separate classes.
class DisplaySession {
public:
    DisplaySession(Report& report, hardware::DisplayHardware& display,
                   controller::UsbCController& usb_c)
        : report_(report), display_(display), controller_(usb_c) {}

    [[nodiscard]] bool run(std::optional<std::string_view> configuration_path);

private:
    bool stop(const char* reason);
    bool learn_adapter();
    bool wait_for_receiver(Receiver& receiver, unsigned timeout_seconds);
    bool receiver_matches(const Receiver& expected);
    bool wait_for_route(DisplayRoute expected);
    bool activate_usb(const Receiver& receiver);
    bool monitor_usb();
    bool restore_hdmi();

    Report& report_;
    hardware::DisplayHardware& display_;
    controller::UsbCController& controller_;
};

} // namespace usbc::display