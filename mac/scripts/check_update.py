#!/usr/bin/env python3
"""游戏或 Mod 更新后，查出补丁里哪些地方要改。步骤见 mac/docs/UPDATING.md。

  check_update.py              比较补丁所针对的旧版与现在装着的游戏，按源文件列出结果
  check_update.py apply        另外把能确定的新地址和新名字写进 mac/src
  check_update.py diff 函数名   显示一个函数新旧反汇编的差别（名字可以是 C++ 名字的一部分）
  check_update.py keep         把现在的游戏程序留一份在 .local/builds/（同一磁盘上不占空间），供以后比较
  check_update.py record       记下现在的游戏、DLC 和 Mod 版本（mac/tested.json），测试全部通过后才用

源码依赖游戏的两类东西：按名字找的函数，和写死的链接地址。函数的机器码去掉“搬了位置”造成的
差别后逐条比较；写死的地址由没有变的函数推出它在新版里的位置。
"""
import argparse
import bisect
import collections
import contextlib
import difflib
import io
import json
import mmap
from pathlib import Path
import re
import struct
import subprocess
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).parent))
import disasm  # noqa: E402
import play  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
LOCAL, SOURCES, TESTED = ROOT / '.local', ROOT / 'mac/src', ROOT / 'mac/tested.json'
BUILDS = LOCAL / 'builds'
NAME, ADDRESS = re.compile(r'"_(_Z[\w.$]+)"'), re.compile(r'\b0x(10[0-9a-f]{7})\b')
JOINT = re.compile(r'"\s*"')  # between two parts of one string
UNITY = re.compile(r'unity_[0-9a-f]{32}')
BASE = 0x100000000
SCRATCH = range(19)  # registers a call does not preserve


