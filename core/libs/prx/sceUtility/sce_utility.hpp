#pragma once

#include <string>

namespace anypsp::prx {

/// Text that the on-screen keyboard returns when there is no window to type it in.
void set_osk_text(const std::string& text);

/// Without a window, dialogs confirm themselves. This includes questions about deleting saves only
/// when it is set here.
void set_confirm_deletes(bool confirm);

} // namespace anypsp::prx
