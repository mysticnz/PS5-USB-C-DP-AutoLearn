#pragma once

#include "core/file_descriptor.hpp"
#include "core/report.hpp"
#include "types.hpp"

#include <cstdint>
#include <optional>

namespace usbc::hardware { class DisplayHardware; }

namespace usbc::controller {

// Registers supported USB-PD identities and, when needed, asks an attached
// adapter to negotiate again. Display routing belongs to DisplayHardware.
class UsbCController {
public:
    UsbCController(Report& report, hardware::DisplayHardware& display)
        : report_(report), display_(display) {}

    [[nodiscard]] SetupResult configure(const SupportedDevices& devices);
    // Auto-learn trial: register a candidate list, force renegotiation, and
    // report whether a DisplayPort link started. Unlike configure(), an
    // already-training link is reset first so each trial is independent.
    [[nodiscard]] bool trial_link(const SupportedDevices& devices);
    // True once an adapter is attached (or already training), false on timeout.
    [[nodiscard]] bool wait_for_adapter(unsigned timeout_seconds);

private:
    struct PortState;
    struct PortSample;
    enum class Mode : uint8_t { DetectOnly = 3, Normal = 5 };
    enum class Observation { BeforeRegistration, AfterRegistration };

    [[nodiscard]] bool open_devices();
    [[nodiscard]] std::optional<Mode> read_mode() const;
    [[nodiscard]] std::optional<PortSample> read_sample() const;
    [[nodiscard]] int set_mode(Mode mode) const;
    [[nodiscard]] SetupResult prepare(const SupportedDevices& devices, bool force_reconnect = false);
    [[nodiscard]] SetupResult observe_port(PortState& initial, Observation phase);
    [[nodiscard]] SetupResult recheck_before_write(const PortState& initial);
    [[nodiscard]] SetupResult reconnect_adapter();
    [[nodiscard]] static SetupResult classify(const PortState& state, bool video_connected);
    void log_port(unsigned sample, const PortState& state, bool video_connected) const;

    Report& report_;
    hardware::DisplayHardware& display_;
    FileDescriptor controller_;
    FileDescriptor av_control_;
};

} // namespace usbc::controller