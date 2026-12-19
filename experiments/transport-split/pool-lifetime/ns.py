import os,fcntl,struct
fd=os.open('/proc/self/ns/ipc',os.O_RDONLY)
# NS_GET_ID = _IOR(0xb7, 13, __u64) on Linux x86_64.
print("inode", os.fstat(fd).st_ino, "namespace_id", struct.unpack("Q",fcntl.ioctl(fd,0x8008b70d,bytes(8)))[0])
os.close(fd)