class Build:
    """One arm64 game binary: its functions by name, and their code without what linking changes."""

    def __init__(self, path):
        self.path = Path(path)
        self.uuid = play.game_uuid(self.path)
        with self.path.open('rb') as f:
            self.data = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        thin = self.data[:4] == b'\xcf\xfa\xed\xfe'
        self.offset = 0 if thin else disasm.arm64_slice(self.data)[0]
        count, = struct.unpack_from('<I', self.data, self.offset + 16)
        at = self.offset + 32
        for _ in range(count):
            command, size = struct.unpack_from('<II', self.data, at)
            if command == 0x19 and self.data[at + 8:at + 24].rstrip(b'\0') == b'__TEXT':
                begin, length = struct.unpack_from('<QQ', self.data, at + 24)
            if command == 2:
                symbols, many, strings, room = struct.unpack_from('<IIII', self.data, at + 8)
            at += size
        self.end = begin + length
        text = self.data[self.offset + strings:self.offset + strings + room]
        self.names, self.places = {}, collections.defaultdict(list)  # address: name, name: addresses
        for start, kind, section, _, value in struct.iter_unpack('<IBBHQ', self.data[self.offset + symbols:self.offset + symbols + many * 16]):
            if section and not kind & 0xe0 and value:
                name = text[start + 1:text.index(b'\0', start)].decode('utf-8', 'replace')
                self.names.setdefault(value, name)
                self.places[name].append(value)
        self.starts = sorted(a for a in self.names if a < self.end)
        self.unity = collections.defaultdict(list)
        for name in self.places:
            if 'unity_' in name:
                self.unity[UNITY.sub('unity_', name)].append(name)
        self.cache = {}

    def find(self, name):
        """The addresses of a function, and the name it has here: names of files merged for compiling
        contain a number that can change with every build."""
        if name in self.places:
            return self.places[name], name
        others = self.unity.get(UNITY.sub('unity_', name), []) if 'unity_' in name else []
        return (self.places[others[0]], others[0]) if len(others) == 1 else ([], name)

    def around(self, address):
        i = bisect.bisect_right(self.starts, address) - 1
        return self.starts[i], self.starts[i + 1] if i + 1 < len(self.starts) else self.end

    def label(self, address):
        if address >= self.end:
            return ''
        start, _ = self.around(address)
        return f'{UNITY.sub("unity_", self.names[start])}+{address - start:#x}'

    def code(self, start):
        """(instructions, addresses): the instructions with calls by name and without the addresses of
        data, and the data addresses by the position of the instruction that completes them."""
        if start in self.cache:
            return self.cache[start]
        end = self.around(start)[1]
        words = struct.unpack_from(f'<{(end - start) // 4}I', self.data, self.offset + start - BASE)
        out, data, page = [], {}, {}
        for i, w in enumerate(words):
            pc, rd, rn = start + i * 4, w & 31, w >> 5 & 31
            if w & 0x7c000000 == 0x14000000:  # a call or jump
                to = pc + (((w & 0x3ffffff) ^ 0x2000000) - 0x2000000) * 4
                out.append(w if start <= to < end else (w >> 31, self.label(to)))
                for r in SCRATCH:
                    page.pop(r, None)
            elif w & 0x9f000000 == 0x90000000:  # the page of an address
                pages = (((w >> 5 & 0x7ffff) << 2 | w >> 29 & 3) ^ 0x100000) - 0x100000
                page[rd] = (pc & ~0xfff) + pages * 4096
                out.append(0x90000000 | rd)
            elif w & 0xffc00000 == 0x91000000 and rn in page:
                data[i] = page[rn] + (w >> 10 & 0xfff)
                out.append(w & ~0x3ffc00)
                page.pop(rd, None)
            elif w & 0x3b000000 == 0x39000000 and rn in page:
                data[i] = page[rn] + ((w >> 10 & 0xfff) << (4 if w >> 26 & 1 and w >> 23 & 1 else w >> 30))
                out.append(w & ~0x3ffc00)
                if w >> 22 & 3 and not w >> 26 & 1:
                    page.pop(rd, None)
            else:
                out.append(w)
                store = w & 0x0a000000 == 0x08000000 and not w >> 22 & (3 if w & 0x38000000 == 0x38000000 else 1)
                jump = w & 0x1c000000 == 0x14000000
                if not store and not jump:
                    page.pop(rd, None)
                    if w & 0x3a000000 == 0x28000000:  # a load of two registers
                        page.pop(w >> 10 & 31, None)
                if w & 0xfffffc1f in (0xd65f0000, 0xd63f0000, 0xd61f0000):  # ret, blr, br
                    for r in SCRATCH:
                        page.pop(r, None)
        self.cache[start] = out, data
        return self.cache[start]

    def calls(self, start):
        return [x[1] for x in self.code(start)[0] if isinstance(x, tuple)]


def same(old, a, new, b):
    return old.code(a)[0] == new.code(b)[0]


def references(build, targets):
    """Which instructions of a build form the wanted data addresses."""
    tool, source = LOCAL / 'refs', Path(__file__).with_name('refs.c')
    if not tool.exists() or tool.stat().st_mtime < source.stat().st_mtime:
        LOCAL.mkdir(exist_ok=True)
        subprocess.run(['clang', '-O2', source, '-o', tool], check=True)
    out = subprocess.run([tool, build.path, str(build.offset), str(build.starts[-1] - BASE & ~3), str(BASE)],
                         input='\n'.join(f'{t:x}' for t in sorted(targets)), capture_output=True, text=True, check=True).stdout
    found = collections.defaultdict(list)
    for line in out.splitlines():
        pc, to = (int(x, 16) for x in line.split())
        found[to].append(pc)
    return found


