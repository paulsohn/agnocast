"""Keep native Agnocast unchanged. Adapt only the native Universe overlay."""
from pathlib import Path
import sys

root = Path(sys.argv[1])
inc = root / "autoware/pointcloud_preprocessor/concatenate_data"

def edit(path, before, after):
    text = path.read_text()
    assert text.count(before)==1, before
    path.write_text(text.replace(before,after))

base=inc/"combine_cloud_handler_base.hpp"
edit(base,"#pragma once", "#pragma once\n#include <agnocast/agnocast_smart_pointer.hpp>")
edit(base,"typename PointCloudMsgT::UniquePtr concatenate_cloud_ptr{nullptr};","agnocast::ipc_shared_ptr<PointCloudMsgT> concatenate_cloud_ptr;")
edit(inc/"combine_cloud_handler.hpp","  ~CombineCloudHandler() override", """  std::function<agnocast::ipc_shared_ptr<sensor_msgs::msg::PointCloud2>()> borrow_output;
  ~CombineCloudHandler() override""")
edit(root/"combine_cloud_handler.cpp","  result.concatenate_cloud_ptr = std::make_unique<sensor_msgs::msg::PointCloud2>();\n","")
edit(root/"combine_cloud_handler.cpp","  {\n    // append_pointcloud()", """  result.concatenate_cloud_ptr = borrow_output();
  {
    // append_pointcloud()""")
node=inc/"concatenate_and_time_sync_node.ipp"
edit(node,"  initialize_pub_sub();","""  initialize_pub_sub();
  combine_cloud_handler_->borrow_output = [publisher = concatenated_cloud_publisher_]() {
    return publisher->borrow_loaned_message();
  };""")
edit(node,"concatenated_cloud_result.concatenate_cloud_ptr == nullptr","!concatenated_cloud_result.concatenate_cloud_ptr")
edit(node,"    native_sync::publish(*concatenated_cloud_publisher_, *concatenated_cloud_result.concatenate_cloud_ptr);","""    concatenated_cloud_publisher_->publish(std::move(concatenated_cloud_result.concatenate_cloud_ptr));""")
collector=inc/"cloud_collector.ipp"
edit(collector,"  auto concatenated_cloud_result = concatenate_pointclouds(core_.topic_to_cloud_map());", """  if (std::getenv("SYNC_AUDIT")) {
    // Exercise cancellation and unwinding on this actual callback thread before publication.
    struct Cancel {};
    for (bool unwind : {false, true}) {
      try {
        auto discarded = concatenate_pointclouds(core_.topic_to_cloud_map());
        auto & cloud = *discarded.concatenate_cloud_ptr;
        if (agnocast::agnocast_get_borrowed_publisher_num() != 1 ||
            !agnocast::is_in_local_mempool(&cloud, sizeof(cloud)) ||
            !agnocast::is_in_local_mempool(cloud.data.data(), cloud.data.size()) ||
            !agnocast::is_in_local_mempool(cloud.fields.data(), cloud.fields.size()*sizeof(cloud.fields[0])))
          throw std::runtime_error("invalid native output storage");
        if (unwind) throw Cancel{};
      } catch (const Cancel &) {}
      if (agnocast::agnocast_get_borrowed_publisher_num() != 0)
        throw std::runtime_error("native cancellation leaked borrow");
    }
  }
  auto concatenated_cloud_result = concatenate_pointclouds(core_.topic_to_cloud_map());""")
edit(collector,"  // Optional allocation happens", """  if (std::getenv("SYNC_AUDIT")) {
    if (concatenated_cloud_result.concatenate_cloud_ptr ||
        agnocast::agnocast_get_borrowed_publisher_num() != 0)
      throw std::runtime_error("native publication retained borrow");
    std::fprintf(stderr,"direct audit: discard unwind publish ok\\n");
  }
  // Optional allocation happens""")
collector.write_text('#include <agnocast/agnocast_publisher.hpp>\n#include <agnocast/ipc_utils.hpp>\n'+collector.read_text())
