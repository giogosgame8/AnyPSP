#pragma once

#include <cstdint>

namespace anypsp {
struct CpuContext;
namespace nid {
class NidRegistry;
}
} // namespace anypsp

namespace anypsp::prx::inet {

/// Ends the socket call that a thread waits in.
void abort_thread(CpuContext* ctx, uint32_t thread);
/// Forgets the thread's last error, or that of all threads.
void forget_thread(uint32_t thread);
void forget_all_threads();

void register_inet(nid::NidRegistry& reg);

} // namespace anypsp::prx::inet
