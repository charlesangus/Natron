# -*- coding: utf-8 -*-
import NatronEngine
# The toolset reads the node graph's selection, which only the GUI has.
import NatronGui

import pyroToolsets


def getIsToolset():
    return True


def getPluginID():
    return "PyroCacheToolset"


def getLabel():
    return "Cache"


def getVersion():
    return 1


def getIconPath():
    return "PyroCache.png"


def getGrouping():
    return "Pyro"


def getPluginDescription():
    return ("Inserts a GeoFileCache after the selected PyroSolver: the nodes that read the solver read the cache instead.")


def createInstance(app, group):
    pyroToolsets.add_cache(app)
