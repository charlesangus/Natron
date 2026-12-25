# -*- coding: utf-8 -*-
import NatronEngine
# The toolset reads the node graph's selection, which only the GUI has.
import NatronGui

import pyroToolsets


def getIsToolset():
    return True


def getPluginID():
    return "PyroExplosionToolset"


def getLabel():
    return "Explosion"


def getVersion():
    return 1


def getIconPath():
    return "PyroExplosion.png"


def getGrouping():
    return "Pyro"


def getPluginDescription():
    return ("Builds an explosion: a sphere, or the selected node, emitting hot flame for frames 1 to 3 into a PyroSolver whose flame expands fast and leaves thick smoke, with PyroBuoyancy, PyroDissipate, PyroDisturb, PyroShred and PyroSharpen on its Forces input. After the GeoFileCache a VolumeWrangle and a VolumeBlur make a blurred copy of the flame, the scatter field, and the USDVolumeMaterial glows as a blackbody plus that scattered light.")


def createInstance(app, group):
    pyroToolsets.build_plume(app, pyroToolsets.EXPLOSION)
