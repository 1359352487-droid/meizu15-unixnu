"""为无签名监控器的8796.141.3构建恢复配置查询导出，复用现有签名状态。"""
from pathlib import Path
import hashlib,sys

SOURCE_SHA256='d7cc913afc0eb99fff6f3efa71099d46d97e0c22bac51d88f8df2806f6c1755b'
ADAPTER='''
#if !CODE_SIGNING_MONITOR
/* 与公开查询共享签名配置及其初始化同步，不创建第二份状态或固定返回值。 */
code_signing_config_t
pmap_cs_configuration(void)
{
\tcode_signing_config_t config;
\tcode_signing_configuration(NULL, &config);
\treturn config;
}
#endif /* !CODE_SIGNING_MONITOR */
'''

def restore(root):
    p=Path(root)/'bsd/kern/kern_codesigning.c'
    original=p.read_bytes()
    text=original.decode('utf-8')
    if ADAPTER in text:
        assert hashlib.sha256(text.removesuffix(ADAPTER).encode()).hexdigest()==SOURCE_SHA256
        return False
    assert hashlib.sha256(original).hexdigest()==SOURCE_SHA256,'目标签名源码发生变化，先复核'
    assert 'pmap_cs_configuration(' not in text
    p.write_bytes(original+ADAPTER.encode())
    return True

if __name__=='__main__':
    print('恢复签名配置查询',restore(sys.argv[1]))
