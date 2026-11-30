#!/usr/bin/env python3
"""Adapt pinned iig-port output to XNU 8796's inline IORPC content ABI.

DriverKit-440 separates kernel message content from Mach descriptors through
IORPC.kernelContent. XNU 8796 has a four-field IORPC and stores that content
inline after the descriptors, as the generator's non-kernel path already does.
Only generated layout/access blocks are selected here. Kernel dispatch,
metaclass code, object checks, handlers, and message validation stay enabled.
"""
import os
from pathlib import Path
import re
import subprocess
import sys


BRANCH = re.compile(
    r'^#ifdef KERNEL\n'
    r'(?P<kernel>(?:(?!^#(?:if|else|endif)).)*?)'
    r'^#else /\* KERNEL \*/\n'
    r'(?P<inline>(?:(?!^#(?:if|else|endif)).)*?)'
    r'^#endif /\* KERNEL \*/[^\n]*\n', re.M | re.S)
KERNEL_ONLY = re.compile(
    r'^#ifdef KERNEL\n'
    r'(?P<body>(?:(?!^#(?:if|else|endif)).)*?)'
    r'^#endif /\* KERNEL \*/[^\n]*\n', re.M | re.S)


def adapt(text):
    if '/* XNU 8796 inline IORPC ABI */' in text:
        return text
    selected = []

    def choose(match):
        kernel, inline = match.group('kernel', 'inline')
        old_message_type = re.search(r'_Msg\s*\*\s*message(?:;|\s*=)', kernel)
        if 'kernelContent' in kernel or 'MESSAGE_CONTENT(__field)' in kernel or old_message_type:
            assert 'kernelContent' not in inline
            selected.append(kernel)
            return inline
        return match.group(0)

    result = BRANCH.sub(choose, text)

    def remove(match):
        body = match.group('body')
        if 'kernelContent' not in body:
            return match.group(0)
        assert len(body.splitlines()) == 1, body
        assert re.fullmatch(r'\s*(?:const struct \w+_Msg_Content \* kernelContent;|'
                            r'rpc\.kernelContent = &msg->content\.__hdr;)\n', body), body
        selected.append(body)
        return ''

    result = KERNEL_ONLY.sub(remove, result)
    assert 'kernelContent' not in result, 'unhandled new RPC layout in generated implementation'
    # Each generated invocation overlays exactly the four fields of IORPC.
    invocations = re.findall(r'^} (\w+_Invocation);$', result, re.M)
    for name in invocations:
        result = result.replace('} ' + name + ';', '} ' + name + ';\n'
                                'static_assert(sizeof(' + name + ') == sizeof(IORPC), '
                                '"legacy IORPC invocation layout mismatch");', 1)
    if selected:
        result = '/* XNU 8796 inline IORPC ABI */\n' + result
    return result


def main():
    args = sys.argv[1:]
    tool = os.environ.get('MEIZU_REAL_IIG', '/opt/unixnu-linux/XcodeDefault.xctoolchain/usr/bin/iig')
    subprocess.run([tool, *args], check=True)
    if '--impl' not in args:
        return 0
    path = Path(args[args.index('--impl') + 1])
    original = path.read_text()
    result = adapt(original)
    if result != original:
        path.write_text(result)
        print('iig: selected XNU 8796 inline RPC ABI:', path)
    return 0


if __name__ == '__main__':
    sys.exit(main())
