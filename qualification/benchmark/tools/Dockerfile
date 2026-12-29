# Official ros:lyrical-ros-base, Ubuntu 26.04. The apt repositories supply updates.
FROM ros:lyrical-ros-base@sha256:c69a7a39142b0a19c8cc5e80a35e9087e2ae46080dfa0a59961ff72287fdc5f6

ENV RMW_IMPLEMENTATION=rmw_cyclonedds_cpp
RUN apt-get -o APT::Update::Error-Mode=any update && \
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      build-essential cargo clang-21 curl g++-15 git libboost-system-dev \
      libeigen3-dev libfmt-dev liblttng-ust-dev patch proj-bin \
      python3-colcon-common-extensions python3-numpy python3-rosdep python3-yaml rustc \
      ros-lyrical-diagnostic-updater ros-lyrical-logging-demo \
      ros-lyrical-pcl-conversions ros-lyrical-pcl-ros \
      ros-lyrical-rmw-cyclonedds-cpp ros-lyrical-rmw-zenoh-cpp \
      ros-lyrical-ros2bag ros-lyrical-rosbag2-storage-mcap \
      ros-lyrical-rosbag2-storage-default-plugins ros-lyrical-sensor-msgs-py && \
    rm -rf /var/lib/apt/lists/*
