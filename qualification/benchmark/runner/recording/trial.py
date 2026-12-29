"""Measure publisher, local observer and optional rosbag2 recording on one isolated host."""
import csv, json, os, resource, signal, subprocess as sp, sys, time
from pathlib import Path

root=Path('/logs')
role,arm,count=sys.argv[1:]
count=int(count)
hook='/libagnocast_heaphook.so'
topic='/pilot/camera'
remote='/replica/camera'
label = arm
if label == 'zenoh_shm':
    arm = 'zenoh'
network={'zenoh':'rmw_zenoh_cpp','cyclone':'rmw_cyclonedds_cpp'}.get(arm)
local=dict(os.environ,RMW_IMPLEMENTATION='rmw_agnocast',LD_PRELOAD=hook,AGNOCAST_BRIDGE_MODE='off',AGNOCAST_NO_DISCOVERY_AGENT='1')
wire=dict(os.environ,RMW_IMPLEMENTATION=network or 'rmw_cyclonedds_cpp')
if label == 'zenoh_shm':
    wire['ZENOH_CONFIG_OVERRIDE'] = 'transport/shared_memory/enabled=true;transport/shared_memory/transport_optimization/pool_size=16777216'
loopback = Path('/sys/class/net/lo/statistics/tx_bytes')
start_bytes = int(loopback.read_text())
def ns(msg):return msg.header.stamp.sec*10**9+msg.header.stamp.nanosec
def verify(msg,seq):
    assert msg.header.frame_id==str(seq) and msg.width==1024 and msg.height==1024
    assert bytes(msg.data)==bytes([seq])*1048576
if role in ('source','observer'):
    import rclpy
    from sensor_msgs.msg import Image
    from array import array
    rclpy.init()
    node=rclpy.create_node('camera_'+role)
    deadline=time.monotonic()+30
    if role=='source':
        pub=node.create_publisher(Image,topic,16)
        while pub.get_subscription_count()< (1 if arm=='off' else 2):
            assert time.monotonic()<deadline, 'matching'
            time.sleep(.05)
        time.sleep(1)
        msg=Image(encoding='mono8',height=1024,width=1024,step=1024)
        output=[]
        start=time.monotonic()
        for i in range(count):
            time.sleep(max(0,start+i*.05-time.monotonic()))
            msg.header.frame_id=str(i)
            msg.data=array('B',[i])*1048576
            stamp=time.time_ns()
            msg.header.stamp.sec,msg.header.stamp.nanosec=divmod(stamp,10**9)
            pub.publish(msg)
            output.append((i,stamp,time.time_ns()-stamp))
        with (root/'source.csv').open('w') as f:csv.writer(f).writerows(output)
        time.sleep(.65)
    else:
        output=[]
        def callback(msg):
            now=time.time_ns()
            index=len(output)
            verify(msg,index)
            output.append((index,ns(msg),now-ns(msg)))
        sub=node.create_subscription(Image,topic,callback,16)
        while len(output)<count:
            assert time.monotonic()<deadline,'missing local samples'
            rclpy.spin_once(node,timeout_sec=.1)
        with (root/'observer.csv').open('w') as f:csv.writer(f).writerows(output)
    node.destroy_node()
    rclpy.shutdown()
    sys.exit(0)
children={}
def spawn(name,argv,env):
    with (root/(name+'.log')).open('w') as f:
        children[name]=sp.Popen(argv,env=env,stdout=f,stderr=sp.STDOUT,start_new_session=True)
def done(name,stop=False):
    p=children[name]
    if stop:
        assert p.poll() is None,(name,p.returncode)
        p.send_signal(signal.SIGINT)
    code=p.wait(36)
    assert code==0 or (stop and code==-signal.SIGINT),(name,code)
    del children[name]
try:
    if arm=='zenoh':
        spawn('router',['/opt/ros/lyrical/lib/rmw_zenoh_cpp/rmw_zenohd'],wire)
        time.sleep(1)
    if network:
        spawn('gateway',['/ws/install/rmw_agnocast_gateway/lib/rmw_agnocast_gateway/topic_gateway','export','sensor_msgs/msg/Image',topic,remote,'--network-rmw',network,'--heaphook',hook,'--depth','16','--input-reliability','reliable','--output-reliability','reliable'],wire)
    if arm!='off':
        spawn('recorder',['ros2','bag','record','--topics',remote if network else topic,'--disable-keyboard-controls','-o',str(root/'bag')],wire if network else local)
    for name in ('observer','source'):
        spawn(name,[sys.executable,__file__,name,arm,str(count)],local)
    done('source')
    done('observer')
    time.sleep(.5)
    if arm!='off':done('recorder',True)
    if network:done('gateway',True)
    if arm=='zenoh':done('router',True)
finally:
    for child in children.values():
        if child.poll() is None:os.killpg(child.pid,signal.SIGTERM)
usage=resource.getrusage(resource.RUSAGE_CHILDREN)
sent=[list(map(int,r)) for r in csv.reader((root/'source.csv').open())]
observed=[list(map(int,r)) for r in csv.reader((root/'observer.csv').open())]
assert len(sent)==len(observed)==count and [v[:2] for v in sent]==[v[:2] for v in observed]
if arm!='off':
    import rosbag2_py
    from sensor_msgs.msg import Image
    from rclpy.serialization import deserialize_message
    reader=rosbag2_py.SequentialReader()
    reader.open(rosbag2_py.StorageOptions(uri=str(root/'bag'),storage_id='mcap'),rosbag2_py.ConverterOptions('',''))
    receipts=[]
    while reader.has_next():
        name,raw,ts=reader.read_next()
        assert name==(remote if network else topic)
        msg=deserialize_message(raw,Image)
        i=len(receipts)
        verify(msg,i)
        assert ns(msg)==sent[i][1]
        receipts.append([i,ts,ts-ns(msg)])
    assert len(receipts)==count,len(receipts)
    with (root/'bag.csv').open('w') as f:csv.writer(f).writerows(receipts)
    del reader
traffic = int(loopback.read_text()) - start_bytes
(root/'loopback').write_text(str(traffic))
if arm == 'zenoh':
    fraction = traffic / (count * 1048576)
    assert (fraction < .30 if label == 'zenoh_shm' else fraction >= 1), (label, fraction)
(root/'verified.json').write_text(json.dumps(dict(arm=label,loopback_bytes=traffic,count=count,cpu_s=usage.ru_stime+usage.ru_utime,peak_kib=usage.ru_maxrss)))
print(label,count,'verified')
