# This file is part of Natron <https://natrongithub.github.io/>,
# (C) 2018-2023 The Natron developers
# (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat

import NatronEngine
from NatronGui import *


def getPluginID():
    return "fr.inria.ZMask"


def createInstance(app, group):
    natron.setStatus("ok")
