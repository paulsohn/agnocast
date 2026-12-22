#include "rmw_agnocast.hpp"

#include <rcutils/strdup.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <thread>

namespace
{
void require(bool ok, const char * message)
{
  if (!ok) {
    std::cerr << message << ": " << rmw_get_error_string().str << std::endl;
    std::_Exit(1);
  }
}

auto descriptor_count()
{
  return std::distance(std::filesystem::directory_iterator("/proc/self/fd"),
                       std::filesystem::directory_iterator{});
}

/// Synchronize with registration so shutdown cannot win before the waits start.
void shutdown_blocked(rmw_context_t & context)
{
  auto & state = *reinterpret_cast<rmw_agnocast::Context *>(context.impl);
  auto wait = [](rmw_wait_set_t * set) {
    require(set, "create wait set");
    require(rmw_wait(nullptr, nullptr, nullptr, nullptr, nullptr, set, nullptr) == RMW_RET_OK,
            "wake on shutdown");
    require(rmw_destroy_wait_set(set) == RMW_RET_OK, "destroy wait set");
  };
  std::thread first(wait, rmw_create_wait_set(&context, 1));
  std::thread second(wait, rmw_create_wait_set(&context, 1));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  for (;;) {
    {
      std::lock_guard lock(state.mutex);
      std::lock_guard signals(state.signals_mutex);
      if (state.waiters.size() == 2) break;
    }
    require(std::chrono::steady_clock::now() < deadline, "both waits registered");
    std::this_thread::yield();
  }
  require(rmw_shutdown(&context) == RMW_RET_OK, "shutdown");
  first.join();
  second.join();
}
}  // namespace

int main()
{
  auto options = rmw_get_zero_initialized_init_options();
  auto allocator = rcutils_get_default_allocator();
  require(rmw_init_options_init(&options, allocator) == RMW_RET_OK, "options");
  options.enclave = rcutils_strdup("/", allocator);
  require(options.enclave, "enclave");
  auto context = rmw_get_zero_initialized_context();
  const auto missing = std::filesystem::absolute("missing-config.json");
  for (int round = 0; round < 2; ++round) {
    require(setenv("RMW_AGNOCAST_GATEWAY_CONFIG", missing.c_str(), 1) == 0, "set config");
    const auto before = descriptor_count();
    require(rmw_init(&options, &context) == RMW_RET_ERROR, "reject missing gateway config");
    rmw_reset_error();
    require(!context.impl && !context.implementation_identifier && !context.options.enclave,
            "partial context escaped");
    require(descriptor_count() == before, "failed startup leaked descriptors");
    require(unsetenv("RMW_AGNOCAST_GATEWAY_CONFIG") == 0, "clear config");
    require(rmw_init(&options, &context) == RMW_RET_OK, "retry same context");
    require(context.options.enclave != options.enclave, "independent options");
    require(rmw_context_fini(&context) == RMW_RET_INVALID_ARGUMENT, "reject premature fini");
    rmw_reset_error();
    shutdown_blocked(context);
    require(rmw_context_fini(&context) == RMW_RET_OK, "finalize");
    require(!context.impl && !context.implementation_identifier, "context still active");
  }
  require(rmw_init_options_fini(&options) == RMW_RET_OK, "release options");
}
