"""Validate gateway deployments and describe routes before launching workers."""

from dataclasses import dataclass
from pathlib import Path

CYCLONE = "rmw_cyclonedds_cpp"
NETWORKS = (CYCLONE, "rmw_zenoh_cpp")
RELIABILITIES = ("best_effort", "reliable")


@dataclass(frozen=True)
class Route:
    direction: str
    type: str
    source: str
    destination: str
    network_rmw: str
    heaphook: Path
    depth: int = 10
    input_reliability: str = "best_effort"
    output_reliability: str = "reliable"
    always_on: bool = False

    def __post_init__(self):
        if not self.source.startswith("/") or not self.destination.startswith("/"):
            raise ValueError("use absolute topic names")
        if self.depth < 1:
            raise ValueError("use a positive depth")

    def arguments(self):
        """Serialize only at the process boundary."""
        return [
            self.direction, self.type, self.source, self.destination,
            f"--network-rmw={self.network_rmw}", f"--heaphook={self.heaphook}",
            f"--depth={self.depth}", f"--input-reliability={self.input_reliability}",
            f"--output-reliability={self.output_reliability}",
        ] + (["--always-on"] if self.always_on else [])


def _route_value(key, value):
    if not isinstance(value, str) or not value or value.startswith("-"):
        raise ValueError(f"{key} requires a nonempty route value")
    return value


def _validate_qos(qos):
    if not isinstance(qos, dict) or qos.keys() - {"depth", "input_reliability", "output_reliability"}:
        raise ValueError("qos accepts depth, input_reliability and output_reliability")
    for key, value in qos.items():
        if key == "depth":
            if type(value) is not int or value < 1:
                raise ValueError("qos.depth requires a positive integer")
        elif value not in RELIABILITIES:
            raise ValueError(f"qos.{key} must be best_effort or reliable")


def configured_routes(config):
    """Accept only the deployment schema, including for a single fixed topic."""
    if not isinstance(config, dict):
        raise ValueError("expected a JSON deployment object with dynamic_discovery")
    if type(config.get("dynamic_discovery")) is not bool:
        raise ValueError("dynamic_discovery requires an explicit true or false")
    unknown = config.keys() - {"dynamic_discovery", "discovery_namespace", "exports", "imports", "network_rmw", "heaphook", "qos"}
    if unknown:
        raise ValueError(f"unknown deployment fields: {sorted(unknown)}")
    network = _route_value("network_rmw", config.get("network_rmw"))
    if network not in NETWORKS:
        raise ValueError(f"network_rmw must be one of {NETWORKS}")
    hook = Path(_route_value("heaphook", config.get("heaphook")))
    base_qos = config.get("qos", {})
    # Discovery-only deployments have no fixed route to validate the defaults.
    _validate_qos(base_qos)
    namespace = config.get("discovery_namespace", "/")
    if not isinstance(namespace, str) or not namespace.startswith("/") or "//" in namespace:
        raise ValueError("discovery_namespace must be an absolute ROS namespace")
    routes = []
    for direction, remap_key in (("export", "remap_to"), ("import", "remap_from")):
        entries = config.get(direction+"s", [])
        if not isinstance(entries, list):
            raise ValueError(f"{direction}s must be an array of topics")
        for index, entry in enumerate(entries):
            if not isinstance(entry, dict) or "topic" not in entry:
                raise ValueError(f"{direction}s[{index}] must be an object with a topic field")
            unknown = entry.keys() - {"topic", remap_key, "type", "always_on", "qos"}
            if unknown:
                raise ValueError(f"unknown {direction} fields: {sorted(unknown)}")
            qos = entry.get("qos", {})
            _validate_qos(qos)
            local = _route_value("topic", entry["topic"])
            remote = _route_value(remap_key, entry.get(remap_key, local))
            source, destination = (local, remote) if direction == "export" else (remote, local)
            msg_type = _route_value("type", entry.get("type", "?"))
            always_on = entry.get("always_on", False)
            if not isinstance(always_on, bool):
                raise ValueError("always_on requires a boolean")
            routes.append(Route(direction, msg_type, source, destination, network, hook,
                                always_on=always_on, **{**base_qos, **qos}))
    if not routes and not config["dynamic_discovery"]:
        raise ValueError("configure at least one export or import")
    return routes
