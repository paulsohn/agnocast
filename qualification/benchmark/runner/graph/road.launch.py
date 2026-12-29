"""Universe crop and concatenate with the sample-kit clouds already in base_link."""
import os
from pathlib import Path

from ament_index_python.packages import get_package_share_directory
from launch import LaunchDescription
from launch_ros.actions import ComposableNodeContainer, Node
from launch_ros.descriptions import ComposableNode


def generate_launch_description():
    config = Path(get_package_share_directory("universe_sync_benchmark")) / "config"
    native_args = []
    crops = []
    topics = []
    for sensor in ("left", "right", "top"):
        topics.append("/sync/" + sensor)
        native_args.extend(["--crop", "--ros-args", "-r", "__node:=crop_"+sensor,
                            "-r", "input:=/raw/"+sensor, "-r", "output:="+topics[-1],
                            "--params-file", str(config/"crop_box_filter_node.param.yaml")])
        bounds = dict(input_frame="base_link", output_frame="base_link",
                      min_x=-40., max_x=65., min_y=-30., max_y=30., min_z=-2., max_z=5.)
        for key, value in bounds.items():
            native_args.extend(["-p", f"{key}:={value}"])
        crops.append(ComposableNode(
            package="universe_crop_benchmark",
            plugin="autoware::pointcloud_preprocessor::CropBoxFilterComponent",
            name="crop_" + sensor,
            parameters=[str(config / "crop_box_filter_node.param.yaml"),
                        bounds],
            remappings=[("input", "/raw/" + sensor), ("output", topics[-1])]))
    env = dict(BENCH_TYPED_INPUT="1", BENCH_BUFFER="cpu",
               AMENT_PREFIX_PATH=os.environ["SYNC_CROP_COMPONENT_PREFIX"] + ":" + os.environ["AMENT_PREFIX_PATH"])
    # Match the XYZIRC conversion for CPU and shared inputs. Only the
    # historical control runs its original per-point conversion.
    arm = os.environ["BENCH_ARM"]
    sync_env = {} if arm == "legacy" else {"SYNC_BYTE_INPUT": "1"}
    if arm == "p5":
        env["CROP_VIEW"] = "1"
    if arm in ("p5", "cpu"):
        sync_env["SYNC_VIEW_INPUT"] = "1"
    container = ComposableNodeContainer(
        name="lidar_crops", namespace="", package="rclcpp_components",
        executable="component_container", composable_node_descriptions=crops,
        additional_env=env, output="screen")
    if os.getenv("ROAD_EDGE") == "native":
        sync_env.update(ENABLE_AGNOCAST="1",
                        LD_PRELOAD="/ws/install/agnocastlib/lib/libagnocast_heaphook.so")
        container = Node(package="universe_crop_benchmark", executable="native_crop_container",
                         arguments=native_args, additional_env=sync_env, output="screen")
    sync = Node(package="universe_sync_benchmark",
                executable=os.getenv("SYNC_CIE_EXECUTABLE", "concatenate_and_time_sync_node"),
                parameters=[str(config / "concatenate_and_time_sync_node.param.yaml"),
                            dict(input_topics=topics, is_motion_compensated=False,
                                 publish_synchronized_pointcloud=False, timeout_sec=0.08)],
                additional_env=sync_env, output="screen")
    return LaunchDescription([container, sync])
