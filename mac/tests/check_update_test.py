"""check_update.py on two small programs that stand for the game before and after an update."""
from pathlib import Path
import contextlib
import io
import subprocess
import sys
import tempfile
import types

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).parents[1] / 'scripts'))
import check_update  # noqa: E402

HEAD = '''
#define F __attribute__((noinline, used))
extern "C" int puts(const char*);
'''
OLD = HEAD + '''
namespace unity_0123456789abcdef0123456789abcdef { F int merged(int a) { return a * 7 + 1; } }
struct Defines { int pad[40]; int limit; long factor; } static defines, other;
namespace { int hidden[64]; }
F int steady(int a) { defines.limit += a; return a / 3 + hidden[5]; }
F int reader() { return defines.limit * 5 + other.limit; }
F int edited(int a) { for (int i = 0; i < a; ++i) puts("round"); return a + defines.limit * 3 + hidden[9] * 11; }
F int caller(int a) { return edited(a) * 2 - 5; }
F int removed(int a) { return a ^ 0x55; }
F int grown(Defines* d) { return d->limit + 3; }
int main(int n, char** v) {
    return steady(n) + reader() + caller(n) + removed(n) + grown(&other) + unity_0123456789abcdef0123456789abcdef::merged(n);
}
'''
NEW = HEAD + '''
int fresh[5000];
F int added(int a) { fresh[a] = a; return fresh[a / 2] * a; }
namespace unity_fedcba9876543210fedcba9876543210 { F int merged(int a) { return a * 7 + 1; } }
struct Extra { long a[90]; } static extra;
struct Defines { int pad[40]; int limit; long factor; } static defines, other;
struct Grown { int pad[41]; int limit; };
namespace { int hidden[64]; }
F int edited(int a) { for (int i = 0; i < a; ++i) puts("round"); added(a); return a + defines.limit * 3 + hidden[9] * 11; }
F int caller(int a) { return edited(a) * 2 - 5; }
F int reader() { return defines.limit * 5 + other.limit; }
F int steady(int a) { defines.limit += a; return a / 3 + hidden[5]; }
F int grown(Grown* d) { return d->limit + 3; }
int main(int n, char** v) {
    extra.a[n] = added(n);
    return steady(n) + reader() + caller(n) + grown((Grown*)&other) + unity_fedcba9876543210fedcba9876543210::merged(n) + (int)extra.a[3];
}
'''


def main():
    with tempfile.TemporaryDirectory() as d:
        folder, builds = Path(d), []
        for name, text in (('old', OLD), ('new', NEW)):
            (folder / f'{name}.cpp').write_text(text)
            subprocess.run(['c++', '-arch', 'arm64', '-O2', '-fno-ipa-cp', '-w', folder / f'{name}.cpp', '-o', folder / name], check=True)
            builds.append(check_update.Build(folder / name))
        old, new = builds
        both = check_update.Comparison(old, new)
        state = lambda name: both.function(name)[0]  # noqa: E731
        steady, reader, edited, caller = '_Z6steadyi', '_Z6readerv', '_Z6editedi', '_Z6calleri'
        removed, merged = '_Z7removedi', '_ZN38unity_0123456789abcdef0123456789abcdef6mergedEi'
        states = [state(n) for n in (steady, reader, edited, caller, removed, merged)]
        assert states == ['same', 'same', 'changed', 'same', 'gone', 'renamed'], states
        assert old.find(steady)[0] != new.find(steady)[0], 'the test should move it'
        assert both.deeper(caller) == {edited} and not both.deeper(steady)
        # The offset of a member moved: that is a change, and must not pass for a new address.
        assert old.code(old.find('_Z5grownP7Defines')[0][0])[0] != new.code(new.find('_Z5grownP5Grown')[0][0])[0]
        data = {steady: list(old.code(old.find(steady)[0][0])[1].values()), edited: list(old.code(old.find(edited)[0][0])[1].values())}
        assert data[steady]
        inside = old.find(edited)[0][0] + 12
        start = old.find(steady)[0][0]
        found = both.addresses([*data[steady], start, start + 8, inside, old.find(removed)[0][0]])
        moved = list(new.code(new.find(steady)[0][0])[1].values())
        for a, b in zip(data[steady], moved):
            assert found[a][:2] == (b, 'sure') and a != b, (hex(a), found[a])
        assert found[start][:2] == (new.find(steady)[0][0], 'sure') and found[start + 8][0] == found[start][0] + 8
        assert found[inside][1] != 'sure' and found[old.find(removed)[0][0]][1] == 'lost'

        # The whole way: a source file is brought up to date, what cannot be is reported.
        sources = folder / 'src'
        sources.mkdir()
        (sources / 'a.cpp').write_text(f'f("_{steady}"); at({data[steady][0]:#x}); at({start + 8:#x});\ng("_{merged[:10]}"\n  "{merged[10:]}");')
        (sources / 'b.cpp').write_text(f'f("_{edited}"); f("_{removed}");')
        o = types.SimpleNamespace(old=folder / 'old', new=folder / 'new', sources=sources, command='apply', all=False)
        with contextlib.redirect_stdout(io.StringIO()) as out:
            assert check_update.compare(o)
        text = (sources / 'a.cpp').read_text()
        assert f'at({moved[0]:#x}); at({found[start + 8][0]:#x})' in text and 'fedcba' in text and '012345' not in text, text
        assert '变了' in out.getvalue() and '没有了' in out.getvalue() and '只需换地址或名字: 1 个文件  a.cpp' in out.getvalue(), out.getvalue()
        o.old, o.command = folder / 'new', 'report'
        with contextlib.redirect_stdout(io.StringIO()) as out:
            check_update.compare(o)
        assert '不认识' in out.getvalue() and '不用改: 1 个文件' in out.getvalue(), out.getvalue()  # b.cpp still names what is gone
    print('check_update_test: fine')


if __name__ == '__main__':
    main()
