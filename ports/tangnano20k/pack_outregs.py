"""Work around Apycula using the first cell to pop the second DSP output register."""
from pathlib import Path
from apycula import gowin_pack

path = Path(gowin_pack.__file__)
source = path.read_text()
before = """cell_1_parms['OUT_REG'] = cell_0_parms.pop('OUT1_REG', "0")"""
after = """cell_1_parms['OUT_REG'] = cell_1_parms.pop('OUT1_REG', "0")"""
if before in source:
    exec(compile(source.replace(before, after), str(path), "exec"), vars(gowin_pack))
gowin_pack.main()