class Comparison:
    def __init__(self, old, new):
        self.old, self.new = old, new
        self.pairs = {}

    def partner(self, start):
        """The same function in the new build, if its code did not change."""
        if start not in self.pairs:
            name = self.old.names[start]
            places = self.new.find(name)[0]
            twins = [p for p in places if same(self.old, start, self.new, p)]
            # Several functions can have the same name; then their order tells them apart.
            mine = self.old.places[name]
            if len(twins) > 1 and len(mine) == len(places) and places[mine.index(start)] in twins:
                twins = [places[mine.index(start)]]
            self.pairs[start] = twins[0] if len(twins) == 1 else None
        return self.pairs[start]

    def function(self, name):
        """(state, remark) of a function the source asks for by name."""
        before, after = self.old.find(name)[0], self.new.find(name)
        if not before:
            return 'unknown', '旧版里也没有这个名字'
        if not after[0]:
            return 'gone', ''
        if not any(self.partner(b) for b in before):
            sizes = [self.old.around(before[0]), self.new.around(after[0][0])]
            return 'changed', f'{sizes[0][1] - sizes[0][0]} → {sizes[1][1] - sizes[1][0]} 字节'
        return ('renamed', after[1]) if after[1] != name else ('same', '')

    def deeper(self, name):
        """Changed functions that an unchanged one calls."""
        changed = set()
        for start in self.old.find(name)[0]:
            for call in self.old.calls(start):
                callee = call.rsplit('+', 1)[0]
                if call.endswith('+0x0') and self.function(callee)[0] in ('changed', 'gone'):
                    changed.add(callee)
        return changed

    def addresses(self, wanted):
        """{old address: (new address or None, how sure, remark)}"""
        result, data = {}, []
        for a in wanted:
            if a == BASE:
                result[a] = a, 'sure', ''
            elif a >= self.old.end and a in self.old.names:
                places = self.new.find(self.old.names[a])[0]
                result[a] = (places[0], 'sure', '') if len(places) == 1 else (None, 'lost', self.old.names[a])
            elif a >= self.old.end or a < self.old.starts[0]:
                data.append(a)
            else:
                result[a] = self.code_address(a)
        found = references(self.old, data) if data else {}
        for a in data:
            votes = collections.Counter()
            for pc in found.get(a, [])[:400]:
                start = self.old.around(pc)[0]
                index, twin = (pc - start) // 4, self.partner(start)
                if twin and self.old.code(start)[1].get(index) == a:
                    votes[self.new.code(twin)[1].get(index)] += 1
                if sum(votes.values()) >= 12:
                    break
            if len(votes) == 1:
                result[a] = next(iter(votes)), 'sure', f'{sum(votes.values())} 处一致'
            elif votes:
                result[a] = votes.most_common(1)[0][0], 'guess', '各处推出的地址不一致: ' + ', '.join(f'{k:#x}×{v}' for k, v in votes.items() if k)
            else:
                result[a] = None, 'lost', f'引用它的 {len(found.get(a, []))} 处代码都变了' if found.get(a) else '找不到引用它的代码'
        return result

    def code_address(self, a):
        start = self.old.around(a)[0]
        name, twin = self.old.names[start], self.partner(start)
        if twin:
            return twin + a - start, 'sure', ''
        places = self.new.find(name)[0]
        if not places:
            return None, 'lost', f'所在函数没有了: {name}'
        # The function changed: look for the instructions around the place.
        before, i = self.old.code(start)[0], (a - start) // 4
        for reach in (8, 5, 3):
            low = max(0, i - reach)
            piece = before[low:i + reach]
            hits = [p + 4 * (k + i - low) for p in places for k in range(len(self.new.code(p)[0]) - len(piece) + 1)
                    if self.new.code(p)[0][k:k + len(piece)] == piece]
            if len(hits) == 1:
                return hits[0], 'guess', f'所在函数变了，按前后指令推测: {name}'
        return None, 'lost', f'所在函数变了: {name}'


def readable(names):
    names = list(names)
    text = subprocess.run(['c++filt'], input='\n'.join('_' + n for n in names), text=True, capture_output=True, check=True).stdout
    return dict(zip(names, text.splitlines()))


def names_in(file):
    """The mangled names a source file asks for, also those put together by a macro."""
    text = file.read_text('utf-8')
    if '#define' in text:
        whole = subprocess.run(['c++', '-std=c++20', '-arch', 'arm64', '-E', file], capture_output=True, text=True, check=True).stdout
        text, inside = '', False
        for line in whole.splitlines():
            if m := re.match(r'# \d+ "([^"]*)"', line):
                inside = m[1] == str(file)
            elif inside:
                text += line + '\n'
    return sorted(set(NAME.findall(JOINT.sub('', text))))


