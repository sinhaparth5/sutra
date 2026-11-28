#pragma once

#include <string>

namespace sutra {

// RFC 9562 UUIDv7, lowercase canonical form. Monotonic within the process: a 12-bit counter in
// rand_a orders IDs minted in the same millisecond, so string order == creation order.
std::string uuid_v7();

}  // namespace sutra
