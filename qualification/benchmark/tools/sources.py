"""Reconstruct input trees in an empty staging directory, leaving local clones untouched."""
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parents[1]
COUPLED = 'cf62796f7b4953001584307b28033b1d982bccff'
AUTOWARE = 'b763134de64b33019eb978c07eb82ec4496263a5'
WRAPPER = '7c3b7e8a8099891f3bff22c11b572978bf7fdf27660df45c3d0fd6da6bcf4373'
ROAD = {
    'clouds.bin': '18f9f65bbdcfbc017fc5b560d62c23d5dd5d57b21ac4d1483e307d4162ddaed4',
    'index.json': 'e9e02b482a4e27dd52770d47d1f1c6e40f62aaf28b364873a745a30de52cc3f3',
}


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def verify_road(road):
    for name, expected in ROAD.items():
        if digest(road / name) != expected:
            raise ValueError(f'{name} differs from the reference recording')


def extract(repo, revision, paths, dest):
    dest.mkdir()
    with tempfile.TemporaryDirectory() as tmp:
        archive = Path(tmp) / 'src.tar'
        subprocess.run(['git', '-C', repo, 'archive', '-o', archive, revision + ':src',
                        *paths], check=True)
        subprocess.run(['tar', '-xf', archive], cwd=dest, check=True)


def applications(stage, args):
    aw = stage / 'aw'
    extract(args.autoware, AUTOWARE, [
        'core/autoware_cmake', 'core/autoware_utils', 'core/autoware_internal_msgs',
        'core/autoware_msgs', 'core/autoware_core/common/autoware_agnocast_wrapper',
        'core/autoware_core/common/autoware_point_types',
        'core/autoware_core/description/autoware_sample_sensor_kit_description/config',
        'universe/external/managed_transform_buffer',
        'sensor_component/external/nebula/src/nebula_velodyne/nebula_velodyne_decoders/calibration',
    ], aw)
    wrapper = aw / 'core/autoware_core/common/autoware_agnocast_wrapper'
    for path in [wrapper / 'CMakeLists.txt', *wrapper.glob('cmake/*.cmake')]:
        path.write_text(path.read_text().replace('agnocastlib 2.4.0 REQUIRED',
                                                'agnocastlib 3.0.0 REQUIRED'))
    if digest(args.point_wrapper) != WRAPPER:
        raise ValueError('Expected point_cloud_msg_wrapper 1.0.7-6 release archive')
    (aw / 'point_cloud_msg_wrapper').mkdir()
    subprocess.run(['tar', '-xf', args.point_wrapper.resolve(), '--strip-components=1'],
                   cwd=aw / 'point_cloud_msg_wrapper', check=True)
    for variant in args.variants:
        tree = stage / variant
        subprocess.run([sys.executable, HERE / 'materialize.py', args.universe, variant, tree],
                       check=True)
        # Substitute CMake variables for the historical container mounts.
        for path in tree.rglob('CMakeLists.txt'):
            if path.relative_to(tree).parts[0] not in ('fixture', 'source'):
                continue
            text = path.read_text().replace('"/aw"', '"${BENCH_AW}"')
            text = text.replace('${aw}/universe/autoware_universe/sensing/autoware_pointcloud_preprocessor',
                                '${BENCH_PRE}')
            text = text.replace('/reference', '${BENCH_PRE}').replace('PRIVATE /sync)', 'PRIVATE "${BENCH_SYNC}")')
            path.write_text(text)
    if args.layer == 'replay':
        road = stage / 'build/road'
        road.parent.mkdir()
        if args.recording:
            road.symlink_to(args.recording.resolve(), target_is_directory=True)
        else:
            road.mkdir()
            (stage / 'src-data').mkdir()
            home = stage / 'src-data'
            (home / 'src').symlink_to('../aw')
            (home / 'build').symlink_to('../build')
            (home / 'autoware_data').symlink_to(args.autoware_data.resolve())
            subprocess.run([sys.executable, HERE / 'prepare.py'], cwd=home, check=True,
                           env=dict(os.environ, HOME=str(home), OPENBLAS_NUM_THREADS='1'))
        verify_road(road)


def downstream(stage, repo):
    """Apply the three compatibility patches from the reference colcon build."""
    base = 'experiments/rmw-agnocast/'
    root = stage / 'aw'
    tracker = 'universe/autoware_universe/perception/autoware_multi_object_tracker'
    paths = ['core/autoware_core/localization/autoware_' + p
             for p in ('localization_util', 'stop_filter', 'gyro_odometer')]
    paths.extend(['universe_detection_replay', tracker, 'universe/external/muSSP',
                  'universe/external/tier4_autoware_msgs/tier4_perception_msgs',
                  'universe/autoware_universe/perception/autoware_euclidean_cluster'])
    with tempfile.TemporaryDirectory(dir=stage) as tmp:
        src = Path(tmp) / 'src'
        extract(repo, AUTOWARE, paths, src)
        for path in paths:
            (root / path).parent.mkdir(parents=True, exist_ok=True)
            (src / path).rename(root / path)
    for name in ('replay-clusters.py', 'replay-tracks.py', 'summarize-isolation.py',
                 'mussp-parent.patch', 'tracker-lyrical.patch', 'tracker-consume-stamp.patch'):
        content = subprocess.check_output(['git', '-C', repo, 'show', AUTOWARE + ':' + base + name])
        (root / name).write_bytes(content)
        if name.endswith('.patch'):
            dest = 'universe/external/muSSP' if name.startswith('mussp') else tracker
            subprocess.run(['patch', '--batch', '--forward', '-p1'], cwd=root / dest,
                           input=content, check=True)


def logger_interface(stage, folder):
    """Rebuild only the 0.37.9 service used by autoware_utils_logging."""
    service = folder / 'srv/ConfigLogger.srv'
    if digest(service) != '7a64b744df40f27e60a434e45064fa0dde71d27d0bb1160d2611bd202b5663e7':
        raise ValueError('ConfigLogger.srv does not match the reference service')
    manifest = (folder / 'package.xml').read_text()
    if '<name>logging_demo</name>' not in manifest or '<version>0.37.9</version>' not in manifest:
        raise ValueError('Expected logging_demo 0.37.9')
    dest = stage / 'aw/logging_demo'
    (dest / 'srv').mkdir(parents=True)
    (dest / 'package.xml').write_text(manifest)
    (dest / 'srv/ConfigLogger.srv').write_bytes(service.read_bytes())
    (dest / 'CMakeLists.txt').write_text("""cmake_minimum_required(VERSION 3.16)
project(logging_demo)
find_package(ament_cmake REQUIRED)
find_package(rosidl_default_generators REQUIRED)
rosidl_generate_interfaces(${PROJECT_NAME} "srv/ConfigLogger.srv")
ament_export_dependencies(rosidl_default_runtime)
ament_package()
""")