def supported():
    """The build the source is made for: the kept copy whose UUID the source names."""
    uuid = play.supported_uuid(play.SOURCE)
    for path in BUILDS.glob('*/victoria3'):
        if play.game_uuid(path) == uuid:
            return path
    if play.game_uuid(play.EXE) == uuid:
        return play.EXE
    raise SystemExit(f'.local/builds/ 里没有补丁所针对的旧版（UUID {uuid.hex()}）。\n'
                     '在 Steam 的“属性 → 测试版”里换回旧版本，运行 check_update.py keep，再换回新版。')


def content():
    """What the tests ran with: the game, its DLC, and the mods of .local/content/*.json."""
    manifest = (play.GAME.parents[1] / f'appmanifest_{play.APP_ID}.acf').read_text('utf-8')
    settings = json.loads((play.GAME / 'launcher/launcher-settings.json').read_text('utf-8-sig'))
    mods = {}
    for file in sorted((LOCAL / 'content').glob('*.json')):
        for mod in json.loads(file.read_text('utf-8')).get('enabledMods', []):
            folder = Path(mod['path'])
            about = folder / '.metadata/metadata.json'
            if about.is_file():
                about = json.loads(about.read_text('utf-8-sig'))
                files = [f for f in folder.rglob('*') if f.is_file()]
                mods[folder.name] = {'name': about.get('name'), 'version': about.get('version'), 'files': len(files),
                                     'bytes': sum(f.stat().st_size for f in files)}
    return {'game': settings['rawVersion'], 'build': re.search(r'"buildid"\s+"(\d+)"', manifest)[1],
            'uuid': play.game_uuid(play.EXE).hex(), 'dlc': sorted(d.name for d in (play.GAME / 'game/dlc').iterdir() if d.is_dir()),
            'mods': mods}


def report_content():
    if not TESTED.exists():
        return
    before, now = json.loads(TESTED.read_text('utf-8')), content()
    lines = [f'  游戏: {before["game"]} ({before["build"]}) → {now["game"]} ({now["build"]})'] if before['build'] != now['build'] else []
    lines += [f'  新 DLC: {d}' for d in now['dlc'] if d not in before['dlc']] + [f'  少了 DLC: {d}' for d in before['dlc'] if d not in now['dlc']]
    for key in sorted(before['mods'].keys() | now['mods'].keys()):
        a, b = before['mods'].get(key), now['mods'].get(key)
        if a != b:
            what = lambda m: f'{m["version"]}, {m["files"]} 个文件, {m["bytes"]} 字节' if m else '没有'  # noqa: E731
            lines.append(f'  Mod {(b or a)["name"]}: {what(a)} → {what(b)}')
    print('与上次测试时相比:' if lines else '游戏、DLC 和 Mod 与上次测试时相同。', *lines, sep='\n')


