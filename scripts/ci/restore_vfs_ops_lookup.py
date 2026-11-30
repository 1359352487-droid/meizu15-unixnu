#!/usr/bin/env python3
"""Restore the 20H392 mount lookup used by the selected APFS component.

The target implementation performs the same unreferenced, unlocked-return fsid
lookup as vfs_getvfs(), then accepts the result only if its mnt_op matches arg1.
Use the existing lookup helper to preserve mount-list locking and first-match
behavior. This does not create a mount, take a mount reference or bypass checks.
"""
from pathlib import Path
import sys

ANCHOR = '''struct mount *
vfs_getvfs(fsid_t *fsid)
{
	return mount_list_lookupby_fsid(fsid, 0, 0);
}
'''
ADDITION = '''
/* Match the two-argument lookup exported by the iPhone10,2 20H392 kernel. */
struct mount *
vfs_getvfs_with_vfsops(fsid_t *fsid, const struct vfsops *ops)
{
	struct mount *mp = mount_list_lookupby_fsid(fsid, 0, 0);

	return mp != NULL && mp->mnt_op == ops ? mp : NULL;
}
'''


def apply(root):
    root = Path(root)
    source = root / 'bsd/vfs/vfs_subr.c'
    header = root / 'bsd/sys/mount_internal.h'
    exports = root / 'config/Private.exports'
    text = source.read_text()
    if ADDITION not in text:
        assert text.count(ANCHOR) == 1
        assert 'vfs_getvfs_with_vfsops(' not in text
        source.write_text(text.replace(ANCHOR, ANCHOR+ADDITION, 1))
    declaration_anchor = 'mount_t mount_list_lookupby_fsid(fsid_t *, int, int);\n'
    declaration = 'mount_t vfs_getvfs_with_vfsops(fsid_t *, const struct vfsops *);\n'
    text = header.read_text()
    if declaration not in text:
        assert text.count(declaration_anchor) == 1
        header.write_text(text.replace(declaration_anchor, declaration_anchor+declaration, 1))
    text = exports.read_text()
    export = '_vfs_getvfs_with_vfsops'
    if export not in text.splitlines():
        exports.write_text(text.rstrip('\n')+'\n'+export+'\n')
    assert source.read_text().count('vfs_getvfs_with_vfsops(') == 1
    assert header.read_text().count(declaration) == 1
    assert exports.read_text().splitlines().count(export) == 1
    print('Restored APFS fsid/operations mount lookup and export')


if __name__ == '__main__':
    apply(sys.argv[1])
