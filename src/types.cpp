#include "types.hpp"

#include <algorithm>
#include <iterator>

namespace usbc {

bool Receiver::valid() const {
    constexpr uint8_t edid_header[] = {0, 255, 255, 255, 255, 255, 255, 0};
    if (!std::equal(std::begin(edid_header), std::end(edid_header), edid)) return false;

    unsigned checksum = 0;
    for (const auto byte : edid) checksum += byte;
    if (checksum % 256 != 0) return false;

    if (lanes != 1 && lanes != 2 && lanes != 4) return false;

    // Native link-rate codes: RBR, HBR, HBR2 and HBR3 respectively.
    return rate == 6 || rate == 10 || rate == 20 || rate == 30;
}

bool Receiver::operator==(const Receiver& other) const {
    return lanes == other.lanes && rate == other.rate &&
           std::equal(std::begin(edid), std::end(edid), std::begin(other.edid));
}

} // namespace usbc
