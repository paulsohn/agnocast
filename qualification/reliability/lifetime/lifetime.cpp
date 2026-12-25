#include "agnocast/agnocast.hpp"
#include "agnocast_sample_interfaces/msg/dynamic_size_array.hpp"

#include <cstdio>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string>

using Message = agnocast_sample_interfaces::msg::DynamicSizeArray;

static long shared_kib()
{
  std::ifstream status("/proc/self/status");
  std::string key;
  while (status >> key) {
    if (key == "RssShmem:") {
      long kib;
      if (status >> kib) return kib;
    }
    std::getline(status, key);
  }
  throw std::runtime_error("RssShmem missing");
}

// Keep the process and the reader alive. Vary only the writer's lifetime.
// A loan is never read after its last owner releases it.
static void run(const std::string & mode)
{
  agnocast::Node node("native_lifetime");
  if (mode == "churn") {
    auto anchor = node.create_publisher<Message>("/churn", 1);
    for (int i = 1; i <= 16000; ++i) {
      if (i % 1000 == 0 || i == MAX_TOPIC_LOCAL_ID) {
        std::fprintf(stderr, "creating reader %d, one live publisher\n", i);
      }
      auto reader = node.create_take_subscription<Message>("/churn", 1);
    }
    return;
  }
  auto reader = node.create_take_subscription<Message>("/lifetime", 1);
  auto create = [&] { return node.create_publisher<Message>("/lifetime", 1); };
  auto writer = create();
  std::set<uintptr_t> buffers;
  for (int i = 1; i <= 128; ++i) {
    if (!writer) writer = create();
    auto message = writer->borrow_loaned_message();
    message->id = i;
    message->data.assign(65536, i);
    buffers.insert(reinterpret_cast<uintptr_t>(message->data.data()));
    writer->publish(std::move(message));
    {
      auto view = reader->take();
      if (mode == "held") writer.reset();
      if (!view || view->id != i || view->data.size() != 65536 ||
          view->data.front() != i || view->data.back() != i) {
        throw std::runtime_error("lost or corrupted payload");
      }
    }
    if (mode == "released") writer.reset();
    if (i % 32 == 0) {
      std::printf("%s samples=%d buffers=%zu shared_kib=%ld\n",
        mode.c_str(), i, buffers.size(), shared_kib());
    }
  }
}

int main(int argc, char ** argv)
{
  if (argc != 2) return 2;
  const std::string mode(argv[1]);
  if (mode != "fixed" && mode != "released" && mode != "held" && mode != "churn") return 2;
  agnocast::init(argc, argv);
  run(mode);
  agnocast::shutdown();
}
