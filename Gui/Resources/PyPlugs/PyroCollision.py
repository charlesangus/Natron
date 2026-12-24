# -*- coding: utf-8 -*-
import NatronEngine
# The toolset reads the node graph's selection, which only the GUI has.
import NatronGui

import pyroToolsets


def getIsToolset():
    return True


def getPluginID():
    return "PyroCollisionToolset"


def getLabel():
    return "Collision"


def getVersion():
    return 1


def getIconPath():
    return "PyroCollision.png"


def getGrouping():
    return "Pyro"


def getPluginDescription():
    return ("Makes the selected PyroSolver collide: a VDBFromPolygons converts what its Collision input had, or a cube placed above the source, into a distance field on that input.")


def createInstance(app, group):
    pyroToolsets.add_collision(app)
