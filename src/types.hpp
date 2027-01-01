#pragma once

#include <cstddef>
#include <cstdint>

namespace usbc {

enum class DisplayRoute { Unknown, Hdmi, UsbC };
enum class LinkState { Error, Disconnected, Training, Ready };

enum class SetupResult {
    Failed,
    EmptyPort,
    AdapterAttached,
    LinkTraining,
    NormalModeUnconfirmed,
};

struct Receiver {
    uint8_t edid[128]{};
    uint32_t lanes{};
    uint32_t rate{};

    bool valid() const;
    bool operator==(const Receiver& other) const;
};

// Native supported-device request. Keep the reserved fields zero: the driver
// translates these entries into the controller's wire format.
struct SupportedDevice {
    uint16_t vendor_id;
    uint16_t product_min;
    uint16_t product_max;
    uint16_t reserved;
    uint32_t flags;
};

struct SupportedDevices {
    uint8_t port{};
    uint8_t count{};
    uint8_t reserved[2]{};
    SupportedDevice entries[8]{};
};

static_assert(sizeof(SupportedDevice) == 12);
static_assert(offsetof(SupportedDevice, flags) == 8);
static_assert(offsetof(SupportedDevices, entries) == 4);
static_assert(sizeof(SupportedDevices) == 100);

} // namespace usbc
