#!/usr/bin/env python3
"""Outline repair for a painted battle background strip (hns622): see repair().
Used once on art/strips/CaveModern_top.png, rows 0-31, with the rows below
it set to its last row and changes of under 4 pixels dropped."""
import sys, numpy as np
from PIL import Image
from scipy import ndimage as nd
LIGHT=(1,2,3,6,7)
def repair(a, mask):
    """a: index array; mask: where changes are allowed. Returns new array.
    1. thin runs of colour 5 (the dark of the cave mouths, which the import
       also gave to the painting's dark lines) become colour 4, the outline's.
    2. gaps in an outline along a cave mouth's edge are bridged."""
    b=a.copy()
    five=(a==5)
    opened=nd.binary_opening(five, structure=np.ones((3,3),bool))
    big=nd.binary_dilation(opened, structure=np.ones((3,3),bool)) & five   # blobs with their rims
    thin=five & ~big
    b[thin & mask]=4
    # bridge: edge pixels of big-5 regions beside a light colour, grown from existing 4
    light=np.isin(b,LIGHT)
    edge=(b==5) & nd.binary_dilation(light, structure=np.ones((3,3),bool))
    line=(b==4)
    for _ in range(10):
        grow=nd.binary_dilation(line, structure=np.ones((3,3),bool)) & edge & mask & ~line
        if not grow.any(): break
        line|=grow
    b[line & (a==5) & mask]=4
    return b
