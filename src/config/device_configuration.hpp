#pragma once

#include "core/report.hpp"
#include "types.hpp"

#include <optional>
#include <string_view>

namespace usbc::config {

class DeviceConfiguration {
public:
    // An absent path selects the built-in adapter. An existing configuration
    // replaces that adapter, while retaining the controller reference entries.
    // On failure, devices is unchanged and the report explains the problem.
    static bool load(Report& report, std::optional<std::string_view> path,
                     SupportedDevices& devices);
    // Reference entries only, for auto-learn trials that add their own entries.
    static SupportedDevices reference_devices();
};

} // namespace usbc::config