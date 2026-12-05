"""用struct独立生成字节级黄金帧，不调用生产编码实现。"""
from pathlib import Path
import struct
r=Path('tests/emmc/rpm-fixtures');r.mkdir(exist_ok=True)
pairs=[(b'swen',1),(b'uv\0\0',2950000),(b'lsmd',7)]
payload=b''.join(key+struct.pack('<II',4,value) for key,value in pairs)
rid=4;mid=0x12345678;rsc=b'ldob'
(r/'request-v0.bin').write_bytes(b'req\0'+struct.pack('<III',20+len(payload),mid,0)+rsc+struct.pack('<II',rid,len(payload))+payload)
(r/'request-v1.bin').write_bytes(struct.pack('<II',0x01000000|12+len(payload),mid)+rsc+struct.pack('<I',rid<<16|len(payload))+payload)
(r/'ack-v0.bin').write_bytes(b'req\0'+struct.pack('<I',12)+b'msg#'+struct.pack('<II',4,mid))
error=b'resource does not exist\0'
trailer=b'err\0'+struct.pack('<I',len(error))+error+b'\0'*((-len(error))%4)
(r/'nack-v0.bin').write_bytes(b'req\0'+struct.pack('<I',12+len(trailer))+b'msg#'+struct.pack('<II',4,mid)+trailer)
(r/'ack-v1.bin').write_bytes(struct.pack('<II',0x01030004,mid))
(r/'nack-v1.bin').write_bytes(struct.pack('<III',0x01040008,mid,0xffffffff))
print('已独立生成RPM v0/v1请求与ACK/NACK黄金帧；数值仅用于编码验证，不发送电源请求。')
