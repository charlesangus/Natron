# -*- coding: utf-8 -*-
import NatronEngine
# The toolset reads the node graph's selection, which only the GUI has.
import NatronGui

import pyroToolsets


def getIsToolset():
    return True


def getPluginID():
    return "PyroColorSmokeToolset"


def getLabel():
    return "Color Smoke"


def getVersion():
    return 1


def getIconPath():
    return "PyroColorSmoke.png"


def getGrouping():
    return "Pyro"


def getPluginDescription():
    return ("Builds a rising smoke that carries a colour: the Smoke network with a Cd source and a PyroDiffuse blending the colour, the solver advecting and exporting Cd.")


def createInstance(app, group):
    pyroToolsets.build_plume(app, pyroToolsets.COLOR_SMOKE)
