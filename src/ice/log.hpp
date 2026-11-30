#pragma once
#include "../util/logger.hpp"

namespace p2p {
// shared by all p2p modules
// set p2p::logger.loglevel to control verbosity
inline auto logger = Logger("p2p");
} // namespace p2p