def compare(o):
    old, new = Build(o.old or supported()), Build(o.new or play.EXE)
    if not o.old and not o.new:
        report_content()
        if old.uuid == new.uuid:
            print('游戏程序没有变，C++ 代码不用改。' + ('' if o.all else '（加 --all 仍然逐项比较）'))
            if not o.all:
                return 0
    both, used = Comparison(old, new), {}
    for file in sorted(Path(o.sources).glob('*.[ch]pp')):
        text = file.read_text('utf-8')
        used[file] = names_in(file), sorted({int(a, 16) for a in ADDRESS.findall(text)})
    states = {name: both.function(name) for names, _ in used.values() for name in names}
    places = both.addresses({a for _, addresses in used.values() for a in addresses})
    inside = {name: both.deeper(name) for name, (state, _) in states.items() if state in ('same', 'renamed')} if old.uuid != new.uuid or o.all else {}
    title = readable({*states, *(x for s in inside.values() for x in s)})
    show = lambda name: f'{title[name][:150]}'  # noqa: E731
    clean, moved, work = [], [], 0
    for file, (names, addresses) in used.items():
        lines, plain = [], False
        for name in names:
            state, remark = states[name]
            if state in ('changed', 'gone', 'unknown'):
                lines.append(f'  {dict(changed="变了  ", gone="没有了", unknown="不认识")[state]} {show(name)}  {remark}')
            elif inside.get(name):
                lines.append(f'  间接   {show(name)[:90]} 没变，但它调用的变了: ' + '; '.join(show(x)[:70] for x in sorted(inside[name])[:4])
                             + (f' 等 {len(inside[name])} 个' if len(inside[name]) > 4 else ''))
            plain |= state == 'renamed'
        for a in addresses:
            to, sure, remark = places[a]
            if sure != 'sure':
                lines.append(f'  地址   {a:#x} → {f"{to:#x}（推测）" if to else "?"}  {remark}')
            plain |= sure == 'sure' and to != a
        if lines:
            work += 1
            print(f'\n{file.name}{"（另有地址或名字可自动更新）" if plain else ""}', *lines, sep='\n')
        else:
            (moved if plain else clean).append(file.name)
    print(f'\n要看代码: {work} 个文件（上面列出的）')
    print(f'只需换地址或名字: {len(moved)} 个文件  {" ".join(moved)}')
    print(f'不用改: {len(clean)} 个文件')
    if new.uuid != old.uuid:
        print('新的 kGameUuid: ' + ', '.join(f'0x{b:02x}' for b in new.uuid))
    if o.command == 'apply':
        rename = {UNITY.search(name)[0][6:]: UNITY.search(remark)[0][6:] for name, (state, remark) in states.items() if state == 'renamed'}
        known = {a: to for a, (to, sure, _) in places.items() if sure == 'sure'}
        for file in used:
            text = file.read_text('utf-8')
            fresh = ADDRESS.sub(lambda m: f'{known.get(int(m[1], 16), int(m[1], 16)):#x}', text)
            for before, after in rename.items():
                fresh = fresh.replace(before, after)
            if fresh != text:
                file.write_text(fresh, 'utf-8')
                print(f'已更新 {file.name}')
    return bool(work or moved)


def listing(build, name):
    disasm.EXE, disasm.INDEX = build.path, LOCAL / f'symbols-{build.uuid.hex()[:8]}.pickle'
    off, addresses, mangled, names = disasm.load()
    i = disasm.bisect.bisect_right(addresses, build.find(name)[0][0]) - 1 if build.find(name)[0] else disasm.resolve(name, addresses, names)
    with contextlib.redirect_stdout(io.StringIO()) as out:
        disasm.show(i, off, addresses, names, 0x8000)
    start, lines = addresses[i], []
    for line in out.getvalue().splitlines()[1:]:
        line = re.sub(r'^\s*[0-9a-f]+: ', '', line)
        line = re.sub(r'\b1[0-9a-f]{8}\b', lambda m: f'+{int(m[0], 16) - start:#x}' if start <= int(m[0], 16) < addresses[i + 1] else 'DATA', line)
        lines.append(UNITY.sub('unity_', line))
    return lines


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('command', nargs='?', default='report', choices=['report', 'apply', 'diff', 'keep', 'record'])
    p.add_argument('name', nargs='?')
    p.add_argument('--old', type=Path, help='旧版游戏程序，默认按源码里的 UUID 在 .local/builds/ 里找')
    p.add_argument('--new', type=Path, help='新版游戏程序，默认是 Steam 里装着的')
    p.add_argument('--sources', default=SOURCES, help=argparse.SUPPRESS)
    p.add_argument('--all', action='store_true', help='游戏没变也逐项比较')
    o = p.parse_args()
    if o.command == 'keep':
        folder = BUILDS / play.game_uuid(play.EXE).hex()[:8]
        folder.mkdir(parents=True, exist_ok=True)
        subprocess.run(['cp', '-c', play.EXE, folder / 'victoria3'], check=True)
        print(f'已保存到 {folder.relative_to(ROOT)}')
        return 0
    if o.command == 'record':
        TESTED.write_text(json.dumps(content(), ensure_ascii=False, indent=1) + '\n', 'utf-8')
        print(f'已写入 {TESTED.relative_to(ROOT)}')
        return 0
    if o.command == 'diff':
        old, new = Build(o.old or supported()), Build(o.new or play.EXE)
        print(*difflib.unified_diff(listing(old, o.name), listing(new, o.name), '旧版', '新版', lineterm='', n=4), sep='\n')
        return 0
    return compare(o)


if __name__ == '__main__':
    sys.exit(main())
