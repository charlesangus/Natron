"""Docs screenshot: step 4 of the first comp (see _firstcomp.py), the whole window."""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

try:
    import _docshot as ds
    import _firstcomp

    ds.run(app, _firstcomp.build(4))
except Exception:
    import traceback
    sys.stderr.write(traceback.format_exc())
    sys.stderr.flush()
    os._exit(1)
