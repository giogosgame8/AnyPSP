#pragma once

#include "runtime/guest_registry.hpp"

namespace anypsp::prx {

/// The registry of a PSP as it is before anybody changes it, with the settings of this console.
GuestRegistry::Tree registry_contents();

} // namespace anypsp::prx
