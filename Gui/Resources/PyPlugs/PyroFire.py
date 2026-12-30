# -*- coding: utf-8 -*-
import NatronEngine
# The toolset reads the node graph's selection, which only the GUI has.
import NatronGui

import pyroToolsets


def getIsToolset():
    return True


def getPluginID():
    return "PyroFireToolset"


def getLabel():
    return "Fire"


def getVersion():
    return 1


def getIconPath():
    return "PyroFire.png"


def getGrouping():
    return "Pyro"


def getPluginDescription():
    return ("Builds a fire: a sphere, or the selected node, emitting flame and temperature into a PyroSolver that burns the flame into smoke, with PyroBuoyancy, PyroDissipate cooling the temperature and PyroTurbulence on its Forces input, cached by a GeoFileCache and turned into a USD volume whose USDVolumeMaterial glows as a blackbody from the temperature, plus the flame.")


def createInstance(app, group):
    pyroToolsets.build_plume(app, pyroToolsets.FIRE)
