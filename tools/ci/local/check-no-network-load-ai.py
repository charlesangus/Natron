# Makes Natron load ncnn and OpenVINO the way opening Preferences does, for check-no-network.sh.
import os

import NatronEngine

settings = NatronEngine.natron.getSettings()
enabled = settings.getParam("AIEnabled")
if enabled.getValue():
    enabled.setValue(False)
    enabled.setValue(True)

# The GUI keeps Python's output in its Script Editor, so the result goes to a file.
with open(os.path.join(os.environ["HOME"], "load-ai.txt"), "w") as report:
    report.write("AIEnabled=%s providers=%s\n"
                 % (enabled.getValue(), settings.getParam("AIDetectedProviders").getValue()))
