"""用标准库zlib独立生成只用于主机测试的GPT介质。"""
from pathlib import Path
import struct,uuid,zlib
disk=bytearray(256*512)
disk[510:512]=b'\x55\xaa';disk[450]=0xee
struct.pack_into('<II',disk,454,1,255)
entries=bytearray(128*128)
def entry(index,type_id,unique,first,last,name):
    at=(index-1)*128
    entries[at:at+16]=uuid.UUID(type_id).bytes_le
    entries[at+16:at+32]=uuid.UUID(unique).bytes_le
    struct.pack_into('<QQQ',entries,at+32,first,last,0x1000000000000000)
    encoded=name.encode('utf-16-le');entries[at+56:at+56+len(encoded)]=encoded
entry(1,'0fc63daf-8483-4772-8e79-3d69d8477de4','10000000-0000-4000-8000-000000000001',80,90,'数据')
entry(4,'7c3457ef-0000-11aa-aa11-00306543ecac','10000000-0000-4000-8000-000000000004',40,60,'系统卷测试')
entry(128,'0fc63daf-8483-4772-8e79-3d69d8477de4','10000000-0000-4000-8000-000000000080',100,110,'末项')
disk[2*512:34*512]=entries;disk[223*512:255*512]=entries
for current,other,array in ((1,255,2),(255,1,223)):
    header=bytearray(512);header[:8]=b'EFI PART'
    struct.pack_into('<IIIIQQQQ',header,8,0x10000,92,0,0,current,other,34,222)
    header[56:72]=uuid.UUID('12345678-1234-4234-8234-123456789abc').bytes_le
    struct.pack_into('<QIII',header,72,array,128,128,zlib.crc32(entries))
    struct.pack_into('<I',header,16,zlib.crc32(header[:92]))
    disk[current*512:(current+1)*512]=header
output=Path(__file__).with_name('gpt-fixture.bin');output.write_bytes(disk)
assert zlib.crc32(b'123456789')==0xcbf43926
print('已用独立CRC实现生成测试GPT介质',len(disk))
