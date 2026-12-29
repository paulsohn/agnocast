"""Generate independent component sources for the application factorial."""
from pathlib import Path
from shutil import copytree
import sys
v=sys.argv[1]
assert v in ('U','P','L','R','V','B')
view=v in 'VB'
hint=v in 'RB'
w=Path('campaign-'+v)
app=w/'reference'
copytree('application-build/'+('base' if v=='U' else 'reference'),app)
src=w/'ws/src'
copytree('application-build/ws/src',src)
copytree('application-road/p5/ws/src/edge',src/'edge')
for p in src.glob('*/CMakeLists.txt'):
    s=p.read_text().split('add_executable(app_check')[0]
    if not view and not hint:
        s=''.join(line for line in s.splitlines(True) if 'find_package(agnocast_buffer' not in line and not ('agnocast_buffer::' in line and 'universe_' in line))
        s=s.replace('agnocast_buffer::agnocast_buffer ','')
    p.write_text(s)
edge=src/'edge/edge.cpp'
s=edge.read_text()
if v in 'UP':s=s.replace('bool direct = true;', 'bool direct = false;')
if not hint:
    s=s.replace('if (direct && !agnocast_buffer::try_reserve(msg.data, size)) throw std::bad_alloc();','if (direct) msg.data.reserve(size);')
if not view:
    a=s.index('  const bool host_view =')
    b=s.index('  if (std::getenv("P6_EVENTS")',a)
    s=s[:a]+'''  auto sub = node->create_subscription<Cloud>("/output", qos, [&](Cloud::ConstSharedPtr msg) {
    if (msg->data.get_backend_type() != "cpu") throw std::runtime_error("expected CPU");
    receive(*msg, static_cast<const std::vector<uint8_t> &>(msg->data));
  }, options);
'''+s[b:]
    s=s.replace('#include <agnocast_buffer/agnocast_buffer.hpp>','')
if not hint:s=s.replace('#include <agnocast_buffer/reserve.hpp>','')
edge.write_text(s)
if v=='U':sys.exit()
inc=app/'include/autoware/pointcloud_preprocessor'
if not view:
    for name in ['cloud_subscription.hpp','cloud_bytes.hpp']:(inc/name).unlink()
for p in [*app.rglob('*.cpp'),inc/'concatenate_data/concatenate_and_time_sync_node.ipp']:
    s=p.read_text()
    if not view:
        s=''.join(line for line in s.splitlines(True) if not any(x in line for x in ('/cloud_subscription.hpp','/cloud_bytes.hpp','if (direct_crop_output_) options =','const CloudBytes ')))
        s=s.replace('const auto options = detail::cloud_subscription_options();','rclcpp::SubscriptionOptions options;')
        s=s.replace('const auto & input_data = input_bytes.get();','const std::vector<uint8_t> & input_data = input->data;')
        s=s.replace('const auto & bytes = payload.get();','const std::vector<uint8_t> & bytes = input.data;')
        if '  const auto readable = agnocast_buffer::try_share' in s:
            a=s.index('  // General ROS iterators')
            b=s.index('  output_modifier.reserve',a)
            s=s[:a]+'  const auto & readable = input_cloud;\n'+s[b:]
    if not hint:
        s=s.replace('#include <agnocast_buffer/reserve.hpp>','').replace('(void)agnocast_buffer::try_reserve(output.data, ', 'output.data.reserve(')
    if v=='P':
        s=s.replace('direct_crop_output_ && pub_output_->can_loan_messages()', 'false')
        s=s.replace('!inputs.empty() && concatenated_cloud_publisher_->can_loan_messages()', 'false')
    p.write_text(s)
