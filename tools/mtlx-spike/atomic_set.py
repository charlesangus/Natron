#!/usr/bin/env python3
# Usage: atomic_set.py <MaterialX resources dir holding libraries/> [--list]
#
# Loads the MaterialX data libraries from <dir>/libraries, follows every nodegraph-implemented nodedef
# into its graph recursively, and prints the atomic nodedefs (those implemented only per shading
# language) that the worked examples and the whole library reduce to, grouped by nodegroup.
import argparse
import collections
import sys

import MaterialX as mx

EXAMPLES = [
    "ND_standard_surface_surfaceshader",
    "ND_UsdPreviewSurface_surfaceshader",
    "ND_checkerboard_color3",
    "ND_open_pbr_surface_surfaceshader",
]


def load(resources):
    doc = mx.createDocument()
    search = mx.FileSearchPath(resources)
    mx.loadLibraries(["libraries"], search, doc)
    return doc


class Expander:
    def __init__(self, doc):
        self.doc = doc
        self.memo = {}
        self.unresolved = collections.Counter()
        self.no_impl = set()

    def kind(self, nodedef):
        impl = nodedef.getImplementation()
        if impl is None:
            return "none"
        if impl.isA(mx.NodeGraph):
            return "graph"
        return "atomic"

    def expand(self, nodedef, stack=()):
        name = nodedef.getName()
        if name in self.memo:
            return self.memo[name]
        if name in stack:
            raise RuntimeError("cycle through " + " -> ".join(stack + (name,)))
        kind = self.kind(nodedef)
        if kind == "atomic":
            result = {name}
        elif kind == "none":
            self.no_impl.add(name)
            result = {name}
        else:
            result = set()
            graph = nodedef.getImplementation()
            for node in graph.getNodes():
                inner = node.getNodeDef()
                if inner is None:
                    self.unresolved[node.getCategory() + ":" + node.getType()] += 1
                    continue
                result |= self.expand(inner, stack + (name,))
        self.memo[name] = result
        return result


def by_group(doc, names):
    groups = collections.defaultdict(list)
    for name in sorted(names):
        nd = doc.getNodeDef(name)
        groups[nd.getNodeGroup() or "(none)"].append(name)
    return groups


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("resources")
    parser.add_argument("--list", action="store_true", help="print every atomic nodedef of the library")
    args = parser.parse_args()

    doc = load(args.resources)
    ex = Expander(doc)
    nodedefs = doc.getNodeDefs()
    kinds = collections.Counter(ex.kind(nd) for nd in nodedefs)
    print("MaterialX", mx.getVersionString(), "nodedefs", len(nodedefs), dict(kinds))

    for name in EXAMPLES:
        nd = doc.getNodeDef(name)
        if nd is None:
            print("\n%s: missing" % name)
            continue
        atoms = ex.expand(nd)
        print("\n%s (%s): %d atomic nodedefs" % (name, ex.kind(nd), len(atoms)))
        for group, items in sorted(by_group(doc, atoms).items()):
            print("  %-14s %3d  %s" % (group, len(items), " ".join(items)))

    library = set()
    for nd in nodedefs:
        library |= ex.expand(nd)
    atomic_total = sorted(n for n in library if ex.kind(doc.getNodeDef(n)) == "atomic")
    print("\nlibrary: %d atomic nodedefs reached from %d nodedefs" % (len(atomic_total), len(nodedefs)))
    categories = collections.Counter(doc.getNodeDef(n).getNodeString() for n in atomic_total)
    print("library: %d atomic node categories" % len(categories))
    groups = by_group(doc, atomic_total)
    for group, items in sorted(groups.items(), key=lambda kv: -len(kv[1])):
        cats = sorted({doc.getNodeDef(n).getNodeString() for n in items})
        print("  %-16s %3d nodedefs, %2d categories: %s" % (group, len(items), len(cats), " ".join(cats)))
    if ex.no_impl:
        print("\nnodedefs with no implementation for any target: %d: %s" % (len(ex.no_impl), " ".join(sorted(ex.no_impl))))
    if ex.unresolved:
        print("\ngraph nodes with no matching nodedef: %s" % dict(ex.unresolved))
    if args.list:
        print("\n".join(atomic_total))
    return 0


if __name__ == "__main__":
    sys.exit(main())
