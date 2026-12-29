#pragma once

namespace anypsp::prx {

/// Says whether there is a disc in the drive. There is one until this is called: games always have theirs.
void set_disc_in_drive(bool present);

} // namespace anypsp::prx
