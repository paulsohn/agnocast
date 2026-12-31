"""Time a new versus recycled private copy while preserving full payload checks."""
import os,sys
from pathlib import Path
import cloud

def add_probe(path):
    s=path.read_text()
    s='#include <sys/resource.h>\n'+s
    s=s.replace('from_ipc,end_ns','from_ipc,end_ns,faults')
    s=s.replace('const auto ready = ns();\n    std::vector<uint8_t> copy(data, data + size);','''rusage before{}, after{};
    getrusage(RUSAGE_THREAD, &before);
    const auto ready = ns();
    std::vector<uint8_t> fresh;
    auto & copy = reuse_ && !writer_ ? scratch_ : fresh;
    copy.assign(data, data + size);''')
    s=s.replace('const auto copied = ns();','''const auto copied = ns();
    getrusage(RUSAGE_THREAD, &after);''')
    s=s.replace('<< from_ipc\n',"""<< from_ipc << ',' << finished << ',' << (after.ru_minflt - before.ru_minflt)
""")
    s=s.replace('  std::unique_ptr<rosbag2_cpp::Writer> writer_;','''  const bool reuse_ = std::getenv("REUSE_COPY") != nullptr;
  std::vector<uint8_t> scratch_;
  std::unique_ptr<rosbag2_cpp::Writer> writer_;''')
    assert all(k in s for k in ('finished <<','copy.assign','after.ru_minflt'))
    s='#include <dlfcn.h>\n'+s
    s=s.replace('const auto finished = ns();', """const auto finished = ns();
    if (std::getenv("CLOUD_MARK") && !writer_) {
      static auto mark = reinterpret_cast<void (*)(int)>(dlsym(RTLD_DEFAULT, "cloud_mark_reader"));
      if (!mark) throw std::runtime_error("missing callback probe");
      mark(seq == std::stoi(std::getenv("FRAMES")));
    }""")
    path.write_text(s)

base=cloud.adapt
def instrument(graph):
    base(graph)
    import shutil
    shutil.copy2(cloud.BUILD/'callback_wait.so',graph/'bench')
    script=graph/'bench/work'
    s=script.read_text().replace('  case "$CLOUD_ARM" in','''  if [[ $CLOUD_ARM == *reuse ]];then
    export REUSE_COPY=1 CLOUD_ARM=${CLOUD_ARM%reuse}
  fi
  if [[ $mode == cie && $CLOUD_ARM == ipc* ]];then
    if [[ $CLOUD_ARM == ipccap ]];then export CLOUD_CAP=1 CLOUD_ARM=ipc;fi
    export CLOUD_MARK=1
  fi
  case "$CLOUD_ARM" in''',1)
    path=graph/'bench/compose.py'
    path.write_text(path.read_text().replace('    children = {}',"""    if os.getenv('CLOUD_MARK'):
        env['LD_PRELOAD']+=':/bench/callback_wait.so'
    children = {}"""))
    script.write_text(s)

if __name__=='__main__':
    if sys.argv[1]=='instrument':
        add_probe(Path(sys.argv[2]))
    else:
        cloud.BUILD=cloud.BUILD.with_name('cloud-fault')
        cloud.ARMS=('native','ipc','nativereuse','ipcreuse') if sys.argv[3]=='single-50' else ('native','ipc','ipccap','loan')
        cloud.adapt=instrument
        cloud.main()
