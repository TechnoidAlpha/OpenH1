"""Bake local material references. Height is carried separately from foliage coverage."""
import numpy as np
from PIL import Image


def bake(source, family, size, seed):
    """Return albedo + height/coverage, tangent normal, and occlusion/roughness/height."""
    rng = np.random.default_rng(seed)
    width, height = size
    src = Image.fromarray(np.asarray(source, 'uint8'))
    rgba = np.asarray(src.resize(size, Image.Resampling.LANCZOS), 'f') / 255
    rgb = rgba[:, :, :3]
    luma = rgb @ np.array([.24, .65, .11], 'f')

    def noise(x, y=None):
        # Repeat one row/column beyond the edges for continuous interpolation.
        field = rng.standard_normal((y or x, x), dtype=np.float32)
        tile = Image.fromarray(np.pad(field, 2, mode='wrap'))
        return np.asarray(tile.resize(size, Image.Resampling.BICUBIC, box=(2,2,2+x,2+(y or x))))

    def sat(x):
        return np.clip(x, 0, 1)

    grain = noise(width//2, height//2)
    fleck = noise(width//6, height//6)
    if family == 'bark':
        bark = noise(65, 14) + .41*noise(145, 28) + .17*noise(317, 75)
        cavity = np.exp(-abs(bark)*5) * sat(.70+noise(24, 15)*.39)
        relief = .39*luma+.36+.057*bark-.19*cavity+.027*noise(278,54)
        rough = .77+.12*cavity
    elif family == 'leaf':
        cavity = sat(.42-luma)
        relief = .55*luma + .28
        rough = .53 + .19*luma
    else:
        cliff = family == 'cliff'
        mass = noise(10, 13) + .39*noise(23, 32)
        shelf = noise(15, 53 if cliff else 19)+.48*mass+.16*noise(62,81)+.054*fleck
        detail = noise(67, 97)+.32*noise(138,213)
        cavity = np.exp(-abs(shelf)*10)*sat(.35+.46*mass+.24*detail)
        relief = .34+.38*luma+.068*mass+.044*detail+.05*np.tanh(4*shelf)-.155*cavity
        rough = .755+.11*cavity-.08*sat(detail)
    relief = sat(relief+.019*fleck+.011*grain)
    occlusion = sat(1-.34*cavity+.039*fleck)
    rough = sat(rough+.046*grain+.03*fleck)
    rgb = sat(rgb*(occlusion+.045*grain+.16*(relief-.45))[:, :, None])
    dx, dy = [(np.roll(relief, 1, axis=i)-np.roll(relief, -1, axis=i))*3.4 for i in [1,0]]
    n = np.stack((dx, dy, np.ones_like(dx)), axis=2)
    n /= np.linalg.norm(n, axis=2, keepdims=True)
    # Bark is alpha-tested in the recorded draw too. Never put a
    # displacement signal in a tree's coverage channel.
    alpha = np.ones_like(relief) if family == 'bark' else rgba[:,:,3] if family == 'leaf' else relief
    return tuple(np.rint(sat(a)*255).astype('u1') for a in
                 [np.dstack((rgb,alpha)), .5+.5*n, np.dstack((occlusion,rough,relief))])
