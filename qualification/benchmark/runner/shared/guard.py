import os, pathlib, subprocess as sp, sys, time,signal,shutil,fcntl
P=pathlib.Path
lock=open("lock","w")
fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
def suspend(): return time.clock_gettime(time.CLOCK_BOOTTIME)-time.monotonic()
start=suspend()
def read(f):return P(f).read_text().strip()
def check():
    temp=int(read("/sys/class/thermal/thermal_zone0/temp"))//1000
    mem={x.split(':')[0]:int(x.split()[1]) for x in read('/proc/meminfo').splitlines()}
    free=mem['MemAvailable']//1024
    disk=shutil.disk_usage('.').free//2**30
    with open('health','a') as log: print(time.strftime('%FT%T'),free,disk,temp,os.getloadavg()[0],file=log)
    assert not P('STOP').exists() and time.time()<int(read("deadline")), 'stop'
    assert disk>=15 and free>=6144 and temp<98, (free,disk,temp)
    assert read('/sys/class/drm/card2-eDP-2/dpms')=='On','display state changed'
    assert read('/sys/class/power_supply/ACAD/online')=='1' and mem['SwapTotal']==0
    assert abs(suspend()-start)<.25 and read('/sys/module/agnocast/srcversion')=='EC5AE9753A89A370697274E'
check()
p=sp.Popen(['systemd-inhibit','--what=idle:sleep','--why=P6 measurements',*sys.argv[1:]],start_new_session=True)
try:
    while p.poll() is None:
        try:p.wait(3)
        except sp.TimeoutExpired:check()
    check()
    sys.exit(p.returncode)
finally:
    if p.poll() is None:
        os.killpg(p.pid,signal.SIGINT)
        try:p.wait(15)
        except sp.TimeoutExpired:os.killpg(p.pid,signal.SIGTERM)
