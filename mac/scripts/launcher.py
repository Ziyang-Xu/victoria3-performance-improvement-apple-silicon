#!/usr/bin/env python3
"""打开官方启动器选 Mod，点“开始游戏”后进入带补丁的 Victoria 3（macOS arm64）。

用法: launcher.py                打开启动器
      launcher.py --app [文件夹]  生成可双击的图标，默认放在 dist-mac/

不改游戏文件: 在 ~/Library/Application Support/v3perf/ 里放一份指向游戏文件夹的链接，
只有启动器的设置文件是副本，其中“开始游戏”改为运行带补丁的启动脚本。每次打开都重新生成。
"""
import json
import os
import plistlib
import re
import shlex
import shutil
import struct
import subprocess
import sys
from pathlib import Path

import play
from play import DYLIB, EXE, GAME, ROOT, Problem

SUPPORT = Path.home() / 'Library/Application Support/v3perf'
PARADOX = Path.home() / 'Library/Application Support/Paradox Interactive'
APP_NAME = 'Victoria 3 加速版.app'
START = 'v3perf-start'


def newest_launcher():
    found = []
    for folder in PARADOX.glob('launcher-v2.*'):
        version = re.fullmatch(r'launcher-v2\.(\d+)\.(\d+)', folder.name)
        app = folder / 'Paradox Launcher.app'
        if version and app.is_dir():
            found.append((int(version[1]), int(version[2]), app))
    if not found:
        raise Problem('找不到 Paradox 启动器。请先用原来的方式打开一次启动器，再试。')
    return max(found)[2]


def link_all(source, target, skip):
    for entry in source.iterdir():
        if entry.name not in skip:
            (target / entry.name).symlink_to(entry)


def stage(support=SUPPORT):
    """准备启动器要读的文件夹，返回设置文件所在的位置。"""
    support.mkdir(parents=True, exist_ok=True)
    # 注入一份副本: 游戏运行时重新编译，不会改到它正在用的文件。
    library = support / DYLIB.name
    fresh = support / (DYLIB.name + '.new')
    shutil.copyfile(DYLIB, fresh)
    os.replace(fresh, library)

    mirror = support / 'game'
    if mirror.exists():
        shutil.rmtree(mirror)  # 只有链接和两个生成的文件，不会顺着链接删
    settings_folder = mirror / 'launcher'
    settings_folder.mkdir(parents=True)
    link_all(GAME, mirror, {'launcher', '.DS_Store'})
    link_all(GAME / 'launcher', settings_folder, {'launcher-settings.json', '.DS_Store'})

    start = mirror / START
    start.write_text('#!/bin/sh\n'
                     '# 由 mac/scripts/launcher.py 生成\n'
                     f'cd {shlex.quote(str(EXE.parents[3]))} || exit 1\n'
                     f'export V3PERF_LOG={shlex.quote(str(support / "play.log"))}\n'
                     f'export DYLD_INSERT_LIBRARIES={shlex.quote(str(library))}\n'
                     f'exec {shlex.quote(str(EXE))} "$@"\n', 'utf-8')
    start.chmod(0o755)

    settings = json.loads((GAME / 'launcher/launcher-settings.json').read_text('utf-8'))
    original = settings['exePath']
    for entry in [settings, *settings.get('alternativeExecutables', [])]:
        if entry.get('exePath') == original:
            entry['exePath'] = '../' + START
    settings['version'] = settings.get('version', '') + ' + 加速补丁'
    (settings_folder / 'launcher-settings.json').write_text(
        json.dumps(settings, ensure_ascii=False, indent=1), 'utf-8')
    return settings_folder


def open_launcher():
    play.verify()
    if subprocess.run(['pgrep', '-x', 'Paradox Launcher'], stdout=subprocess.DEVNULL).returncode == 0:
        raise Problem('Paradox 启动器已经开着，它会启动没有补丁的游戏。请先关掉它，再试。')
    app = newest_launcher()
    folder = str(stage())
    subprocess.run(['/usr/bin/open', str(app), '--args',
                    '--pdxlGameDir', folder, '--gameDir', folder], check=True)


def make_app(folder):
    app = folder / APP_NAME
    if app.exists():
        shutil.rmtree(app)
    (app / 'Contents/MacOS').mkdir(parents=True)
    (app / 'Contents/Resources').mkdir()
    run = app / 'Contents/MacOS/run'
    run.write_text('#!/bin/sh\nexec /usr/bin/arch -arm64 /usr/bin/python3 '
                   f'{shlex.quote(str(Path(__file__).resolve()))} --dialog\n', 'utf-8')
    run.chmod(0o755)
    info = {'CFBundleExecutable': 'run', 'CFBundleIdentifier': 'local.v3perf.launcher',
            'CFBundleName': APP_NAME[:-4], 'CFBundlePackageType': 'APPL',
            'CFBundleShortVersionString': '1.0', 'LSUIElement': True,
            # 主程序是脚本，不写明的话系统可能用 Rosetta 打开
            'LSArchitecturePriority': ['arm64'], 'LSRequiresNativeExecution': True}
    icons = sorted((EXE.parents[1] / 'Resources').glob('*.icns'))
    if icons:
        shutil.copyfile(icons[0], app / 'Contents/Resources/icon.icns')
        info['CFBundleIconFile'] = 'icon.icns'
    (app / 'Contents/Info.plist').write_bytes(plistlib.dumps(info))
    subprocess.run(['codesign', '--force', '--sign', '-', str(app)], check=True, stderr=subprocess.DEVNULL)
    print(f'已生成 {app}')


def main(argv):
    dialog = '--dialog' in argv
    try:
        if '-h' in argv or '--help' in argv:
            print(__doc__)
        elif argv[:1] == ['--app']:
            make_app(Path(argv[1]).expanduser() if len(argv) > 1 else ROOT / 'dist-mac')
        else:
            open_launcher()
        return 0
    except Problem as problem:
        message = str(problem)
    except (OSError, ValueError, KeyError, struct.error, subprocess.CalledProcessError) as error:
        message = f'启动失败: {error}'
    print(message, file=sys.stderr)
    if dialog:
        subprocess.run(['/usr/bin/osascript', '-e', 'on run argv', '-e',
                        'display dialog (item 1 of argv) with title "Victoria 3 加速版" '
                        'buttons {"好"} default button 1 with icon caution', '-e', 'end run', message],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
