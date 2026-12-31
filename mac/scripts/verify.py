#!/usr/bin/env python3
"""把所有场景（或指定的几个）完整校验一遍：影子比对、最终存档、玩家格式的自动存档。

  verify.py                      六个主要场景（.local/scenes.json），约 10 分钟
  verify.py v1880 vc1878         只跑这几个
  verify.py --features goods,naval --every 1    只比对这几项，每次调用都比

每个场景跑两局（游戏在后台运行，不抢屏幕）：一局让原版与新代码同时计算并比对，一局照玩家的方式运行。
两局的最终存档都要与未打补丁的游戏一致。游戏、DLC 或这个场景的 Mod 变过时，先用未打补丁的游戏重做对照存档。
全部通过才返回 0。
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).parent))
from bench import LOCAL, ROOT  # noqa: E402
from check_update import TESTED, content  # noqa: E402

MADE = LOCAL / 'reference/made_with.json'
MAIN = ['v1841', 'v1880', 'vc1878', 'vcmr1836', 'vcmr1854', 'vcmr1874']


def versions(scene, now):
    """What the final save of a scene depends on."""
    file = scene.get('content')
    mods = [Path(m['path']).name for m in json.loads((ROOT / file).read_text('utf-8')).get('enabledMods', [])] if file else []
    return json.dumps([now['build'], now['dlc'], {m: now['mods'].get(m) for m in mods}], sort_keys=True, ensure_ascii=False)


def run(scene, *configurations):
    out = subprocess.run([sys.executable, ROOT / 'mac/scripts/ab.py', scene, *configurations], capture_output=True, text=True)
    lines = [json.loads(x) for x in (LOCAL / 'ab.jsonl').read_text().splitlines()[-len(configurations):]] if out.returncode in (0, 1) else []
    if len(lines) != len(configurations) or any(r['scene'] != scene for r in lines):
        sys.exit(f'{scene} 没有跑完:\n{out.stdout}{out.stderr}')
    return lines


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('scenes', nargs='*')
    p.add_argument('--features', help='逗号分隔，默认全部')
    p.add_argument('--every', type=int, default=50, help='每几次调用比对一次，默认 50')
    o = p.parse_args()
    if subprocess.run(['pgrep', '-x', 'victoria3'], capture_output=True).returncode == 0:
        sys.exit('游戏正在运行，先退出它。')
    scenes, now = json.loads((LOCAL / 'scenes.json').read_text()), content()
    made = json.loads(MADE.read_text()) if MADE.exists() else {}
    if not made and TESTED.exists():  # references older than this script
        before = json.loads(TESTED.read_text('utf-8'))
        made = {s: versions(scenes[s], before) for s in scenes if (LOCAL / f'reference/{s}.v3').exists()}
    failed = []
    for name in o.scenes or [s for s in MAIN if s in scenes]:
        reference = LOCAL / f'reference/{name}.v3'
        if made.get(name) != versions(scenes[name], now) or not reference.exists():
            print(f'{name}: 用未打补丁的游戏做对照存档', flush=True)
            reference.unlink(missing_ok=True)
            run(name, 'native:')
            made[name] = versions(scenes[name], now)
        MADE.write_text(json.dumps(made, ensure_ascii=False, indent=1))
        only = f'+V3PERF_SHADOW_ONLY={o.features}' if o.features else ''
        rows = run(name, f'checked:V3PERF_SHADOW={o.every}{only}', 'played:V3PERF_TEST_SAVE=2')
        problems, compared = [], {}
        for row in rows:
            log = (LOCAL / 'runs' / row['folder'] / 'v3perf.log').read_text(errors='replace')
            if 'inactive' in log or 'active features' not in log:
                problems.append('补丁没有启用: ' + (re.findall(r'inactive.*', log) or ['见日志'])[0])
            if not row['save'].startswith('identical'):
                problems.append(f'{row["name"]} 的存档: {row["save"]}')
            problems += sorted({m[:150] for m in re.findall(r'\S+ (?:MISMATCH|FAILED).*', log)})[:5]
            for feature, checks, wrong in re.findall(r'\] (\w+) .*?checked=(\d+).*?mismatched=(\d+)', log):
                compared[feature] = int(checks), int(wrong)
        problems += [f'{f}: {w} 处不一致' for f, (_, w) in compared.items() if w]
        saves = LOCAL / 'runs' / rows[1]['folder'] / 'save games'
        files = [saves / 'played.v3', saves / 'whole.v3']
        if not all(f.exists() for f in files) or len({hashlib.sha256(f.read_bytes()).digest() for f in files}) != 1:
            problems.append('两种写法的自动存档不相同')
        for f in saves.glob('*.v3'):
            if f.name.startswith(('played', 'whole')):
                f.unlink()
        print(f'{name}: {"有问题" if problems else "通过"}  比对 {sum(c for c, _ in compared.values()):,} 次，{sum(1 for c, _ in compared.values() if c)} 项；'
              f'{rows[1]["seconds"]:.1f} 秒', *(f'  {x}' for x in problems), sep='\n', flush=True)
        if problems:
            failed.append(name)
    print('全部通过。' if not failed else f'没有通过: {" ".join(failed)}')
    return bool(failed)


if __name__ == '__main__':
    sys.exit(main())
