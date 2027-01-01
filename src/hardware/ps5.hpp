#pragma once

#include "types.hpp"

#include <cstdint>

namespace usbc::hardware {

// A successful native request is verified separately through current_route().
// Neither request nor readback proves the monitor is showing a picture.
class DisplayHardware {
public:
    [[nodiscard]] DisplayRoute current_route() const;
    [[nodiscard]] bool hdmi_ready() const;
    [[nodiscard]] int select_route(DisplayRoute route) const;
    [[nodiscard]] LinkState read_receiver(Receiver& receiver) const;
};

[[nodiscard]] bool delay_ms(unsigned milliseconds);
[[nodiscard]] int64_t monotonic_ms();
void notify(const char* message);

} // namespace usbc::hardware