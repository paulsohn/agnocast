"""Check the deployment file boundary independently of ROS and the device."""

import unittest

from gateway_config import configured_routes


class GatewayConfigTest(unittest.TestCase):
    defaults = {"network_rmw": "rmw_zenoh_cpp", "heaphook": "/hook"}

    def test_reject_legacy_formats(self):
        route = dict(self.defaults, direction="export", type="std_msgs/msg/String",
                     source="/local", destination="/remote")
        argv = ["export", route["type"], "/local", "/remote",
                "--network-rmw=rmw_zenoh_cpp", "--heaphook=/hook"]
        for config in (argv, route, dict(route, dynamic_discovery=False)):
            with self.subTest(config=config), self.assertRaises(ValueError):
                configured_routes(config)

    def test_require_explicit_discovery(self):
        config = dict(self.defaults, exports=[{"topic": "/local"}])
        for fields in ({}, {"dynamic_discovery": "false"}, {"dynamic_discovery": 0}):
            with self.subTest(fields=fields), self.assertRaises(ValueError):
                configured_routes({**config, **fields})
        self.assertEqual(configured_routes(dict(self.defaults, dynamic_discovery=True)), [])

    def test_validate_defaults_even_without_fixed_routes(self):
        for exports in ([], [{"topic": "/a", "qos": {"input_reliability": "reliable"}}]):
            config = dict(self.defaults, dynamic_discovery=True, exports=exports)
            for field in ("input_reliability", "output_reliability"):
                for value in ("typo", None, []):
                    with self.subTest(field=field, value=value), self.assertRaisesRegex(ValueError, field):
                        configured_routes(dict(config, qos={field: value}))
            with self.assertRaisesRegex(ValueError, "network_rmw"):
                configured_routes(dict(config, network_rmw="rmw_agnocast"))

    def test_override_and_launch_arguments(self):
        config = dict(self.defaults, dynamic_discovery=False,
                      qos={"depth": 3, "input_reliability": "reliable"},
                      exports=[{"topic": "/a", "always_on": True,
                                "qos": {"depth": 5, "output_reliability": "best_effort"}}])
        route, = configured_routes(config)
        self.assertEqual(route.arguments(), [
            "export", "?", "/a", "/a", "--network-rmw=rmw_zenoh_cpp", "--heaphook=/hook",
            "--depth=5", "--input-reliability=reliable", "--output-reliability=best_effort",
            "--always-on"])
        for override in ({"depth": True}, {"output_reliability": "typo"}, {"depth": 0}):
            config["exports"][0]["qos"] = override
            with self.subTest(override=override), self.assertRaises(ValueError):
                configured_routes(config)

    def test_route_directions(self):
        routes = configured_routes(dict(
            self.defaults, dynamic_discovery=False,
            exports=[{"topic": "/a", "remap_to": "/b"}],
            imports=[{"topic": "/c", "remap_from": "/d"}]))
        self.assertEqual([route.arguments()[:4] for route in routes],
                         [["export", "?", "/a", "/b"], ["import", "?", "/d", "/c"]])


if __name__ == "__main__":
    unittest.main()
