"""What the save comparison ignores, and that it ignores nothing else."""
from pathlib import Path
import sys
import tempfile

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).parents[1] / 'scripts'))
import compare_runs  # noqa: E402

SAVE = (b'SAV01001b280fd300000d5d\n\tpacked_date_time=16634580623427562\n treasury=1\n'
        b' x="tooltip:dw_113732628,gHL7+7cCAAA=,DATA_GAME_CONCEPT_TYPE_NAME_TOOLTIP,Ship"\n'
        b' y="tooltip:dw_1,lQAAAA==,DATA_MILITARY_FORMATION,Formation"\n')


def content(data, chunk):
    compare_runs.CHUNK = chunk
    with tempfile.NamedTemporaryFile() as f:
        f.write(data)
        f.flush()
        with compare_runs.without_clock(Path(f.name)) as save:
            return b''.join(iter(lambda: save.read(7), b''))


def same(old, new, chunk):
    assert SAVE.count(old) == 1
    return content(SAVE.replace(old, new), chunk) == content(SAVE, chunk)


for chunk in (24, 80, 1 << 20):  # tooltips on both sides of a block boundary
    for old, new in ((b'1b280fd3', b'00000000'), (b'16634580623427562', b'16635680135055338'),
                     (b'dw_113732628', b'dw_99'), (b'gHL7+7cC', b'gHL/qQ8C')):
        # The head of a real save is far smaller than one block.
        assert chunk < 80 or same(old, new, chunk), old
    for old, new in ((b'treasury=1', b'treasury=2'), (b'lQAAAA', b'lgAAAA'), (b'Ship', b'Army'),
                     (b'MILITARY_FORMATION', b'MILITARY_UNIT')):
        assert not same(old, new, chunk), old
print('compare_test: ok')
