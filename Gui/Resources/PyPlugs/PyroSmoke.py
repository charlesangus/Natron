# -*- coding: utf-8 -*-
import NatronEngine
# The toolset reads the node graph's selection, which only the GUI has.
import NatronGui

import pyroToolsets


def getIsToolset():
    return True


def getPluginID():
    return "PyroSmokeToolset"


def getLabel():
    return "Smoke"


def getVersion():
    return 1


def getIconPath():
    return "PyroSmoke.png"


def getGrouping():
    return "Pyro"


def getPluginDescription():
    return ("Builds a rising smoke: a sphere, or the selected node, emitting density and temperature into a PyroSolver with PyroBuoyancy, PyroDissipate and PyroDisturb on its Forces input, cached by a GeoFileCache and turned into a USD volume bound to a USDVolumeMaterial that scatters and gives off no light.")


def createInstance(app, group):
    pyroToolsets.build_plume(app, pyroToolsets.SMOKE)
