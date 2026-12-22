#include <rcutils/strdup.h>
#include <rmw/domain_id.h>
#include <rmw/error_handling.h>
#include <rmw/init_options.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace
{
void require(bool ok, const char * message)
{
  if (!ok) {
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
  }
}

// Fail one allocation at a time without changing the allocator of the test process.
struct Allocations
{
  size_t attempts{};
  size_t fail_at{};
  size_t live{};

  void * allocate(size_t count, size_t bytes)
  {
    if (++attempts == fail_at) return nullptr;
    void * result = std::calloc(count, bytes);
    if (result) ++live;
    return result;
  }

  rcutils_allocator_t allocator()
  {
    auto a = rcutils_get_default_allocator();
    a.state = this;
    a.allocate = [](size_t bytes, void * state) {
      return static_cast<Allocations *>(state)->allocate(1, bytes);
    };
    a.zero_allocate = [](size_t count, size_t bytes, void * state) {
      return static_cast<Allocations *>(state)->allocate(count, bytes);
    };
    a.deallocate = [](void * ptr, void * state) {
      if (ptr) --static_cast<Allocations *>(state)->live;
      std::free(ptr);
    };
    return a;
  }
};

void check_empty(const rmw_init_options_t & options)
{
  require(
    !options.implementation_identifier && !options.impl && !options.allocator.state &&
      !options.enclave && !options.security_options.security_root_path &&
      !options.discovery_options.static_peers && !options.discovery_options.static_peers_count &&
      !options.domain_id && !options.instance_id,
    "options still own state");
}
}  // namespace

int main()
{
  Allocations memory;
  auto allocator = memory.allocator();
  rmw_init_options_t source{};
  rmw_init_options_t copy{};
  require(rmw_init_options_init(&source, allocator) == RMW_RET_OK, "initialization");
  require(source.domain_id == RMW_DEFAULT_DOMAIN_ID, "default domain");
  source.instance_id = 123;
  source.domain_id = 17;
  source.enclave = rcutils_strdup("/reader", allocator);
  source.security_options.security_root_path = rcutils_strdup("/test", allocator);
  auto & discovery = source.discovery_options;
  require(rmw_discovery_options_fini(&discovery) == RMW_RET_OK, "reset discovery");
  require(rmw_discovery_options_init(&discovery, 1, &allocator) == RMW_RET_OK, "one peer");
  std::strcpy(discovery.static_peers[0].peer_address, "localhost");

  const auto baseline = memory.live;
  memory.attempts = 0;
  require(rmw_init_options_copy(&source, &copy) == RMW_RET_OK, "first copy");
  const auto count = memory.attempts;
  require(count >= 3, "expected independent peer, security and enclave allocations");
  require(rmw_init_options_fini(&copy) == RMW_RET_OK, "free first copy");
  check_empty(copy);
  for (size_t i = 1; i <= count; ++i) {
    memory.attempts = 0;
    memory.fail_at = i;
    require(rmw_init_options_copy(&source, &copy) != RMW_RET_OK, "allocation failure hidden");
    rmw_reset_error();
    check_empty(copy);
    require(memory.live == baseline, "failed copy leaked memory");
  }
  memory.fail_at = 0;
  require(rmw_init_options_copy(&source, &copy) == RMW_RET_OK, "retry");
  require(copy.allocator.state == &memory && copy.domain_id == 17 && copy.instance_id == 123,
          "lost allocator or context identity");
  require(copy.enclave != source.enclave &&
          copy.security_options.security_root_path != source.security_options.security_root_path &&
          copy.discovery_options.static_peers != discovery.static_peers, "shallow copy");
  require(rmw_init_options_fini(&source) == RMW_RET_OK, "free original");
  require(std::strcmp(copy.enclave, "/reader") == 0 &&
          std::strcmp(copy.security_options.security_root_path, "/test") == 0 &&
          std::strcmp(copy.discovery_options.static_peers[0].peer_address, "localhost") == 0,
          "copy did not survive original");
  require(rmw_init_options_fini(&copy) == RMW_RET_OK && !memory.live, "final cleanup");
  check_empty(copy);
  std::printf("Checked %zu allocation failure positions\n", count);
}
