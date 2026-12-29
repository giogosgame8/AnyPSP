#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace anypsp {
struct CpuContext;
namespace nid {
class NidRegistry;
}
} // namespace anypsp

namespace anypsp::prx::inet {

/// Between sceNetInit and sceNetTerm.
bool net_initialized();

/// Ends the socket call that a thread waits in.
void abort_thread(CpuContext* ctx, uint32_t thread);
/// Forgets the thread's last error, or that of all threads.
void forget_thread(uint32_t thread);
void forget_all_threads();
/// The console's address in the computer's network, or 0 when it leaves it.
void set_own_address(CpuContext* ctx, uint32_t ip);

// ---- For other libraries of the console. A result below 0 is an error number with a minus:
// -kWouldBlock when the time is over, -kInterrupted after abort_stream.

int32_t open_stream();
int32_t connect_stream(CpuContext* ctx, int32_t socket, uint32_t ip, uint16_t port, uint64_t timeout_us);
/// Sends all of the data.
int32_t send_stream(CpuContext* ctx, int32_t socket, std::span<const uint8_t> data, uint64_t timeout_us);
/// Waits for some data. None means that the other side has ended.
int32_t receive_stream(CpuContext* ctx, int32_t socket, uint32_t size, uint64_t timeout_us, std::vector<uint8_t>& data);
void abort_stream(CpuContext* ctx, int32_t socket);
void close_stream(CpuContext* ctx, int32_t socket);
/// The address of a name, or an error of sceNetResolver. Looks at `stopped` from time to time.
uint32_t find_address(CpuContext* ctx, const std::string& name, uint64_t timeout_us, const std::function<bool()>& stopped,
                      uint32_t& ip);

// ---- The access point (apctl.cpp)

constexpr uint32_t kRadioInUse = 0x80410d01u; // by the other kind of network

/// Whether there are settings for a connection with this number.
bool profile_exists(int32_t profile);
bool access_initialized();
/// Starts to connect and returns 0, or an error.
uint32_t access_connect(CpuContext* ctx, int32_t profile);
bool access_connected();
/// Neither connected nor about to do anything.
bool access_idle();
/// Connected, or on the way to it.
bool access_in_use();
std::string address_text(uint32_t ip);

void register_inet(nid::NidRegistry& reg);
void register_apctl(nid::NidRegistry& reg);
void register_resolver(nid::NidRegistry& reg);

} // namespace anypsp::prx::inet
