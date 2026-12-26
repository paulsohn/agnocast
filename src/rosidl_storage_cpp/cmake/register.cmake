# Load both generators before registering the consumer of their outputs.
find_package(rosidl_generator_cpp REQUIRED)
find_package(rosidl_generator_type_description REQUIRED)
ament_register_extension("rosidl_generate_idl_interfaces" "rosidl_storage_cpp" "generate.cmake")
