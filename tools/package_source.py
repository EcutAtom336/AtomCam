#!/usr/bin/env python3
"""打包 AtomCam 仓库的全部 Git 跟踪文件，递归展开子模块。"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import time
import zipfile

ROOT = Path(__file__).resolve().parents[1]


def git(repo, *args):
    return subprocess.check_output(['git', '-C', str(repo), *args])


def export(out, repo, revision, prefix):
    if revision:
        entries = git(repo, 'ls-tree', '-rz', revision)
        timestamp = time.gmtime(int(git(repo, 'show', '-s', '--format=%ct', revision)))[:6]
    else:
        entries = git(repo, 'ls-files', '--stage', '-z')

    for item in entries.split(b'\0'):
        if not item:
            continue
        meta, name = item.split(b'\t', 1)
        mode, _, oid_or_stage = meta.decode('ascii').split()
        relative = name.decode('utf-8')
        path = repo / relative
        target = f'{prefix}/{relative}'
        if not revision and oid_or_stage != '0':
            raise SystemExit(f'文件有未解决的合并冲突：{path}')
        if mode == '160000':
            if not (path / '.git').exists():
                raise SystemExit(f'子模块未初始化：{path}。请先运行 git submodule update --init --recursive')
            # 指定版本时按父仓库的 gitlink 导出，不切换工作区。
            export(out, path, oid_or_stage if revision else None, target)
        elif revision:
            # 直接读 blob，避免 export-ignore 漏文件，并流式写入大型 STEP 和装配文件。
            entry = zipfile.ZipInfo(target, timestamp)
            entry.create_system = 3
            entry.external_attr = int(mode, 8) << 16
            entry.compress_type = zipfile.ZIP_DEFLATED
            cmd = ['git', 'cat-file', 'blob', oid_or_stage]
            with subprocess.Popen(cmd, cwd=repo, stdout=subprocess.PIPE) as proc:
                with out.open(entry, 'w', force_zip64=True) as dst:
                    shutil.copyfileobj(proc.stdout, dst)
            if proc.returncode:
                raise SystemExit(f'读取 Git 对象失败：{path} ({oid_or_stage})')
        elif path.is_symlink():
            entry = zipfile.ZipInfo(target)
            entry.create_system = 3
            entry.external_attr = 0o120777 << 16
            out.writestr(entry, os.fsencode(os.readlink(path)))
        elif path.is_file():
            # 取磁盘上的当前内容；已在工作区删除的文件不再打包。
            out.write(path, target)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('ref', nargs='?', help='标签、分支或提交；省略时打包工作区的已跟踪文件')
    parser.add_argument('-o', '--output-dir', type=Path, default=ROOT / 'dist', help='输出目录，默认 dist/')
    args = parser.parse_args()
    if args.ref is None:
        commit = None
        version = git(ROOT, 'describe', '--tags', '--always', '--dirty').decode().strip()
    else:
        commit = git(ROOT, 'rev-parse', '--verify', '--end-of-options', args.ref + '^{commit}').decode().strip()
        version = git(ROOT, 'describe', '--tags', '--always', commit).decode().strip()
    prefix = 'AtomCam-' + re.sub(r'[^\w.-]+', '-', version) + '-source'
    dest = args.output_dir / (prefix + '.zip')
    dest.parent.mkdir(parents=True, exist_ok=True)
    # 失败时不留下半成品，也不破坏此前成功生成的包。
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        staging = Path(tmp) / dest.name
        with zipfile.ZipFile(staging, 'w', compression=zipfile.ZIP_DEFLATED) as out:
            out.comment = (commit or 'working tree').encode('ascii')
            export(out, ROOT, commit, prefix)
        staging.replace(dest)
    print(f'{dest}  ({len(out.filelist)} 个文件，{dest.stat().st_size:,} 字节)')


if __name__ == '__main__':
    try:
        main()
    except (OSError, subprocess.CalledProcessError, zipfile.BadZipFile) as exc:
        raise SystemExit(f'源码打包失败：{exc}') from exc
