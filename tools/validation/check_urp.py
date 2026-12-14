"""Check physical controls and backend agreement in deterministic URP captures."""
import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image


LAB_PBR_SUITES = ('materials', 'inset', 'contact', 'paths')


def region(image, x0, y0, x1, y1):
    h, w = image.shape[:2]
    return image[round(y0 * h):round(y1 * h), round(x0 * w):round(x1 * w)]


def check_columns(images):
    def column(key, depth, x0=.45, x1=.55):
        # The visible top of source water is at 8/9, the receiver at +.005.
        linear = max(0, depth - 1 / 9 - .005) / 16
        expected = 255 * (1.055 * linear ** (1 / 2.4) - .055) if linear else 0
        patch = region(images[key], x0, .4, x1, .6)
        if np.percentile(np.abs(patch - expected), 98) > 1.5:
            raise ValueError(f'{key} water column at x={x0} disagrees with {depth} contiguous blocks')

    for key in ('full-depth', 'depth-forward', 'relit'):
        column(key, 6)
        if np.abs(images[key] - images['full-depth']).mean() > .1:
            raise ValueError(f'{key} changed the reconstructed water surface')
    column('gap', 2)
    column('drained', 0)
    column('mixed-depth', 1, .18, .29)
    column('mixed-depth', 6, .47, .53)
    column('mixed-depth', 3, .65, .75)
    if images['sky-wet'].mean() < 150 or images['roof'].mean() > 2 or images['emissive'].mean() < 160:
        raise ValueError('The roof must block skylight while the submerged lantern retains block light')
    lit = images['sun-floor'] - images['sun-shift']
    dark = images['sheltered'] - images['sheltered-shift']
    if lit[:, :, 1].std() < 1.5 or np.abs(dark).mean() > 1 or np.abs(lit).mean() < 4 * np.abs(dark).mean():
        raise ValueError('Changing wave phase should modulate sunlight but leave covered emission stable')


def check_filters(images):
    # The centre rays terminate on the wall. Tilted rays could leave the gap
    # through either pane and would no longer sample the same volume.
    centre = {k: region(a, .27, .40, .73, .60) for k, a in images.items()}
    for a, b in (('upper', 'between'), ('swap-upper', 'cyan-only'), ('open', 'lower'), ('open', 'off')):
        if np.abs(centre[a] - centre[b]).mean() > .12:
            raise ValueError(f'{a} and {b} disagree for the same incident light in the gap')

    def loss(a, b):
        return (centre[a] - centre[b]).mean(axis=(0, 1))

    red = loss('open', 'upper')
    cyan = loss('open', 'cyan-only')
    if red[1] < red[0] + 1 or cyan[0] < cyan[1] + 1:
        raise ValueError('The near optical layer lost its spectral response')
    if loss('below-upper', 'below-stack')[0] < 2 or loss('below-lower', 'below-stack')[1] < .8:
        raise ValueError('Both layers should attenuate the transmitted beam below the stack')
    # The two densities differ with height. Swapping the colours can change the
    # spectrum but must retain the extra attenuation from the second pane.
    if loss('below-upper', 'swap-below')[0] < 1 or loss('below-lower', 'swap-below')[1] < .8:
        raise ValueError('Reversing the filters dropped an optical layer')


def check_clouds(images):
    def centre(key):
        return region(images[key], .41, .32, .59, .68)[:, :, 1]

    if centre('ground-open').mean() - centre('ground').mean() < 15:
        raise ValueError('The cloud mass did not shadow the ground')
    if centre('ground-shift').mean() - centre('ground').mean() < 5:
        raise ValueError('Moving the weather field did not change the projected extinction')
    for position in ('middle', 'overhead'):
        if centre(position + '-open').std() < 16 or centre(position).std() > 4:
            raise ValueError(f'Ground stripes leaked through the cloud at {position}')
    if centre('overhead-shift').std() < 8:
        raise ValueError('The terrain did not emerge after the cloud passed')

    def contrast(key, left):
        x0, x1 = (.1, .35) if left else (.65, .9)
        return region(images[key], x0, .22, x1, .78)[:, :, 1].std()

    near = contrast('boundary', True)
    far = contrast('boundary', False)
    if near < 5 or far > 4 or near < 2.5 * far or contrast('boundary-open', True) < 4 * near:
        raise ValueError('Cloud integration did not stop at the near platform and continue over distant terrain')


def check_lava(images):
    def centre(key):
        return region(images[key], .45, .45, .55, .55).mean(axis=(0, 1))

    for key in ('empty', 'sealed', 'closed', 'resealed'):
        if centre(key).max() > 1:
            raise ValueError(f'Hidden lava retained its light after {key}')
    # The cluster diagnostic maps log2(1 + count) into a green ramp.
    for key, count in (('open-top', 1), ('split', 2), ('open-side', 1)):
        fraction = np.log2(1 + count) / 3
        expected = 255 * (1.055 * fraction ** (1 / 2.4) - .055)
        if abs(centre(key)[1] - expected) > 2:
            raise ValueError(f'{key} did not produce {count} exposed patches')
    for front, back, base in (('ceiling', 'cap', 'dark-ceiling'), ('wall', 'side-shadow', 'dark-wall')):
        gain = centre(front) - centre(base)
        if gain[0] < 40 or gain[0] < gain[2] * 2 or np.max(centre(back) - centre(base)) > 12:
            raise ValueError(f'Directional lava emission or colour mismatch at {front}')
    if np.abs(images['dark-wall'] - images['dark-again']).mean() > .3:
        raise ValueError('Light remained after sealing the neighbouring chunk')
    melt = region(np.abs(images['melt'] - images['cooling']), .41, .37, .59, .60)
    if np.percentile(melt, 97) < 3 or np.percentile(images['sheet'][:, :, 0], 99) < 180:
        raise ValueError('The exposed sheet lost its radiance or the pool stopped moving')


def check_refraction(images):
    def footprint(reference, key):
        green = region(images[reference] - images[key], .32, 0, .68, 1)[:, :, 1].mean(axis=1)
        peak = np.percentile(green, 97)
        if peak < 10:
            raise ValueError(f'No resolved shadow for {key}')
        return np.flatnonzero(green > .5 * peak)

    # At noon the orbital plane is tilted by 30 degrees. Calibrate pixels
    # per block with the projected width of a 1 x 1 opaque beam in air.
    air = footprint('dry', 'air')
    pool = footprint('clear', 'submerged')
    tint = footprint('plain', 'tinted')
    air_slope = 1 / np.sqrt(3)
    wet_slope = .5 / np.sqrt(1.333 ** 2 - .25)
    scale = len(air) / (1 + air_slope)
    delta = (7 + 8 / 9) * (air_slope - wet_slope)
    if abs((air.mean() - pool.mean()) / scale - delta) > .10 or abs(len(air) - len(pool)) > .1 * scale:
        raise ValueError('The shadow in the pool is inconsistent with the refracted solar direction')
    if abs(pool.mean() - tint.mean()) > .1 * scale or len(tint) < .9 * len(pool):
        raise ValueError('The transmissive and opaque shadows use different interfaces')
    colour = region(images['plain'] - images['tinted'], .32, 0, .68, 1)[tint].mean(axis=(0, 1))
    if colour[1] < colour[0] + 8:
        raise ValueError('The red glass failed to filter sunlight reaching the pool')
    far_edge = footprint('clear', 'wall')[-1]
    observed = (far_edge - images['wall'].shape[0] * .5) / scale
    if abs(observed - (4 + 4 * wet_slope - 5.1)) > .10:
        raise ValueError('A submerged blocker did not interrupt the water-side ray')
    if np.abs(images['restored'] - images['clear']).mean() > .2:
        raise ValueError('Replacing the obstacle left a stale shadow or medium')


def check_precipitation(images):
    def coverage(key, x0, x1):
        mask = region(images[key], x0, .08, x1, .92)[:, :, 1]
        return np.array([(mask > 4).mean(), (mask > 230).mean()])

    # From the south-facing camera the snowy half of the field is on the right.
    # Snow flakes cover fewer pixels but attenuate more light than the rain.
    for key in ('clear', 'covered'):
        if images[key][:, :, 1].mean() > .5:
            raise ValueError(f'Unexpected precipitation in {key}')
    rain = coverage('rain', .04, .34)
    snow = coverage('snow', .66, .96)
    if rain[0] < .12 or snow[0] < .04 or rain[0] < 1.5 * snow[0] or snow[1] < 2 * rain[1]:
        raise ValueError('Rain and snow lost their distinct coverage or optical thickness')
    for key in ('mixed', 'mixed-sorted', 'reopened'):
        if max(abs(coverage(key, .04, .34) - rain)) > .015 or max(abs(coverage(key, .66, .96) - snow)) > .015:
            raise ValueError(f'{key} does not match the local precipitation on either side of the biome boundary')
    for key in ('rain', 'snow', 'mixed', 'mixed-colour'):
        if np.abs(images[key] - images[key + '-sorted']).mean() > 1:
            raise ValueError(f'{key} disagrees between tiled and sorted precipitation')

    def highlights(key, x0, x1):
        return np.percentile(region(images[key], x0, .08, x1, .92).mean(axis=2), 99)

    left = highlights('mixed-colour', .04, .34)
    right = highlights('mixed-colour', .66, .96)
    if abs(left - highlights('rain-colour', .04, .34)) > 5 or abs(right - highlights('snow-colour', .66, .96)) > 5 or right < left + 12:
        raise ValueError('Snow and rain in the same frame must retain their separate scattering profiles')

    # Subtract the dry pair to remove the lanterns and their direct illumination
    # of the wall, then compare the colour response in front of each source.
    change = (images['light'] - images['light-dry']) - (images['swap'] - images['swap-dry'])
    warm = region(change, .11, .60, .34, .82).mean(axis=(0, 1))
    cool = region(change, .66, .60, .89, .82).mean(axis=(0, 1))
    if warm[0] - warm[2] < 6 or cool[2] - cool[0] < 6 or (images['light'] - images['unlit']).mean() < 1:
        raise ValueError('Local light colour no longer follows the lanterns through the falling precipitation')


def check_wind(images):
    def speed(key):
        # The diagnostic stores 0.5 + 0.5 * v / (1 + abs(v)) before display encoding.
        encoded = images[key][:, :, :2] / 255
        linear = np.where(encoded <= .04045, encoded / 12.92, ((encoded + .055) / 1.055) ** 2.4)
        mapped = np.abs(2 * linear - 1)
        return np.linalg.norm(mapped / np.maximum(.001, 1 - mapped), axis=2)

    for key in ('still', 'freeze', 'shelter', 'stone'):
        if np.percentile(speed(key), 99.99) > .04:
            raise ValueError(f'{key} generated wind velocity for static or enclosed geometry')
    breeze, gust, storm, leaves = (speed(key) for key in ('breeze', 'gust', 'storm', 'leaves'))
    if min((breeze > .05).mean(), (leaves > .05).mean()) < .1 or np.percentile(storm, 98) < 1:
        raise ValueError('Missing subpixel blade or canopy velocity')
    # A two-tick displacement scales with storm intensity, and is about twice
    # the displacement over one tick for these low-frequency gusts.
    if not 1.45 < np.percentile(storm, 96) / max(.001, np.percentile(gust, 96)) < 2.5:
        raise ValueError('Velocity did not follow the measured interval between simulation samples')
    if np.percentile(storm, 96) < 2 * np.percentile(breeze, 96):
        raise ValueError('The velocity buffer ignored the thunderstorm')
    if region(storm, .05, .33, .95, .48).mean() < 2 * region(storm, .05, .64, .95, .72).mean():
        raise ValueError('Plant roots move as much as their tips')
    if np.abs(images['storm-aa'] - images['storm']).mean() > .6:
        raise ValueError('Checking motion should not require a jittered colour history')


def check_shapes(images):
    # The eye, rod and slab seam share a height. Crop to rays intersecting
    # both rows of glass, leaving the actual blockers behind the camera.
    def crop(key):
        return region(images[key], .16, .28, .84, .72)

    def mean(key):
        return crop(key).mean(axis=(0, 1))

    for key, reference in [('reopened', 'open'), ('red-off', 'open'), ('dark', 'closed'),
                           ('both', 'reverse'), ('blue-atlas', 'blue-torch')]:
        if np.abs(crop(key) - crop(reference)).mean() > 1.5:
            raise ValueError(f'Local transmission mismatch between {key} and {reference}')
    if (mean('open') - mean('closed')).mean() < 20 or (mean('clear') - mean('closed')).mean() < 16:
        raise ValueError('Behind-camera full blocks and transparent glass cast the same shadow')
    for key, side in [('bottom', 1), ('top', 0)]:
        difference = crop('open') - crop(key)
        bands = np.array_split(difference, 2)
        if bands[side].mean() < 20 or np.abs(bands[1 - side]).mean() > 2:
            raise ValueError(f'{key} half slab cast on the wrong part of the receiver')
    steps = crop('steps')
    flip = crop('flip')
    if np.abs(steps - flip).mean() < 6 or np.abs(steps - np.flip(flip, axis=1)).mean() > 5:
        raise ValueError('Opposite stair facings did not mirror their stepped silhouettes')
    red, blue = mean('red'), mean('blue')
    if red[0] < blue[0] + 9 or blue[2] < red[2] + 9 or mean('both').mean() > min(red.mean(), blue.mean()) - 5:
        raise ValueError('Single and stacked glass did not filter local irradiance spectrally')
    if (mean('torch-atlas') - mean('blue-atlas'))[0] < 7:
        raise ValueError('A raster point shadow bypassed local glass absorption')

    # Image the white wall through the same cluster with all filters
    # behind the eye. A 1/8-block pane has the same interfaces as the
    # cube and a much shorter absorbing path.
    thin = mean('red-pane')
    if not (thin[2] > red[2] + 19 and thin[2] < mean('open')[2] - 5):
        raise ValueError(f'Glass pane thickness and Fresnel loss disagree {thin}')
    ice, gel, honey = (mean(k) - mean('closed') for k in ('ice', 'gel', 'resin'))
    if not (ice[2] > ice[0] + 24 and ice[2] > ice[1] + 14):
        raise ValueError(f'Ice failed to transmit the short wavelengths {ice}')
    if not (gel[1] > max(gel[0], gel[2]) + 14 and abs(gel[0] - gel[2]) < 6):
        raise ValueError(f'Wrong slime absorption in the local volume {gel}')
    if not (honey[0] > honey[1] + 7 and honey[1] > honey[2] + 11):
        raise ValueError(f'Wrong honey absorption in the local volume {honey}')

    # A point map contains depth even for a sight-transmitting block.
    # A neighbouring coloured face in the same mesh still filters light.
    for name in ('dark-atlas', 'dark-plain', 'dark-torch'):
        error = np.abs(crop(name) - crop('opaque-atlas'))
        if error.mean() > .6 or np.percentile(error, 95) > 2:
            raise ValueError(f'Tinted glass did not block the torch in {name}')
    left, right = np.array_split(crop('mixed-atlas') - crop('dark-atlas'), 2, axis=1)
    if np.abs(left).mean() > 1.5 or right.mean() < 6 or right[:, :, 2].mean() < 3:
        raise ValueError('The two optical classes in the same section were not separated')


def check_fog(images):
    def window(key):
        return region(images[key], .48, .48, .52, .52)
    for key in ('closed', 'sealed'):
        if np.percentile(images[key], 99) > 5:
            raise ValueError(f'{key} retained lighting from behind the wall')
    for key in ('window', 'reopened'):
        if window(key).mean() < 150 or np.abs(window(key) - window('corridor')).mean() > 1.5:
            raise ValueError(f'The froxel column visible through {key} was clipped')
        if region(images[key], .1, .15, .37, .85).mean() > 2:
            raise ValueError(f'{key} leaked radiance through closed sections')
    if np.abs(images['corridor'] - images['disabled']).mean() < 3:
        raise ValueError('Distant lamps did not scatter through the restored medium')
    if np.abs(images['corridor'] - images['restored']).mean() > 1:
        raise ValueError('Fog did not recover after releasing its history')


def check_bed(images):
    # Only the ceiling and water surface are visible. The two corners
    # sample the bottom after total internal reflection, across x=0.
    def corners(key):
        image = images[key]
        return np.array([region(image, x, .8, x + .07, .94).mean((0, 1)) for x in (.04, .89)])

    white = corners('white')
    black = corners('black')
    if np.min(white[:, 1:] - black[:, 1:]) < 65:
        raise ValueError('The submerged rays missed the off-screen floor')
    middle = region(np.abs(images['white'] - images['black']), .33, .25, .67, .55)
    if middle.mean() > 4:
        raise ValueError('Bed reflection overwhelmed transmission inside the Snell window')
    if np.min(corners('green')[:, 1] - corners('red')[:, 1]) < 50:
        raise ValueError('Missing spectral contrast on the submerged return path')
    swapped = corners('halves') - corners('swapped')
    if swapped[0, 1] < 50 or swapped[1, 1] > -50:
        raise ValueError('Submerged reflection did not follow the floor across section zero')
    for left, right, tolerance in [('swapped', 'sorted', 1), ('disabled-red', 'disabled-green', 1),
                                   ('restored', 'green', 2.5), ('darkened', 'black', 3)]:
        if np.abs(images[left] - images[right]).mean() > tolerance:
            raise ValueError(f'Unexpected change of submerged path between {left} and {right}')
    if np.min(corners('luminous') - white) < 28:
        raise ValueError('Off-screen emission failed to survive the return path')
    if np.abs(images['disabled-green'] - images['no-optics']).mean() < 5:
        raise ValueError('Disabling reflection also disabled refraction')

    # The log end and bark are distinct sprites. The horizontal logs
    # share a sprite, so only their projected coordinates can change.
    def texture(name):
        return np.stack([region(images[name], x, .8, x + .07, .94) for x in (.04, .89)])

    end = texture('rings')
    along, across = texture('bark-x'), texture('bark-z')
    if np.min(corners('rings')[:, 1] - corners('bark-x')[:, 1]) < 12:
        raise ValueError('Log ends lost the top-face sprite in the reflected floor')
    if np.abs(along - across).mean() < 1.6 or np.max(abs(corners('bark-x') - corners('bark-z'))) > 4:
        raise ValueError('Bark rotation must change its pattern while preserving its average colour')
    if np.abs(end - texture('rings-again')).mean() > 1.5:
        raise ValueError('The previous bed sprite is still resident after replacement')
    if np.min(corners('reed')[:, 1] - corners('bark-x')[:, 1]) < 18:
        raise ValueError('Bamboo did not replace the reflection material')
    if np.min(texture('chess')[:, :, :, 2].std((1, 2))) < 6:
        raise ValueError('The off-screen target collapsed to a single colour')


def check_dome(images):
    # The eye moves by 1 mm at the game medium change. Neither the HUD
    # zoom nor the underwater vision range may switch the whole frame.
    crossing = ('dry2', 'dry1', 'dry0', 'wet1', 'wet2')
    for first, second in zip(crossing, crossing[1:]):
        if np.abs(images[first] - images[second]).mean() > 4:
            raise ValueError(f'Camera discontinuity between {first} and {second}')
    for key in crossing:
        wall = region(images[key], .371, .35, .405, .389).mean(axis=(0, 1))
        floor = region(images[key], .13, .73, .75, .8).mean(axis=(0, 1))
        if wall[0] < wall[2] + 70 or floor[0] > floor[2] - 75:
            raise ValueError(f'Air and water paths were mixed across the frame in {key}')
        red = region(images[key], 0, .3125, .5, .353)
        columns = (red[:, :, 0] - red[:, :, 1]).mean(axis=0) > 19
        if abs(columns.sum() - red.shape[1] * .26) > 4:
            raise ValueError(f'Abrupt immersion FOV change at {key}')
    if np.abs(images['dry40'] - images['wet40']).mean() < 20:
        raise ValueError('The waterline did not traverse the lens')
    for key, tolerance in [('forward', 1), ('fog', 8), ('quarter', 4)]:
        if np.abs(images[key] - images['wet75']).mean() > tolerance:
            raise ValueError(f'Inconsistent underwater camera in {key}')


def check_flame(images):
    # Both receivers are quartz. Exclude the emitter itself and the polished floor.
    def wall(key, side=False):
        rect = (.28, .35, .4, .53) if side else (.46, .56, .54, .65)
        return region(images[key], *rect).mean((0, 1), dtype=np.float64)

    if np.max(abs(wall('dark') - wall('unlit'))) > 1:
        raise ValueError('An extinguished cluster of candles retained its light')
    levels = [wall(key)[0] for key in ('dark', 'one', 'two', 'four')]
    if min(np.diff(levels)) < 25:
        raise ValueError(f'Candle count did not increase the illuminated wall area: {levels}')
    for key in ('soul', 'soul-lamp'):
        red, green, blue = wall(key)
        if min(green, blue) < red + 45:
            raise ValueError(f'Soul fire lost its cyan spectrum in {key}')

    def tint(key):
        red, _, blue = wall(key, True) - wall('dark', True)
        if red < 75:
            raise ValueError(f'Missing thermal illumination in {key}')
        return blue / red

    # Measure away from clipping. The lamp is hotter than the torch and the candles.
    candle, torch, lamp = map(tint, ('four', 'torch', 'lantern'))
    if not (0 < candle < .24 and candle + .02 < torch < lamp - .02):
        raise ValueError(f'Thermal wall spectra are not ordered by temperature: {candle}, {torch}, {lamp}')
    if not .35 < np.max(abs(wall('warm-cycle') - wall('lantern'))) < 15:
        raise ValueError('Thermal variation disappeared or produced an abrupt flash')
    for key, repeat in (('lantern', 'warm-again'), ('lamp', 'steady')):
        if np.max(abs(wall(key) - wall(repeat))) > .5:
            raise ValueError(f'Light sampling was not repeatable in {repeat}')

    # In the central cell every wick is in range. The diagnostic encodes
    # log2(1 + count) as display-referred RGB after the sRGB transfer.
    for name, count in [('one', 1), ('two', 2), ('three', 3), ('four', 4), ('cake', 1)]:
        level = np.log2(1 + count)
        expected = 255 * (1.055 * np.array([level / 3, 1 - level / 4]) ** (1 / 2.4) - .055)
        observed = region(images[name + '-cluster'], .48, .56, .52, .6).mean((0, 1))
        if observed[0] > 1 or max(abs(observed[1:] - expected)) > 1.5:
            raise ValueError(f'Expected {count} active wicks in {name}, got cluster colour {observed}')
    if not 12 < wall('cake')[0] < wall('three')[0] - 40:
        raise ValueError('A candle on a cake and three free candles must have different light output')

    # The tips are 0.92 blocks above the base. Exclude the silhouette,
    # then locate the highlight on the wall at z=7 on both sides.
    for name in ('wall', 'wall-soul', 'wall-red'):
        image = images[name]
        rows = region(image, .479, .33, .49, .51) + region(image, .51, .33, .521, .51)
        values = rows.mean(1) * .5
        peak = values.sum(1).argmax()
        location = .33 + peak / image.shape[0]
        if not .388 < location < .412 or values[peak].max() < 160:
            raise ValueError(f'Incorrect wall torch light placement in {name} at {location:.3f}')
    if np.abs(images['wall-again'] - images['wall']).mean() > .25:
        raise ValueError('Wall torch replacement left stale emitter positions')

    # The mapped light must escape the housing. The quartz patch lies
    # outside the projected silhouette of the movable black divider.
    def receiver(name):
        return region(images[name], .34, .48, .38, .59).mean((0, 1))

    for kind in ('standing', 'hanging', 'campfire'):
        mapped = receiver(kind + '-mapped')
        bare = receiver(kind + '-unmapped')
        if np.max(abs(mapped - bare)) > 2:
            raise ValueError(f'{kind} casts a shadow from its own housing. Wall samples {bare}, {mapped}')
        if kind == 'hanging' and min(mapped[1:]) < mapped[0] + 12:
            raise ValueError('The hanging soul lantern lost its cyan light')
    lit = receiver('standing-mapped')
    if lit[0] - receiver('standing-shade')[0] < 25:
        raise ValueError('The divider did not intercept the lantern light')
    if np.max(abs(lit - receiver('standing-return'))) > .5:
        raise ValueError('Removing the divider left a stale point shadow')

    # Copper torches have the same green core across all lantern housings.
    for kind in ('copper', 'copper-lamp', 'verdigris', 'waxed', 'wall-copper'):
        if kind == 'wall-copper':
            red, green, blue = region(images[kind], .479, .393, .49, .412).mean((0, 1))
        else:
            red, green, blue = wall(kind)
        if green - red < 24 or green - blue < 48:
            raise ValueError(f'Lost the green copper flame in {kind}')
    for kind in ('verdigris', 'waxed'):
        if np.max(abs(wall(kind) - wall('copper-lamp'))) > 1:
            raise ValueError(f'The lantern housing changed the flame chromaticity in {kind}')


def check_strafe(images):
    # Every track stops on the same camera. The two scan bands avoid
    # the horizontal stripes and the corners at the ends of each post.
    def profile(key):
        image = images[key]
        bands = [region(image, 0, y, 1, y + .13) for y in (.18, .68)]
        return np.median(np.vstack(bands), axis=0)

    reference = profile('reference')
    mask = (reference[:, 0] < 160) | (reference[:, 1] < 120)
    edges = np.flatnonzero(mask[1:] != mask[:-1]) + 1
    if edges.size != 6:
        raise ValueError(f'Expected six post edges, found {edges}')

    # A one-block-wide post at z=5 determines the pixel focal length.
    # Each 3/32 block step is measured in unjittered output pixels.
    focal = 5 * (edges[3] - edges[2])
    for name, sign in [('stationary', 0), ('motion', -1), ('reverse', 1)]:
        trace = profile(name)
        for x, z in [(.15, 21), (.29, 6), (.5, 5), (.69, 6), (.86, 21)]:
            velocity = sign * focal * (3 / 32) / z
            linear = .5 + .5 * velocity / (1 + abs(velocity))
            expected = 255 * (1.055 * linear ** (1 / 2.4) - .055)
            rgb = trace[round(len(trace) * x)]
            if np.max(np.abs(rgb - [expected, 188, 0])) > 2:
                raise ValueError(f'{name} at {z} blocks does not reproduce the camera step. Got {rgb}')

    for scale in ('half', 'odd', 'native'):
        for track in ('', '-fast', '-return', '-slow'):
            name = scale + track
            residual = np.abs(profile(name) - reference).mean(axis=1)
            strips = np.stack([residual[x - 5:x + 5] for x in edges])
            # At 50% a source pixel spans two output pixels. Exclude the
            # edge samples from the separate check for a detached trail.
            outside = strips[:, (0, 1, 2, 7, 8, 9)].max()
            error = strips.sum(axis=1).mean()
            limit = (44 if scale == 'half' else 36) if track else 28
            if outside > 24 or error > limit:
                raise ValueError(f'{name} has a trail beyond the contour ({outside:.2f}) or a displaced edge ({error:.2f})')


def check_probe(images):
    # The floor fills the frame. Rays reflect out of the view frustum.
    # A normalized lobe preserves sky energy and attenuates the short
    # cloud wavelengths more strongly on rougher polished deepslate.
    def detail(key):
        patch = region(images[key], .05, .07, .95, .52)
        return np.abs(patch[:, 2:] - patch[:, :-2]).mean()

    for surface in ('ice', 'slate'):
        clear = images[surface]
        cloudy = images[surface + '-cloud']
        if cloudy.mean() - clear.mean() < 14 or detail(surface) > .4:
            raise ValueError(f'{surface} lost cloud radiance or its clear reflection is noisy')
    ice, stone = detail('ice-cloud'), detail('slate-cloud')
    if not .15 < ice < 1 or stone > .5 * ice:
        raise ValueError(f'Expected a wider reflection lobe on deepslate. Ice {ice:.2f}, slate {stone:.2f}')
    if np.abs(images['evening'] - images['slate']).mean() < 8:
        raise ValueError('The reflected sky did not respond to a change of daylight')
    if np.abs(images['ice'] - images['ice-return']).mean() > 1:
        raise ValueError('Changing sky or material left stale filter levels')
    if np.abs(images['disabled'] - images['ice']).mean() < 10:
        raise ValueError('Switching off the environment reflection had no effect')


def check_courtyard(images):
    def color(name, *rect):
        return region(images[name], *rect).mean(axis=(0, 1))

    sky = (.4, .015, .545, .138)
    canal = (.38, .581, .62, .71)
    for name in ('dusk', 'lanterns', 'sunlit', 'showers'):
        warm = color(name, .142, .628, .194, .668)
        cool = color(name, .74, .622, .785, .667)
        if warm[0] < 208 or cool[2] < 170 or min(warm[0] - warm[2], cool[2] - cool[0]) < 45:
            raise ValueError(f'{name} failed to separate fire from soul fire. Lanterns {warm}, {cool}')
        river = color(name, *canal)
        if river[2] - river[0] < 30 or river[1] < 80:
            raise ValueError(f'{name} lost water transmission and reflection. Canal {river}')
    if color('dusk', *sky).mean() - color('lanterns', *sky).mean() < 60:
        raise ValueError('Dusk and midnight lack a corresponding change in sky radiance')
    rain = np.abs(images['sunlit'] - images['showers'])
    if region(rain, *sky).mean() < 15 or region(rain, *canal).mean() < 10:
        raise ValueError('Rain must change both the sky and its reflection')
    for name, error in [('sorted', 2), ('dusk-scaled', 4)]:
        delta = np.abs(images[name] - images['dusk'])
        if delta.mean() > error or region(delta, *canal).mean() > 2 * error:
            raise ValueError(f'{name} changed the canal lighting or occlusion')
    for name in ('bridge', 'tunnel'):
        if images[name].std() < 28 or np.abs(images[name] - images['dusk']).mean() < 20:
            raise ValueError(f'{name} failed to resolve the new viewpoint')
    submerged = color('submerged', *canal)
    if submerged[2] - submerged[0] < 70 or submerged[0] > 50:
        raise ValueError(f'Incorrect submerged attenuation {submerged}')

    # At grazing incidence one floor pixel spans more than the ray's
    # intersection thickness. A dark/light contour indicates a false miss.
    def reflected(image):
        return region(image, .406, .377, .617, .507)

    for name in ('submerged', 'pool-no-temporal', 'pool-sorted', 'pool-half', 'pool-deep'):
        image = images[name]
        curvature = np.abs(np.diff(reflected(image), n=2, axis=0))
        if curvature.mean() > 2.6 or np.percentile(curvature, 95) > 9:
            raise ValueError(f'{name} broke a continuous underwater reflection')
        bed = region(image, .375, .85, .5625, .96)
        if np.abs(np.diff(bed, n=2, axis=0)).mean() < 1.8:
            raise ValueError(f'{name} lost direct gravel or sand detail')
    delta = np.abs(images['submerged'] - images['pool-no-reflection'])
    if reflected(delta).mean() < 10:
        raise ValueError('Turning off water reflections did not remove the reflected floor')
    if np.abs(images['pool-up'] - images['submerged']).mean() < 13:
        raise ValueError('The Snell window did not move when looking up at the bridge')


def check_layers(images):
    # The luminous floor never moves. Change only which intervals on the
    # refracted rays contain water and which contain air.
    def floor(key):
        return region(images[key], .44, .44, .56, .56).mean((0, 1))

    red = [floor(name)[0] for name in ('sheet', 'short', 'three', 'seven', 'twelve')]
    if max(np.diff(red)) > -6 or red[0] - red[-1] < 130:
        raise ValueError(f'Absorption must increase with the wet distance, got red levels {red}')
    if floor('sheet')[1] - floor('twelve')[1] > 50:
        raise ValueError('Deep warm-ocean water lost the transmitted green band')
    if np.max(abs(floor('gap') - floor('three'))) > 6:
        raise ValueError('An air gap between pools was included in the water column')
    for first, second in [('sheet', 'dry-gap'), ('sheet', 'sorted'), ('twelve', 'warm')]:
        if np.abs(images[first] - images[second]).mean() > 1:
            raise ValueError(f'Inconsistent water path in {first} and {second}')
    if floor('swamp')[1] > floor('twelve')[1] - 66:
        raise ValueError('Suspended sediment failed to attenuate the submerged light')
    for x in (.12, .76):
        scatter = region(images['swamp'], x, .44, x + .12, .56).mean((0, 1))
        if scatter[1] < scatter[2] + 5:
            raise ValueError(f'Wrong biome on one side of the water section boundary at {x}')


def check_roof(images):
    # Classify the bright stripes with a local threshold so that storm
    # darkening alone cannot be mistaken for a change in refraction.
    def stripes(key, x):
        green = region(images[key], x, .22, x + .255, .78)[:, :, 1]
        dark, bright = np.percentile(green, [10, 90])
        if bright - dark < 80:
            raise ValueError(f'The striped pool is no longer visible in {key}')
        return green > (dark + bright) * .5

    for x, covered, uncovered in [(.147, 'east', 'west'), (.598, 'west', 'east')]:
        def shift(a, b):
            return np.mean(stripes(a, x) != stripes(b, x))

        if shift('sheltered', 'sheltered-rain') > .01 or shift('open', 'open-rain') < .035:
            raise ValueError('Thunder must change the wave field only on the exposed pool')
        if shift('open', 'sheltered') < .06:
            raise ValueError('Glass did not shelter the water from storm waves')
        if shift('sheltered', covered) > .01 or shift('open', uncovered) > .01:
            raise ValueError(f'The partial roof crossed the wrong section at {x}')
    for a, b in [('calm', 'roof-calm'), ('sheltered', 'closed'), ('closed', 'forward'), ('open', 'again')]:
        if np.abs(images[a] - images[b]).mean() > 1:
            raise ValueError(f'The same pool changed between {a} and {b}')


def check_estuary(images):
    # The eye and the luminous far wall remain in the same biome. Insert
    # four-block bands of turbid water across the unobstructed view.
    def wall(name, x=.442):
        return region(images[name], x, .394, x + .11, .48).mean((0, 1))

    clear = wall('clear')
    single = wall('far')
    double = wall('double')
    if clear[2] - single[2] < 60 or single[2] - double[2] < 30:
        raise ValueError(f'Underwater optical depth ignored intervening biomes. Blue {clear[2]}, {single[2]}, {double[2]}')
    if np.max(abs(single - wall('near'))) > 6:
        raise ValueError('Moving the sediment band changed its optical thickness')
    if np.max(abs(wall('restored') - clear)) > 11:
        raise ValueError('A stale turbidity band persisted after the biome-only update')
    for name, bright, dark in [('right', .2, .685), ('left', .685, .2)]:
        if wall(name, bright)[2] - wall(name, dark)[2] < 120:
            raise ValueError(f'One side of the estuary lost its distinct water path in {name}')
    if np.abs(images['forward'] - images['right']).mean() > 1:
        raise ValueError('Submerged attenuation changed between OIT and sorted rendering')
    # The lower half of the wall crosses a vertical cell boundary. Rays
    # through filled interiors must not terminate at the boundary.
    for name in ('clear', 'far', 'double'):
        tile = region(images[name], .39, .521, .61, .551)
        if np.abs(np.diff(tile, axis=0)).mean() > 7:
            raise ValueError(f'Speckling along internal water planes in {name}')

    # The camera path attenuates radiance from the wall and light scattered
    # along the way. Air opacity alone must not turn muddy water white.
    sea = wall('clear-fog')
    mud = wall('double-fog')
    if (sea - clear)[2] < 10 or (mud - double)[1] < 20:
        raise ValueError('The froxel scattering term disappeared from submerged views')
    if sea[2] - mud[2] < 110 or mud[0] > 35:
        raise ValueError(f'Underwater scattering lost spectral extinction. Sea {sea}, mud {mud}')
    for x, reference in ((.2, 'clear-fog'), (.685, 'double-fog')):
        if np.max(abs(wall('volumetric', x) - wall(reference, x))) > 7:
            raise ValueError('The two paths through the estuary leaked volume lighting across the boundary')


def check_leaf(images):
    # Follow the central cherry leaves through both shadow paths. The
    # emissive light block is invisible, so only the receiving sheet varies.
    def sample(key, x=.41):
        return np.median(region(images[key], x, .4, x + .18, .6), axis=(0, 1))

    front, back, dark = [sample(key) for key in ('front', 'back', 'dark')]
    if not (front[0] > back[0] + 9 and back[0] > dark[0] + 125 and back[1] > dark[1] + 68):
        raise ValueError(f'Cherry leaves lost their transmission lobe. Front {front}, back {back}, dark {dark}')
    for first, other in [('back', 'traced'), ('back', 'atlas'), ('back', 'traced-atlas'),
                         ('front', 'traced-front'), ('pine', 'traced-pine'), ('pine', 'soft-depth')]:
        if np.max(abs(sample(first) - sample(other))) > 3 or np.abs(images[first] - images[other]).mean() > 1:
            raise ValueError(f'Leaf self-shadow changed the response between {first} and {other}')
    for key, bright, dim in [('offset', .1, .72), ('reverse', .72, .1)]:
        if sample(key, bright)[0] - sample(key, dim)[0] < 115:
            raise ValueError(f'Transmission did not follow the lateral emitter in {key}')
    pine = sample('pine')
    if pine[1] < 28 or pine[1] < pine[0] + 6:
        raise ValueError('A spruce leaf lost the colour or energy of transmitted light')
    if abs(sample('solid')[0] - sample('solid', .1)[0]) > 3:
        raise ValueError('Rear lighting leaked through a solid wall')
    if sample('mask')[0] < 225 or sample('mask')[2] < 195:
        raise ValueError('Missing cherry leaf coverage in the G-buffer')


def check_coat(images):
    def separation(key):
        green = region(images[key], .345, .583, .43, .681).mean((0, 1))
        red = region(images[key], .566, .583, .652, .681).mean((0, 1))
        return green[1] - green[0] + red[0] - red[1]

    # Identical patina. Only the wax has a resolvable reflection cone.
    if images['bare-raw'].mean() > 1 or abs(separation('bare')) > 2:
        raise ValueError('The oxidized substrate reflected a sharp image without wax')
    if separation('wax-raw') < 110 or separation('wax') < 8:
        raise ValueError('Wax did not reflect the panels independently of substrate roughness')
    if separation('polish') < 6 or separation('glaze-raw') < 95 or separation('glaze') < 7:
        raise ValueError('Missing glossy substrate or film reflection on the glazed surface')
    for key in ('wax-sky', 'glaze-sky'):
        if abs(separation(key)) > 2:
            raise ValueError(f'The disabled reflection survived in {key}')
    if np.abs(images['bare'] - images['restored']).mean() > 1:
        raise ValueError('Removing the coating left stale specular energy')


def check_sediment(images):
    def wall(key):
        return region(images[key], .442, .394, .552, .48).mean((0, 1))

    # One-block bands straddle the old four-block sampling lattice. Adding
    # a layer must always increase extinction, wherever the band starts.
    steps = np.array([wall(key) for key in ('clear', 'one', 'two', 'three', 'four')])
    if np.max(np.diff(steps[:, 2])) > -15 or np.max(np.diff(steps[:, 1])) > -10:
        raise ValueError(f'Lost a one-block increase in water thickness. RGB {steps}')
    for first, second, tolerance in [('one', 'shift', 4), ('one', 'thin', 8), ('four', 'split', 4),
                                     ('many', 'permuted', 4), ('clear', 'restored', 10)]:
        if np.max(abs(wall(first) - wall(second))) > tolerance:
            raise ValueError(f'Optical depth depends on tile alignment or order in {first} and {second}')
    if not (wall('three')[2] + 10 < wall('many')[2] < wall('one')[2] - 15):
        raise ValueError('Multiple distinct biomes collapsed to one water type')


def check_tide(images):
    # Both biomes use #3f76e4 for water. Only the suspended fraction changes.
    def band(key):
        delta = abs(images[key] - images['plains'])
        profile = delta[150:570].mean((0, 2))
        hits = np.flatnonzero(profile > 9)
        if not hits.size or hits[-1] - hits[0] + 1 != len(hits):
            raise ValueError(f'Discontinuous or absent surface turbidity band in {key}')
        return hits

    unit = band('line')
    if not (72 <= len(unit) <= 80):
        raise ValueError(f'A one-block band spans {len(unit)} pixels at the fixed camera')
    for count, key in [(2, 'pair'), (3, 'step'), (4, 'tile'), (4, 'across')]:
        hits = band(key)
        if abs(count * len(unit) - len(hits)) > 3:
            raise ValueError(f'Surface turbidity snapped to coarse cells in {key}')
        expected = unit[-1] + (2 * len(unit) if key == 'across' else 0)
        if abs(hits[-1] - expected) > 2:
            raise ValueError(f'Surface turbidity shifted at the chunk boundary in {key}')
    if len(band('all')) < .98 * images['all'].shape[1]:
        raise ValueError('Water changed only in part of the target biome')
    for a, b in [('sorted', 'across'), ('restore', 'plains')]:
        if np.abs(images[a] - images[b]).mean() > .8:
            raise ValueError(f'Inconsistent water at the same optical depth in {a} and {b}')


def check_cascade(images):
    # The camera is 12 blocks from the sheet. Track advection by measuring
    # vertical cross-correlation, including the section boundary at Y=176.
    scale = 360 / (12 * np.tan(np.deg2rad(35)))

    def patch(key, y):
        stripe = images[key][y:y + 60, 265:-265, 1]
        detail = stripe - stripe.mean(0)
        return detail / max(.01, np.sqrt((detail * detail).sum()))

    for first, second, duration, crest in [('low', 'half', .025, 184), ('low', 'one', .05, 184),
                                            ('low', 'two', .1, 184), ('high', 'high-one', .05, 191)]:
        for y in (170, 324, 400, 550):
            pattern = patch(first, y)
            scores = [(pattern * patch(second, y + i)).sum() for i in range(90)]
            measured = int(np.argmax(scores))
            drop = crest - 177.62 + (y + 30 - 360) / scale
            velocity = np.sqrt(2 * 9.81 * (8 / 9 + drop))
            expected = scale * duration * (velocity + .5 * 9.81 * duration)
            if scores[measured] < .93 or abs(measured - expected) > 2.5:
                raise ValueError(f'{second} at row {y}: expected {expected:.1f}px fall, got {measured}px')
    for key in ('sorted', 'short'):
        if np.abs(images['low'] - images[key]).mean() > .75:
            raise ValueError(f'The waterfall at its original height changed in {key}')
    # Changing the crest above the camera must update only its own columns
    # below the section boundary, far from the edited cells.
    for x, key in [(.18, 'high'), (.61, 'low')]:
        delta = region(images['split'] - images[key], x, .68, x + .21, .91)
        if np.abs(delta).mean() > 1:
            raise ValueError('The altered crest did not propagate down the correct columns')


def check_bubbles(images):
    # The camera faces +Z. The left group is over soul sand, the right
    # group over magma. Removing the per-row mean rejects the slow change
    # in underwater adaptation without including the nearby dividing wall.
    def detail(key, x):
        pixels = images[key][40:680, x:x + 296].mean(-1)
        return pixels - pixels.mean(1, keepdims=True)

    def movement(start, end, x, expected):
        first = detail(start, x)[20:-20]
        second = detail(end, x)
        scores = []
        for shift in range(-18, 19):
            window = second[20 + shift:620 + shift]
            scale = np.sqrt((first * first).sum() * (window * window).sum())
            scores.append((first * window).sum() / max(1, scale))
        offset = int(np.argmax(scores)) - 18
        if first.std() < 2 or max(scores) < .15 or abs(offset - expected) > 2:
            raise ValueError(f'{start} to {end} at x={x}: bubble shift {offset}px, expected {expected}px')

    for x, rise, drag in [(230, -8, 12), (750, 12, -8)]:
        movement('both', 'half', x, rise // 2)
        movement('both', 'one', x, rise)
        movement('reversed', 'reverse-one', x, drag)
        movement('both', 'sorted', x, 0)
        if (detail('both', x) - detail('sorted', x)).std() > .8:
            raise ValueError('Sorted and tiled paths moved the bubble streams')
        for key in ('still', 'cleared'):
            if detail(key, x).std() > 1:
                raise ValueError(f'{key}: bubbles remained without column blocks')
    movement('occluded', 'occluded-one', 230, 12)
    # A refracted wave front can move the illumination on the wall.
    # Compare the same wall at the same time with the hidden stream removed.
    for key, empty in [('occluded', 'barrier'), ('occluded-one', 'barrier-one')]:
        delta = images[key][40:680, 750:1046] - images[empty][40:680, 750:1046]
        if np.sqrt(np.mean(delta * delta)) > 1 or np.abs(delta).max() > 6:
            raise ValueError('Bubbles leaked through foreground geometry')

    # Particle motion updates only W. Both RGB targets receive the same
    # colour and the diagnostic's green (translucency) channel stays black.
    for key in ('reactive', 'shield', 'vacant'):
        red, green, blue = np.moveaxis(images[key], -1, 0)
        if green.max() > 1 or np.abs(red - blue).max() > 1:
            raise ValueError(f'{key}: procedural particles changed the snapshot comparison')
        for x in (230, 750):
            coverage = np.count_nonzero(red[40:680, x:x + 296] > 64)
            active = key == 'reactive' or key == 'shield' and x == 230
            if (active and coverage < 3000) or (not active and coverage > 150):
                raise ValueError(f'{key}: incorrect particle history mask at x={x}, {coverage} samples')
    if not np.any(images['vacant'][:, :, 0]):
        raise ValueError('Background marine particles lost their history mask')
    for key in ('native', 'upscaled'):
        for x in (230, 750):
            reference = detail('both', x)
            result = detail(key, x)
            contrast = (reference * result).sum() / (reference * reference).sum()
            if not .77 < contrast < 1.22:
                raise ValueError(f'{key}: particle contrast changed by {contrast:.2f}x')


def check_quartz(images):
    def wall(name):
        return images[name][80:640, 225:1010]

    slopes = wall('facets')[:, :, :2].std(axis=(0, 1))
    if slopes.min() < 10 or slopes.max() > 24 or wall('buds')[:, :, :2].std() < 25:
        raise ValueError('Missing or unstable microfacets on massive quartz or buds')
    far = images['far'][338:382, 616:664]
    if far[:, :, :2].std() > 2 or far[:, :, 2].min() < 250:
        raise ValueError('Unresolved facet slopes were not filtered at distance')
    # Shift the eye parallel to the wall by exactly 144 projected pixels.
    # Surface normals must stay on the same texels while buried bands move.
    def parallax(old, new, x0=360, x1=994):
        a = images[old][100:620, x0:x1]
        b = images[new][100:620, x0 - 144:x1 - 144]
        return np.abs(a - b).mean()

    if parallax('facets', 'tilted-facets') > .1 or parallax('body', 'tilted', 1118, 1240) > .1:
        raise ValueError('Camera translation moved the facet field or purpur control')
    if not .7 < parallax('body', 'tilted') < 5 or np.abs(wall('restore') - wall('body')).mean() > .05:
        raise ValueError('Incorrect quartz parallax or unstable return to initial pose')
    dry = wall('dry')[:, :, 1]
    wet = wall('wet')[:, :, 1]
    # Decode the two media separately. The exposed wall behind the cutout
    # retains its original interface with air.
    if abs(np.median(wall('roughness')[:, :, 1]) - 61) > 2 or np.abs(dry - 61).mean() > 1:
        raise ValueError('Air/quartz F0 disagrees with its refractive index')
    if not .24 < (wet < 18).mean() < .53 or np.abs(wet[wet >= 18] - 61).mean() > 1:
        raise ValueError('Waterlogging must change Fresnel only on the immersed cluster')
    if np.abs(wall('sunlit') - wall('dawn')).mean() < 3 or wall('soaked')[:, :, 2].mean() < 180:
        raise ValueError('Crystal radiance failed to follow incident light or immersion')


def check_guardian(images):
    # Only sample the diffuse wall above and below the narrow visible beam.
    def wall(name, x=.3625, y=.55, width=.275):
        return region(images[name], x, y, x + width, y + .03).mean(axis=(0, 1))

    off = wall('idle')
    low = wall('charging') - off
    high = wall('attack') - off
    if off.max() > 16 or low[2] < 2 or low[2] < 1.45 * low[0] or high[0] < 70:
        raise ValueError('Guardian charging must illuminate the wall with the beam spectrum')
    if high[1] < .68 * high[0] or high[2] > .28 * high[0] or high[0] < 5 * low.max():
        raise ValueError('Fully charged beam must light the entire span in warm yellow')
    stripe = region(images['attack'], .3625, .55, .6375, .58)[..., 0].mean(axis=0)
    if np.ptp(stripe) > .12 * stripe.mean():
        raise ValueError('Discrete point maxima or overbright joints along the line source')
    if wall('slope', .62, .37, .04)[0] < wall('slope', .35, .37, .04)[0] + 55:
        raise ValueError('A raised target must move the illumination up at its end of the beam')
    if wall('slope', .35, .66, .04)[0] < wall('slope', .62, .66, .04)[0] + 35:
        raise ValueError('A raised target must leave the source end illuminated')
    if wall('diagonal', .35, .66, .04)[0] < wall('diagonal', .62, .66, .04)[0] + 22:
        raise ValueError('Moving the target away from the wall must reduce irradiance at that end')
    if np.abs(wall('diagonal') - wall('unoccluded')).max() > 2:
        raise ValueError('A clear line source must not self-shadow when local shadows are enabled')


def check_sunpath(images):
    # The observer and the white receiver stay in clear water. Only the
    # solar segment crosses the dyed cap, all within the same 4 m brick.
    def bed(name):
        return region(images[name], .22, .22, .78, .78).mean(axis=(0, 1))

    clear, cap, two, middle = map(bed, ('clear', 'cap', 'half', 'buried'))
    if min(clear[2] - cap[2], cap[2] - two[2], middle[2] - two[2]) < 5:
        raise ValueError('The water above the eye must attenuate incident light at each voxel')
    if clear[1] - cap[1] < 5 or clear[2] - cap[2] < 1.7 * (clear[0] - cap[0]):
        raise ValueError('Expected the suspended organic layer to attenuate blue and green light')
    if bed('shade').max() > .32 * clear.max() or np.abs(bed('shade') - bed('shaded-cap')).max() > 1.5:
        raise ValueError('Water above a shaded receiver must not add sunlight')
    for key, expected in [('direct', clear), ('restore', clear), ('sunlit', cap)]:
        if np.abs(bed(key) - expected).max() > 4:
            raise ValueError(f'Lighting at {key} failed to recover after a biome or roof change')


def check_slit(images):
    # Measure both edges of the same shadow at each scanline. Subtract
    # the unoccluded floor to separate lateral deflection from caustics.
    def width(key, reference=None):
        stripe = region(images[key], .293, .056, .703, .944)[..., 1]
        if reference is not None:
            stripe = region(images[reference], .293, .056, .703, .944)[..., 1] - stripe
        else:
            stripe = 255 - stripe
        low, high = np.percentile(stripe, (10, 90))
        if high - low < 25:
            raise ValueError(f'{key} lost the overhead beam shadow')
        covered = stripe > (low + high) * .5
        left = np.argmax(covered, axis=1)
        right = covered.shape[1] - np.argmax(covered[:, ::-1], axis=1)
        return (right - left) / images[key].shape[1]

    bands = [width(name, ref) for name, ref in [('shaft', 'bare'), ('swell', 'bare-swell'), ('wake', 'bare-wake')]]
    if any(not (.115 < w.mean() < .195) or not (.0015 < w.std() < .02) for w in bands):
        raise ValueError('The solar shadow must bend along the moving refractive surface')
    if np.std(bands[1] - bands[0]) < .002 or np.std(bands[2] - bands[1]) < .002:
        raise ValueError('The shadow width must respond to moving wave fronts')
    if max(width(k).std() for k in ('dry', 'dry-shift')) > .001:
        raise ValueError('The dry receiver cannot exhibit the water-surface deformation')
    for k in ('return', 'forward'):
        if np.abs(images[k] - images['shaft']).mean() > 2:
            raise ValueError(f'Submerged beam not reproduced in {k}')


def check_motes(images):
    def mask(name):
        return images[name][..., 0] > 20

    if any(mask(key).any() for key in ('black', 'silent', 'pool', 'drained')):
        raise ValueError('Unlit water and dry, sealed deep dark must not emit spores')
    spores = mask('spores')
    if spores.sum() < 100 or np.logical_xor(spores, mask('later')).sum() < 100:
        raise ValueError('Expected animated spores under the lush cave roof')
    if np.logical_xor(spores, mask('return')).sum() > 12:
        raise ValueError('Spore positions must be locked to the world clock')
    # Looking south, the negative half of world X projects onto the right.
    width = spores.shape[1]
    for name, allowed in [('left', slice(3 * width // 5, None)), ('right', slice(None, 2 * width // 5))]:
        side = mask(name)
        retained = spores[:, allowed]
        if retained.sum() < 30 or (side[:, allowed] & retained).sum() < .75 * retained.sum():
            raise ValueError(f'Biome update removed the unchanged half of {name}')
        excluded = slice(None, 2 * width // 5) if name == 'left' else slice(3 * width // 5, None)
        if side[:, excluded].sum() > 4:
            raise ValueError(f'Spores leaked across the {name} biome boundary')
    pixels = images['cave'][spores].mean(axis=0)
    if pixels[1] < 40 or pixels[1] < 1.3 * pixels[2] or pixels[2] < 1.2 * pixels[0] or images['dark'].max() > 10:
        raise ValueError('Expected green bioluminescence in the cave and darkness outside')
    if (images['open'][..., 0] > 4).sum() < 6 or images['marine'][..., 2].mean() < 75:
        raise ValueError('Sunlit marine particles lost their water-column lighting')

    # The same 4 m seed cells can be over marshland, over a drop or
    # high in the sky. Only the adjacent bank should host fireflies.
    if max(images[k][..., 0].max() for k in ('stratosphere', 'open-air', 'below')) > 2:
        raise ValueError('Surface particles remained visible above an empty column')
    night = mask('bank')
    if night.sum() < 90 or mask('pollen').sum() > 5:
        raise ValueError('Fireflies did not follow the day/night cycle')
    if np.logical_xor(night, mask('bank-return')).sum() > 5:
        raise ValueError('Restored terrain did not restore the seeded fireflies')


def check_grip(images):
    # Weight the central part of the illuminated footprint. Its centroid
    # remains stable across the texture pattern and individual noisy pixels.
    def center(key):
        value = images[key].mean(axis=2).astype(np.float64)
        weight = (value - value.min()) ** 4
        if value.mean() < 25 or weight.sum() <= 0:
            raise ValueError(f'{key} lost the held light')
        height, width = value.shape
        return np.array([weight.sum(0) @ np.arange(width) / width,
                         weight.sum(1) @ np.arange(height) / height]) / weight.sum()

    main, off = center('raised'), center('left')
    if main[0] < .55 or off[0] > .45 or abs(main[0] + off[0] - 1) > .02:
        raise ValueError('The two hands must light opposite sides of the receiver')
    for rest, swing, drop, sign in [(main, 'inward', 'lowered', -1), (off, 'center', 'down', 1)]:
        move = center(swing) - rest
        lower = center(drop) - rest
        if sign * move[0] < .035 or abs(move[1]) > .04 or lower[1] < .07 or abs(lower[0]) > .02:
            raise ValueError(f'{swing} or {drop} diverged from the grip transform')
    for neutral, stable in [('raised', 'other'), ('raised', 'restored'), ('left', 'idle')]:
        if np.abs(images[neutral] - images[stable]).mean() > 1:
            raise ValueError('An empty hand or animation reset displaced the light source')
    if center('contact')[0] - center('contact-swing')[0] < .07:
        raise ValueError('The grip must stay on the camera side when the arm crosses the wall')
    if images['dark'].max() > 10 or np.abs(images['lamp'] - images['strike']).mean() < 3:
        raise ValueError('Expected a moving visible torch and darkness after removal')


def check_burner(images):
    # View vertically down. Each rectangle starts beyond the edge of the
    # furnace top. Opposite orientations retain identical block light.
    def faces(key):
        red = images[key][..., 0]
        return np.array([red[426:510, 600:680].mean(), red[320:400, 490:574].mean(),
                         red[210:294, 600:680].mean(), red[320:400, 706:790].mean()])

    if max(images['cold'].max(), images['off'].max()) > 10:
        raise ValueError('An extinguished furnace retained a live aperture')
    for index, key in enumerate(('north', 'east', 'south', 'west')):
        front, side, back, other = np.roll(faces(key), -index)
        if front < back + 22 or abs(side - back) > 3 or abs(other - back) > 3:
            raise ValueError(f'{key} furnace did not confine its radiance to the front hemisphere')
    direct = faces('north')
    for key in ('smoker', 'blast'):
        if faces(key)[0] < direct[0] + 16 or np.max(np.abs(faces(key)[1:] - direct[1:])) > 2:
            raise ValueError(f'{key} did not reflect the different height of the lit texture')
    for key in ('again', 'atlas', 'sorted'):
        if np.max(np.abs(faces(key) - direct)) > 2:
            raise ValueError(f'{key} changed the aperture of a stationary furnace')
    if abs(faces('later')[0] - direct[0]) < .5 or abs(faces('later')[2] - direct[2]) > .5:
        raise ValueError('Expected flame variation only on the emitting side')


def check_stars(images):
    # Face the pole of the tilted orbit. Time rotates the field about
    # the principal point, preserving each star's projected radius.
    def points(key):
        value = images[key].mean(axis=2)
        contrast = value - sum(np.roll(value, d, axis=a) for d in (-4, 4) for a in (0, 1)) * .25
        peaks = (contrast > 42)
        for offset in (-1, 1):
            for axis in (0, 1):
                peaks &= contrast >= np.roll(contrast, offset, axis=axis)
        y, x = np.nonzero(peaks)
        x = x + .5 - value.shape[1] / 2
        y = y + .5 - value.shape[0] / 2
        r = np.hypot(x, y)
        keep = (r > 100) & (r < 306)
        return r[keep], np.arctan2(y[keep], x[keep])

    def motion(key):
        r, a = points('pole')
        radius, angle = points(key)
        dr = np.abs(r[:, None] - radius)
        da = np.rad2deg(angle - a[:, None])
        difference = (da[dr < 1.8] + 180) % 360 - 180
        count, edges = np.histogram(difference, np.arange(-50.5, 51.5))
        return len(radius), (count.argmax() - 50), count.max(), (np.abs(difference) < 1).sum()

    reference = len(points('pole')[0])
    if reference < 90 or len(points('sun')[0]) > 6:
        raise ValueError('The stellar population must track the client night timeline')
    for key, expected in [('early', -25), ('late', 25)]:
        count, angle, matched, static = motion(key)
        if abs(angle - expected) > 1 or matched < .7 * reference or static > .08 * count:
            raise ValueError(f'{key} lost the rotating sky, {matched} stars at {angle} degrees and {static} fixed')
    for key, fraction in [('turn', .75), ('parallel', .82), ('return', .91), ('forward', .91),
                          ('temporal', .7), ('upscaled', .55)]:
        if motion(key)[3] < fraction * reference:
            raise ValueError(f'{key} lost resolved stars or displaced the night sky')
    if min(np.abs(images['turn'] - images['pole']).mean(), np.abs(images['late'] - images['pole']).mean()) < .1:
        raise ValueError('Stationary sky under a moving stellar clock')


def check_limb(images):
    # At the tangent, varying only observer altitude alters the exposed
    # column of air. A flat clamped meridian loses the first elevation step.
    def band(key):
        return region(images[key], .47, .728, .53, .751).mean(axis=(0, 1))

    low, mid, high = (band(k)[0] for k in ('under', 'climb', 'above'))
    if mid < low + 3 or high < mid + 1:
        raise ValueError('The solar limb did not move with eye altitude')
    if np.abs(images['under'] - images['return']).mean() > 1:
        raise ValueError('Aerial changes persisted after restoring eye height')
    keys = ('afternoon', 'direct', 'edge', 'red', 'under')
    green = [band(k)[1] for k in keys]
    if min(np.subtract(green[:-1], green[1:])) < 1 or green[0] < green[-1] + 50:
        raise ValueError('The grazing path did not attenuate green toward sunset')
    if band('clear')[2] < band('clear')[0] + 8 or band('floor')[0] < band('floor')[2] + 35:
        raise ValueError('Horizon did not transition between blue daylight and red twilight')
    for a, b in [('belt', 'shade'), ('shade', 'violet')]:
        if np.abs(images[a] - images[b]).mean() < 2:
            raise ValueError('The antisolar twilight arch stopped responding to the terminator')

    # The upper limb is still in view. The extincted lower arc must
    # already have lost its blue contribution below the geometric horizon.
    top = images['edge'][407:413, 636:647, 2].mean()
    bottom = images['edge'][439:445, 636:647, 2].mean()
    if top < 165 or bottom > 183 or top < bottom + 30:
        raise ValueError('The setting solar disk was not clipped by the horizon')
    moonrise = images['belt'][407:413, 621:642].mean(axis=(0, 1))
    if moonrise[0] < moonrise[2] + 70:
        raise ValueError(f'The moon bypassed the grazing air column {moonrise}')

    # At the visible limb the stellar background is still buried by
    # solar scattering. Resolve it continuously as the planet shades the air.
    def peaks(name):
        luminance = images[name][20:306, 50:-50].mean(axis=2)
        smooth = sum(np.roll(luminance, d, axis=a) for d in (-4, 4) for a in (0, 1)) * .25
        return (luminance - smooth > 42).sum()

    light, fading, night = [peaks(k) for k in ('edge', 'floor', 'violet')]
    if light > 8 or fading < 40 or night < max(420, 2 * fading):
        raise ValueError(f'Twilight stellar contrast inconsistent {light}, {fading}, {night}')


def check_air(images):
    def zenith(name):
        return region(images[name], .08, .03, .92, .52).mean(axis=(0, 1))

    plain = zenith('clear')
    # Away from the sun the whole sky darkens. Around the solar disc,
    # forward Mie scattering can increase the red channel in light rain.
    def side(name):
        return region(images[name], .08, .03, .42, .32).mean(axis=(0, 1))

    def aureole(name):
        return images[name][36:160, 840:970].mean(axis=(0, 1))

    if np.min(side('clear') - side('damp')) < 6 or np.min(side('damp') - side('storm')) < 12:
        raise ValueError('The reused atmosphere table ignored local precipitation')
    forward = aureole('damp') - aureole('clear')
    if forward[0] < 8 or forward[2] > -6 or (aureole('damp') - aureole('storm')).min() < 12:
        raise ValueError(f'Unexpected forward scattering around the sun {forward}')
    if np.min(plain - zenith('dusk')) < 10:
        raise ValueError('Reusing optical columns froze the solar direction')
    if not zenith('dust')[0] > zenith('jungle')[0] + 2 > plain[0] + 4:
        raise ValueError('Aerosol changes did not respond to local climate')
    for name in ('restore', 'return', 'clean'):
        if np.abs(images[name] - images['clear']).mean() > .5:
            raise ValueError(f'{name} retained stale column lighting')


def check_moon(images):
    y, x = np.mgrid[-30:30, -30:30] + .5
    circle = np.hypot(x, y) < 24
    rim = circle & (np.hypot(x, y) > 21)
    core = np.hypot(x, y) < 9

    def disk(key):
        return images[key][330:390, 610:670].mean(axis=2)

    phases = np.stack([disk(f'phase-{n}') for n in range(8)])
    light = phases[:, circle].mean(axis=1)
    if np.any(np.diff(light[:5]) > -4) or light[0] < 90 or light[4] > 3:
        raise ValueError(f'Lunar illumination sequence failed {light}')
    if np.max(np.abs(light[1:4] - light[7:4:-1])) > 4:
        raise ValueError('Waxing and waning hemispheres disagree')
    centres = np.sum(phases * x * circle, axis=(1, 2)) / np.maximum(1, np.sum(phases * circle, axis=(1, 2)))
    if not (centres[3] < centres[2] - 3 < -10 and centres[5] > centres[6] + 3 > 10):
        raise ValueError(f'Lunar terminator did not cross the disk {centres}')
    if phases[0][core].mean() < phases[0][rim].mean() + 30:
        raise ValueError('The illuminated limb lost its cosine falloff')
    if disk('storm')[circle].mean() > .45 * light[0]:
        raise ValueError('The lunar disk was not extinguished in rain')
    if any(np.abs(disk(k) - phases[0]).mean() > 1 for k in ('sorted', 'return')):
        raise ValueError('Lunar cycle or transparency path changed the full moon')
    # Look away from the sun. Direct sunlight must retreat upwards
    # through the column before the nocturnal airglow becomes dominant.
    keys = ('west', 'sunset', 'after', 'arch', 'twilight')
    red = [region(images[k], .45, .16, .55, .25)[:, :, 0].mean() for k in keys]
    if min(np.subtract(red[:-1], red[1:])) < 6:
        raise ValueError(f'Twilight brightened as the sun sank {red}')
    if region(images['midnight'], .44, .41, .56, .59)[:, :, 2].mean() < 30:
        raise ValueError('Missing night atmosphere')
    if np.abs(images['night'] - images['midnight']).mean() < 3:
        raise ValueError('Sky remained fixed after moonrise')


def check_reach(images):
    # The plate at Y=311 is 15 sections above the eye and 82 blocks
    # behind it. Its projection falls on the front of the white wall.
    def core(key):
        return region(images[key], .463, .486, .537, .535).mean(axis=(0, 1))

    if core('clear').min() < 240:
        raise ValueError('The receiver must be fully lit after removing the plate')
    for key in ('behind', 'high', 'returned', 'restored'):
        if core(key).max() > 12:
            raise ValueError(f'The elevated offscreen caster disappeared in {key}')
    red, green, blue = core('amber')
    if not (red > 207 and red > green + 32 and green > blue + 13 and blue > 95):
        raise ValueError(f'Missing spectral transmission from the same plate {red}, {green}, {blue}')
    if np.abs(images['above'] - images['behind']).mean() < 32:
        raise ValueError('The camera never turned away from the shadow')
    for name in ('returned', 'restored'):
        area = np.abs(images[name] - images['behind'])[320:440, 506:774]
        if area.mean() > 2:
            raise ValueError(f'Shadow footprint changed after {name}')

    # The source, optical path and receiver are identical. At fixed
    # incidence the white and amber dyes preserve the same red band.
    neutral = core('white')
    if np.ptp(neutral) > 2 or abs(neutral[0] - red) > 3:
        raise ValueError('The clear band changed under a dye-only substitution')
    ice, gel, honey = core('ice'), core('gel'), core('resin')
    if not (ice[2] > neutral[2] + 3 and ice[0] + 20 < ice[1] < ice[2] - 25):
        raise ValueError(f'Ice lost its low-loss blue band {ice}')
    if not (gel[1] > 220 and gel[1] > max(gel[0], gel[2]) + 75 and abs(gel[0] - gel[2]) < 10):
        raise ValueError(f'Slime counted the inset mesh as an additional wall {gel}')
    if not (honey[0] > honey[1] + 48 and honey[1] > honey[2] + 77):
        raise ValueError(f'Honey transmission lost its blue absorption {honey}')

    # Tinted glass blocks emitted light even when colour filtering is disabled.
    for key in ('tinted', 'tinted-plain'):
        if np.abs(core(key) - core('behind')).max() > 2:
            raise ValueError(f'Tinted glass leaked direct light in {key}')


def check_inset(images):
    # The receiver is relief-mapped. Compare average primaries over the
    # same part of the wall for the empty, blocked and single-shell views.
    def core(key):
        return region(images[key], .463, .486, .537, .535).mean(axis=(0, 1))

    direct, wall = core('clear'), core('behind')
    if direct.min() < 210 or wall.max() > 12:
        raise ValueError(f'Invalid inset receiver controls {direct}, {wall}')
    slime, honey = core('gel') / direct, core('resin') / direct
    if not (.78 < slime[1] < .98 and slime[1] > max(slime[0], slime[2]) + .15 and abs(slime[0] - slime[2]) < .05):
        raise ValueError(f'Single inset slime no longer filters the light {slime}')
    if not (.72 < honey[0] < .96 and honey[0] > honey[1] + .16 and honey[1] > honey[2] + .19):
        raise ValueError(f'Single inset honey no longer absorbs blue light {honey}')


def check_grille(images):
    # Look below the silhouette, excluding the frame of the pool. At the
    # blue-sky openings the reference has no geometry in the reflection.
    def loss(key, ref):
        return region(images[ref] - images[key], .341, .606, .659, .726)[:, :, 2]

    for key, ref in (('grille', 'empty'), ('ice', 'ice-empty')):
        contrast = loss(key, ref)
        intermediate = np.mean((contrast > 0) & (contrast <= 5))
        if intermediate < .045 or (contrast < 1).mean() < .12 or (contrast > 15).mean() < .08:
            raise ValueError(f'Reflection missed partial or opaque coverage on {key}, fraction {intermediate}')
    glass = [loss(k, 'empty').mean() for k in ('grille', 'foliage', 'wall')]
    pool = [loss(k, 'pool-empty').mean() for k in ('pool', 'pool-leaves', 'pool-wall')]
    for grille, leaves, wall in (glass, pool):
        if not (wall > 6 and .15 < grille / wall < .6 and .62 < leaves / wall < .93):
            raise ValueError(f'Broken reflection coverage through trees and bars {grille}, {leaves}, {wall}')
    if loss('pit', 'pit-empty').mean() < 20:
        raise ValueError('Opaque metal lost the same reflected grille')
    for key, ref in (('forward', 'grille'), ('removed', 'empty')):
        if np.abs(images[key] - images[ref]).mean() > 1:
            raise ValueError(f'Reflection did not recover on {key}')


def check_contact(images):
    # Only the LabPBR emission channel changes on the floor. At -2 EV
    # these samples fall in the linear portion of the Neutral operator.
    def linear(image):
        x = image[270:692, 208:1072] / 255
        return np.where(x <= .04045, x / 12.92, ((x + .055) / 1.055) ** 2.4)

    c = {name: linear(image) for name, image in images.items()}
    for medium in ('dry', 'wet'):
        gain = c[medium + '-open'] - c[medium]
        area = gain[:, :, 1] > .02
        if area.sum() < 50000:
            raise ValueError(f'{medium} receiver did not switch to the luminous material')
        plain = c[medium] - c[medium + '-shadow']
        lit = c[medium + '-open'] - c[medium + '-lit']
        if np.percentile(np.abs(plain[area] - lit[area]), 99.9) > .01:
            raise ValueError(f'{medium} contact shadow removed emissive radiance')
        if medium == 'dry':
            if (plain[area, 0] > .08).sum() < 25000 or (plain[area, 0] < .01).sum() < 30000:
                raise ValueError('Expected contact and unobstructed sunlight on the same floor')
        elif np.percentile(np.abs(plain[area]), 99.9) > .004:
            raise ValueError('Water path already accounts for the submerged blockers')
    for a, b in (('wet-open', 'wet-restored'), ('wet-lit', 'wet-bright'), ('wet-shadow', 'wet-repeat')):
        if np.max(np.abs(images[a] - images[b])) > 1:
            raise ValueError(f'Unstable water or emission between {a} and {b}')

    # In the interior of these straight steps a missing traversal cell
    # makes a one-pixel hole. The finite reach must taper continuously.
    shadow = (images['dry'] - images['dry-shadow'])[:, 70:-70, 0]
    for strip in (shadow[421:449], shadow[635:681]):
        if np.max(np.abs(np.diff(strip, axis=1))) > 3:
            raise ValueError('Interrupted screen-space traversal along a straight edge')
        profile = strip.mean(axis=1)
        if (profile[0] < 45 or profile[-1] > 2 or np.max(np.diff(profile)) > 1
                or np.min(np.diff(profile)) < -14 or np.sum((profile > 10) & (profile < 55)) < 5):
            raise ValueError('Contact weight did not decay continuously toward the end of the ray')


def check_frost(images):
    # The first trace of snow used to switch the concrete receiver to
    # the full cloth lobe. The wool strip on the right keeps that lobe.
    def patch(name, wool):
        if wool:
            return region(images[name], .89, .55, .96, .78)
        return region(images[name], .24, .42, .57, .80)

    for wool in (False, True):
        clear = patch('clear', wool)
        for key in ('first', 'return'):
            delta = np.abs(patch(key, wool) - clear)
            if delta.mean() > .2 or np.percentile(delta, 99) > 1:
                raise ValueError(f'A discontinuous sheen appeared at {key}, wool={wool}')
        thin = patch('dust', wool).mean() - clear.mean()
        if not 1 < thin < 4:
            raise ValueError('The thin frost should retain most of the substrate')
        for key in ('settled', 'deep'):
            gain = (patch(key, wool) - clear).mean(axis=(0, 1))
            if gain.min() < 4 * thin or gain[2] < gain[0] + 2:
                raise ValueError(f'{key} did not leave a cool scattering layer on the surface')


def check_transport(images):
    # The camera moves along the surface normal of the same iron wall.
    # Subtracting glossy-off from glossy-on cancels the in-scattered light.
    # The centre strip stays on the linear portion of the Neutral curve.
    def strip(key):
        return images[key][352:368, 550:730]

    def linear(key):
        rgb = strip(key) / 255
        return np.where(rgb <= .04045, rgb / 12.92, ((rgb + .055) / 1.055) ** 2.4)

    def gain(key):
        return (linear(key + '-gloss') - linear(key)).mean(axis=(0, 1))

    source = strip('near-probe').mean((0, 1))
    for key in ('middle-probe', 'far-probe'):
        if source.min() < 90 or np.max(np.abs(strip(key).mean((0, 1)) - source)) > 3:
            raise ValueError(f'{key} changed the pre-transport brightness of the reflected sky')
    near = gain('near')
    if near.min() < .007:
        raise ValueError('No specular contribution reached the submerged camera')
    # Four more blocks of swamp water. The 26.4 tint is #617b64,
    # turbidity 227/255. Allow for fog visibility and 8-bit quantisation.
    expected = np.exp(-4 * np.array([.52831, .48680, .62349]))
    if np.max(np.abs(gain('middle') / near - expected)) > .025:
        raise ValueError('Reflected light did not follow the spectral extinction of the camera path')
    if np.max(np.abs(gain('far') / near)) > .01:
        raise ValueError('Specular radiance survived fifteen blocks of turbid water')


def check_paths(images):
    # The emitter and the iron floor remain stationary. Both debug views
    # show incident light before camera transport or glass compositing.
    for mode in ('ssr', 'ssgi'):
        def strip(name, top=462, bottom=480):
            return images[f'{name}-{mode}'][top:bottom, 320:960].mean((0, 1))

        reference = strip('open')
        if reference.min() < 85:
            raise ValueError(f'{mode} did not reach the emitting wall')
        for key in ('off', 'restore'):
            if np.max(np.abs(strip(key) - reference)) > 2:
                raise ValueError(f'{mode} retained a filter after {key}')
        for key in ('red', 'cyan', 'wet'):
            if np.max(np.abs(strip(key, 410, 421) - strip('open', 410, 421))) > 2:
                raise ValueError(f'{key} affected {mode} rays that stayed on the emitter side')
        red, cyan = strip('red') / reference, strip('cyan') / reference
        if red[0] < max(red[1:]) + .2 or cyan[2] < cyan[0] + .09:
            raise ValueError(f'{mode} did not distinguish red and cyan on the reflected path')
        if (strip('stack') > np.minimum(strip('red'), strip('cyan')) - 4).any():
            raise ValueError(f'{mode} missed the second pane')
        wet = strip('wet') / reference
        if not (.5 < wet.min() and wet.max() < .96 and wet[2] < wet[0] - .05):
            raise ValueError(f'{mode} did not attenuate across the swamp water layer')


def check_occlusion(images):
    for key in ('slit', 'close', 'albedo', 'hiZ', 'foliage', 'sorted', 'opened'):
        delta = np.abs(images[key] - images[key + '-reference'])
        if delta.max() > 1:
            raise ValueError(f'{key} changed coverage after culling, peak error {delta.max()}')
    if np.abs(images['opened'] - images['slit']).mean() < 20 or images['foliage'].std() < 10:
        raise ValueError('Missing disocclusion or terrain material control')
    for key in ('close', 'sorted'):
        if np.abs(images[key + '-reference'] - images[key + '-repeat']).max() > 1:
            raise ValueError(f'Unculled {key} reference changed across repeated draws')


def check_status(images):
    def center(key):
        return region(images[key], .235, .28, .405, .60).mean(axis=(0, 1))

    vision = images['vision']
    if not (images['cavern'].mean() < 12 < vision.mean() < 100 and vision.std() > 16
            and center('vision')[1] > center('vision')[0] + 30):
        raise ValueError('Night vision did not retain dark-scene chroma or contrast')
    if not (images['blindness'].mean() < 12 < images['darkness'].mean() < images['gallery'].mean() - 15
            and np.abs(images['clear-sight'] - images['gallery']).mean() < 2):
        raise ValueError('Sight restriction, relative strength or recovery failed')
    frost = images['powder'].mean(axis=(0, 1))
    lava = images['immersed'].mean(axis=(0, 1))
    if not (frost[2] > frost[0] + 32 and frost[0] > 140 and lava[0] > lava[2] + 60
            and images['exterior'].std() > 30):
        raise ValueError('Incorrect spectral extinction for powder snow or lava')
    for key in ('field', 'field-forward'):
        delta = images[key] - images['no-field']
        if not (np.percentile(delta[:, :, 2], 95) > 55 and center(key)[2] > center(key)[0] + 22):
            raise ValueError(f'{key} did not show the luminous border')


def check_celestial(images):
    def core(key):
        return region(images[key], .4, .35, .6, .65).mean(axis=(0, 1))

    if images['moonlight'].mean() < images['new-moon'].mean() + 15:
        raise ValueError('The lunar phase has no effect on direct irradiance')
    for a, b in (('strike', 'thunderhead'), ('lit-cloud', 'dark-cloud')):
        if core(a).min() < core(b).max() + 90:
            raise ValueError(f'{a} did not illuminate the cloud and ground')
    if np.abs(images['thunderhead'] - images['after-strike']).mean() > 2:
        raise ValueError('Lightning energy remained in temporal history')
    sky = core('nebula')
    if not (sky[2] > sky[0] + 25 and sky[0] > sky[1] + 15 and images['nebula'][:, :, 1].std() > 8):
        raise ValueError('Missing directional variation in the End sky')
    if min(core(k)[1] for k in ('end-flash', 'end-south')) < core('end-off-axis')[1] + 30:
        raise ValueError('End flash is not following its sampled pitch and yaw')
    if core('obsidian-flash')[1] < core('obsidian')[1] + 70:
        raise ValueError('The End flash did not reach the towers')


def check_particles(images):
    def light(x):
        return region(images['embers'], x - .043, .42, x + .043, .58).mean(axis=(0, 1))

    rod, spark, lava, soul, flame = map(light, (.211, .353, .497, .641, .784))
    if not (rod.min() > 36 and spark.min() > 55 and lava[0] > lava[2] + 32
            and flame[0] > flame[2] + 32 and soul[2] > soul[0] + 18):
        raise ValueError(f'Particle spectra or intensity missing: {rod}, {spark}, {lava}, {soul}, {flame}')
    if np.abs(images['embers'] - images['embers-forward']).mean() > 1.25:
        raise ValueError('Particle energy disagrees between OIT and forward')
    if np.percentile(images['burst'] - images['unlit'], 99) < 195:
        raise ValueError('Explosion lost its emissive core')
    soft, hard, clear = (np.abs(images[k] - images['smoke-empty']).mean()
                         for k in ('smoke-soft', 'smoke-hard', 'smoke-clear'))
    if hard < .18 or soft > hard * .35 or clear < .22:
        raise ValueError(f'Soft-particle depth fade failed: {soft}, {hard}, {clear}')
    if np.count_nonzero(images['smoke-reactive'] - images['smoke-reactive-empty'] > 30) < 20000:
        raise ValueError('Smoke did not reach the temporal reactive mask')


def check_transmission(images):
    def floor(key):
        return region(images[key], .28, .56, .69, .70).mean(axis=(0, 1))

    leaf, cutout, direct = map(floor, ('canopy', 'cutout', 'sunlit'))
    if not (cutout[1] + 10 < leaf[1] < direct[1] - 3 and leaf[1] - leaf[0] > 12 and leaf[2] < cutout[2] - 4):
        raise ValueError(f'Expected partial, coloured canopy transmission: {leaf}, {cutout}, {direct}')
    for tiled, sorted_frame in (('filters', 'forward-filters'), ('ice-slab', 'ice-forward')):
        delta = np.abs(images[tiled] - images[sorted_frame])
        if delta.mean() > 1 or np.percentile(delta, 99) > 5:
            raise ValueError(f'OIT and sorted coverage disagree on {tiled}')
    blue, slime, honey, red = (region(images['filters'], x - .05, .20, x + .05, .66).mean(axis=(0, 1))
                               for x in (.12, .33, .61, .87))
    if not (blue[2] > blue[0] + 38 and slime[1] > slime[0] + 20 and honey[0] > honey[2] + 58 and red[0] > red[1] + 24):
        raise ValueError(f'Filter spectra lost: {blue}, {slime}, {honey}, {red}')
    if np.abs(images['filters'] - images['flat-filters']).mean() < 10:
        raise ValueError('Slab transport did not affect the transmitted grating')
    if np.percentile(np.abs(images['ice-slab'] - images['ice-shift']), 95) < 18:
        raise ValueError('Ice lost view-dependent detail')


def check_intrinsic(images):
    # The green debug channel is luminance of F0. Compare with independently
    # measured host and ore texels from the albedo capture of the same wall.
    base = region(images['ore-base'], .02, .16, .98, .84)
    optics = region(images['ore-optics'], .02, .16, .98, .84)
    chroma = np.ptp(base, axis=2)
    mineral = optics[chroma > 52]
    host = optics[chroma < 10]
    if min(len(mineral), len(host)) < 30000:
        raise ValueError('Test ore wall missing identifiable veins or host')
    if np.median(mineral[:, 1]) - np.median(host[:, 1]) < 94 or np.median(host[:, 0] - 190) < 28:
        raise ValueError('Metal response leaked from ore to its host')
    for x in (.08, .34, .66, .92):
        ore = region(images['nether-ores'], x - .05, .16, x + .05, .84)
        if np.ptp(np.percentile(ore[:, :, 0], [6, 94])) < 45:
            raise ValueError('Dark mineral or netherrack classification collapsed')
    copper = [np.median(region(images['oxidation'], x - .04, .28, x + .04, .72), axis=(0, 1))
              for x in (.08, .34, .66, .92)]
    if not (np.all(np.diff(copper, axis=0)[:, 0] > 12) and np.all(np.diff(copper, axis=0)[:, 1] < -18)):
        raise ValueError(f'Oxidation must increase roughness and decrease F0: {copper}')
    outside = np.abs(images['anchored'] - images['storm-bend'])
    inside = np.abs(images['sheltered'] - images['sheltered-gust'])
    if np.percentile(region(outside, .06, .31, .94, .68), 95) < 32 or inside.mean() > .04:
        raise ValueError('Sky visibility failed to isolate the indoor wind field')


def check_materials(images):
    # Normal R=230 maps to about 244 on the debug view. In the flat
    # control only one texel per twelve has that normal. Across the same
    # aperture either grazing ray should encounter a rib before the floor.
    for key in ('ribs-left', 'ribs-right', 'ribs-flat'):
        normals = region(images[key], .45, .24, .55, .76)
        coverage = np.mean((normals[:, :, 0] > 225) & (normals[:, :, 2] < 240))
        if not (.05 < coverage < .13 if key == 'ribs-flat' else coverage > .92):
            raise ValueError(f'{key} one-texel relief coverage was {coverage:.3f}')
    # Only specular alpha changes at the center seam. Check flat interiors, away from bloom and horizon.
    tile = images['emission-sentinel']
    bright = np.median(region(tile, .20, .38, .37, .62), axis=(0, 1))
    dark = np.median(region(tile, .63, .38, .80, .62), axis=(0, 1))
    if not np.all(bright > dark + 25) or dark[0] < 20:
        raise ValueError(f'LabPBR emission 254 / 255 sentinel mismatch: {bright} / {dark}')
    bricks = region(images['relief'], .53, .20, .95, .82)
    if np.percentile(bricks[:, :, 0], 85) - np.percentile(bricks[:, :, 0], 15) < 38:
        raise ValueError('Oblique relief lost its recessed mortar')
    copper = region(images['conductors'], .20, .60, .80, .90)
    if not (np.any(copper[:, :, 0] > copper[:, :, 1] + 16)
            and np.any(copper[:, :, 1] > copper[:, :, 0] + 16)):
        raise ValueError('Copper oxidation steps missing')
    # Independent atlas rectangles must preserve the same four material quadrants.
    for name in ('mixed-normal', 'mixed-optics', 'rectangular-normal', 'rectangular-optics'):
        if name.endswith('normal'):
            red, green, blue = (137, 225), (137, 225), 238
        else:
            red, green, blue = (136, 240), (56, 243), 255
        for x in (.05, .55):
            face = region(images[name], x, .25, x + .40, .75)
            for r in red:
                for g in green:
                    covered = np.max(np.abs(face - [r, g, blue]), axis=2) <= 2
                    if covered.mean() < .16:
                        raise ValueError(f'{name} lost quadrant {(r, g)} at x={x}')
    presets = region(images['lab-metal'], .1, .15, .9, .65)
    f0 = presets[:, :, 1]
    if (np.abs(presets[:, :, 0] - 133) < 2).mean() < .99 or np.ptp(np.percentile(f0, (5, 95))) < 52:
        raise ValueError('LabPBR conductor presets must preserve smoothness and vary F0')
    diff = np.max(np.abs(images['recessed-albedo'] - images['flush-albedo']), axis=2)
    if not (.02 < (diff > 18).mean() < .18 and (diff <= 1).mean() > .75):
        raise ValueError('Oblique parallax must displace the mortar and preserve the flat brick tops')

    # The exposed floor shares the same untextured albedo on concrete,
    # wool and moss. The row of copper blocks remains fixed as a control.
    for i in (1, 2):
        same = images['cloth-base-0'] - images[f'cloth-base-{i}']
        if np.abs(same).mean() > .2:
            raise ValueError('The fibre comparison did not use identical albedo')
        face = images[f'cloth-day-{i}'] - images['cloth-day-0']
        grazing = images[f'cloth-angle-{i}'] - images['cloth-angle-0']
        if np.abs(region(face, .32, .32, .67, .48)).mean() > .25:
            raise ValueError('The unchanged copper control was affected by the fabric')
        if np.abs(region(face, .33, .68, .67, .86)).mean() > 2:
            raise ValueError('The fibre lobe removed too much energy at normal incidence')
        sheen = region(grazing, .42, .475, .62, .53).mean((0, 1))
        if sheen[2] <= .45 or sheen[2] - sheen[0] < 1.15:
            raise ValueError('Missing the less saturated grazing fibre return')


def check_shadows(images):
    shadow = images['behind-camera']
    control = images['open-sky']
    blue = np.median(region(shadow, .28, .57, .38, .69), axis=(0, 1))
    red = np.median(region(shadow, .62, .57, .72, .69), axis=(0, 1))
    dark = region(shadow, .46, .57, .54, .69)
    if blue[2] - blue[0] < 18 or red[0] - red[1] < 18:
        raise ValueError(f'Off-camera stained glass failed: {blue}, {red}')
    if region(control, .46, .57, .54, .69).mean() - dark.mean() < 18:
        raise ValueError('Removing the off-camera opaque caster did not restore direct light')
    # In the fixed cloudy frame the diffuse sky is blue. Compare with
    # the same overcast receiver to isolate the filtered direct beam.
    cloudy = images['cloud-filter']
    open_cloud = images['cloud-open']
    if region(control - open_cloud, .28, .57, .72, .69).mean() < 6:
        raise ValueError('The cloudy control did not attenuate the direct beam')
    loss = open_cloud - cloudy
    blue_loss = np.median(region(loss, .28, .57, .38, .69), axis=(0, 1))
    red_loss = np.median(region(loss, .62, .57, .72, .69), axis=(0, 1))
    if blue_loss[0] < blue_loss[2] + 12 or red_loss[1] < red_loss[0] + 7:
        raise ValueError(f'Overcast transmission lost its spectrum: {blue_loss}, {red_loss}')
    difference = region(np.abs(shadow - images['returned']), .2, .54, .8, .74)
    if np.percentile(difference, 99) > 5:
        raise ValueError('Shadow projection changed after camera rotation')
    for x0, x1 in ((.295, .37), (.62, .70)):
        def patch(name):
            return region(images[name], x0, .57, x1, .68)
        single = patch('upper-filter')
        if np.percentile(np.abs(single - patch('buried-filter')), 99) > 2:
            raise ValueError('An interface behind the opaque receiver contaminated its shadow')
        stacked = (single - patch('stacked-filters')).mean(axis=(0, 1))
        if min(stacked[0], stacked[2]) < stacked[1] + 18:
            raise ValueError('A second lime glass layer did not multiply the transmitted spectrum')
    for x0, x1 in ((.29, .38), (.65, .73)):
        drop = region(control - images['overhead'], x0, .63, x1, .72)
        if np.mean(drop > 24) < .48:
            raise ValueError('Off-frustum sheep or chest did not cast a sun shadow')
    if np.percentile(np.abs(images['overhead-returned'] - images['overhead']), 99) > 4:
        raise ValueError('Actor shadow depends on the main view')
    for key in ('point-room', 'point-no-atlas'):
        shadow = region(images[key] - images['point-actor'], .38, .39, .58, .63)
        if shadow.mean() < 3 or np.percentile(shadow, 95) < 8:
            raise ValueError(f'Off-camera actor did not block the torch relative to {key}')


def check_optics(images):
    def pool(key):
        return region(images[key], .27, .45, .70, .94)

    for key in ('warm', 'open-warm', 'cool', 'open-cool', 'sorted-cool'):
        red, green, blue = np.percentile(pool(key), 99.8, axis=(0, 1))
        if green < 65 or (red - blue if key.endswith('warm') else blue - red) < 50:
            raise ValueError(f'{key} lost the lantern spectrum on the water surface')
    if max(pool(key).max() for key in ('unlit', 'occluded', 'dark-wall')) > 10:
        raise ValueError('A disabled or occluded lamp lit the water surface')
    if np.abs(pool('open-cool') - pool('sorted-cool')).mean() > 1:
        raise ValueError('Lantern highlights changed with transparency mode')

    # Track the left edge of a red tile through one block of shallow water.
    # Blending in the original floor a second time creates a parallel edge.
    def edges(key):
        rows = region(images[key], .18, .42, .36, .55)
        drop = -np.diff(rows[:, :, 1], axis=1)
        positions = np.argmax(drop, axis=1) + 1
        if np.median(drop.max(axis=1)) < 30 or not np.all(positions < rows.shape[1] - 48):
            raise ValueError(f'{key} lost the colored floor')
        return positions, rows[:, :, 1]

    for direct, bent in (('floor-off', 'floor-refract'), ('floor-reflect', 'floor-both')):
        first, channel = edges(bent)
        straight, _ = edges(direct)
        y = np.arange(len(first))
        shift = np.median(straight - first)
        if not 10 < shift < 25 or np.median(np.abs(channel[y, first + 5] - channel[y, first + 32])) > 4:
            raise ValueError(f'{bent} has a missing or duplicate refracted edge')
    if np.abs(images['floor-both'] - images['floor-sorted']).mean() > 1:
        raise ValueError('Refracted floor changed with transparency mode')
    if np.abs(images['floor-both'] - images['floor-refract']).mean() < .25:
        raise ValueError('Screen reflection had no effect on the water surface')


def check_ripples(images):
    def changed(key):
        delta = np.abs(images[key] - images['still']).max(axis=2)
        # The stone wall separates the wave emitter from the far half of this pool.
        if region(delta, 0., 0., 1., .36).max() > 6:
            raise ValueError(f'{key} leaked a disturbance through a dry wall')
        return np.mean(delta > 10)

    moving, coasting, settled = map(changed, ('moving', 'coasting', 'settled'))
    if not (.005 < moving < .05 and .05 * moving < coasting < .65 * moving and settled < .0001):
        raise ValueError(f'Invalid wake formation or damping: {moving}, {coasting}, {settled}')


def check_weather(images):
    def sides(key):
        return tuple(np.median(region(images[key], x, .25, x + .30, .75)[:, :, 0]) for x in (.12, .58))

    dry, wet, roof, reopened, drying, dried = map(
        sides, ('dry-oak', 'soaked-oak', 'under-glass', 'reopened', 'air-dry', 'sun-dry'))
    for i in range(2):
        if not (wet[i] + 50 < drying[i] < dry[i] - 10 and abs(dried[i] - dry[i]) < 3
                and abs(reopened[i] - wet[i]) < 4):
            raise ValueError('Surface wetting or evaporation failed after a weather or roof change')
    if abs(roof[0] - wet[0]) > 4 or abs(roof[1] - dry[1]) > 4:
        raise ValueError('Glass canopy did not locally shelter the floor from rain')
    exposed, sheltered = sides('porous-roof')
    if exposed + 12 > sheltered:
        raise ValueError('Exposed timber did not darken under rainfall')
    runoff = images['runoff'][:, :, 0]
    ledge = np.median(region(runoff, .255, .35, .275, .68))
    basin = np.median(region(runoff, .73, .35, .75, .68))
    if ledge < basin + 45:
        raise ValueError('The raised ledge retained as much water as the enclosed basin')
    stone, frost, covered = map(sides, ('dry-stone', 'frost', 'snow-glass'))
    if min(frost) < max(stone) + 18 or abs(covered[1] - stone[1]) > 4 or abs(covered[0] - frost[0]) > 4:
        raise ValueError('Snow accumulation did not follow local temperature and overhead cover')
    for key in ('soaked-oak', 'under-glass', 'porous-roof', 'reopened', 'frost'):
        if np.mean(region(images[key], .12, .25, .88, .75)[:, :, 0] == 0) > .001:
            raise ValueError(f'{key} lost opaque surface attributes behind precipitation')


def check_water(images):
    water = images['lagoon']
    if np.abs(water - images['sorted']).mean() > 1:
        raise ValueError('Water coverage changed between OIT and sorted rendering')
    def column(key):
        return region(images[key], .14, .56, .86, .86)
    ocean = column('lagoon').mean((0, 1))
    marsh = column('mangrove').mean((0, 1))
    if ocean[2] < ocean[0] + 35 or marsh[1] < marsh[2] + 16:
        raise ValueError(f'Water optics did not track the biome: {ocean}, {marsh}')
    if column('reef')[:, :, 1].std() < column('turbid')[:, :, 1].std() + 5:
        raise ValueError('Suspended particles did not attenuate underwater contrast')
    if np.abs(column('lagoon') - column('storm')).mean() < 8:
        raise ValueError('Surface did not respond to storm conditions')
    # The bottom two vertical stripes must not jump sideways at a refraction miss.
    strip = region(water, .17, .75, .83, .993)
    for view in (strip, strip[:, ::-1]):
        # The prismarine highlights cross an absolute green threshold.
        # Follow the steepest sand-to-stripe step across the reconstruction footprint.
        green = view[:, :view.shape[1] // 4, 1]
        contrast = green[:, :-3] - green[:, 3:]
        if np.min(np.max(contrast, axis=1)) < 25:
            raise ValueError('A refracted stripe disappeared at the viewport edge')
        edges = np.argmax(contrast, axis=1)
        if np.any(edges == 0) or np.max(np.abs(np.diff(edges))) > 6 or np.max(np.abs(edges[8:] - edges[:-8])) > 10:
            raise ValueError('A discontinuity appeared at the refraction viewport edge')
    meniscus = np.abs(images['waterline'] - images['waterline-off'])
    if region(meniscus, .18, .57, .82, .80).mean() < 15 or region(meniscus, .18, .04, .82, .27).mean() > 3:
        raise ValueError('The waterline failed to separate the air and water paths')
    dome = images['window']
    if region(dome, .38, .36, .62, .62)[:, :, 0].mean() < region(dome, .01, .86, .07, .98)[:, :, 0].mean() + 9:
        raise ValueError('No transition to internal reflection at the edge of the Snell window')
    if np.percentile(np.abs(images['exit'] - images['lens-off']), 99.9) < 5:
        raise ValueError('No lens response on leaving water')
    lava = column('lava')
    if lava[:, :, 0].std() < 20 or lava[:, :, 0].mean() < lava[:, :, 2].mean() + 40:
        raise ValueError('Lava lost its cool crust or its luminous fractures')
    if np.percentile(np.abs(lava - column('heat-off')), 99.5) < 4:
        raise ValueError('Missing thermal deflection above lava')


def check_reflections(images):
    def reflection(frame):
        green = region(frame, .345, .583, .43, .681).mean((0, 1))
        red = region(frame, .566, .583, .652, .681).mean((0, 1))
        return green[1] - green[0] + red[0] - red[1]
    wall = region(images['ice'], .473, .246, .526, .315)
    if np.percentile(np.abs(np.diff(wall, axis=0)), 99) > 6:
        raise ValueError('Half-precision surface validation introduced rings in the wall lighting')
    ice = reflection(images['ice'] - images['sky-only'])
    metal = reflection(images['metal'])
    stone = reflection(images['rough'])
    if ice < 2 or metal < 50 or stone < 2 or metal < stone * 2:
        raise ValueError(f'Specular response did not track the two coloured pillars: {ice}, {metal}, {stone}')
    if reflection(images['water']) < 8 or np.abs(images['water'] - images['forward-water']).mean() > 1:
        raise ValueError('Inconsistent water reflections on the OIT and sorted paths')


def check_indirect(images):
    lost = images['baseline'] - images['gtao']
    if np.percentile(lost, 99.5) < 4:
        raise ValueError('Horizon integration did not darken occluded geometry')
    # Interior white receivers on either side of the back wall, excluding the coloured walls.
    bounce = images['bounce'] - images['gtao']
    left = region(bounce, .352, .486, .383, .569).mean((0, 1))
    right = region(bounce, .617, .486, .648, .569).mean((0, 1))
    if left[2] < left[0] + .4 or right[0] < right[2] + .4:
        raise ValueError(f'Colour transfer missing on neutral receivers: {left}, {right}')
    if np.abs(images['baseline'] - images['restored']).mean() > .5:
        raise ValueError('Switching off screen lighting failed to restore the baseline')
    if np.percentile(images['bounce'] - images['contact'], 99.99) < 10:
        raise ValueError('No contact shadows detected')


def check_exposure(images):
    manual = images['manual'].mean()
    bright = images['sun-adapted'].mean()
    dark = images['cave'].mean()
    adapted = images['cave-adapted'].mean()
    if manual - images['reduce'].mean() < 18 or bright >= manual - 8:
        raise ValueError('Manual EV or the sunny-scene meter did not reduce radiance')
    if adapted <= dark + 18 or images['cave-bias'].mean() >= adapted - 10 or adapted >= bright:
        raise ValueError('Dark adaptation or the user exposure bias is missing')
    if np.abs(images['returned'] - images['sun-adapted']).mean() > 3:
        raise ValueError('Exposure did not recover after returning to daylight')
    if np.abs(images['aces'] - images['neutral']).mean() < 3 or np.abs(images['manual'] - images['aces']).mean() < 8:
        raise ValueError('Missing SDR transfer operator')
    scatter = images['cave-glow'] - images['cave-plain']
    if np.percentile(scatter, 99.9) < 4 or abs(scatter.mean()) > 1:
        raise ValueError('Lens scattering failed to redistribute the lamp radiance locally')


def check_temporal(images):
    native, half = images['native'], images['half']
    baseline = np.abs(images['bilinear'] - native).mean()
    if baseline < .5 or np.abs(half - native).mean() > .75 * baseline or np.abs(images['odd'] - native).mean() > .75 * baseline:
        raise ValueError('Temporal reconstruction failed to improve over spatial upsampling')
    for key in ('half-again', 'scale-returned'):
        if np.abs(images[key] - half).mean() > .75:
            raise ValueError(f'History failed to converge after a scale or camera change in {key}')
    if np.abs(images['motion'] - half).mean() < 8:
        raise ValueError('Camera motion did not reach the renderer')

    def edges(frame):
        return np.abs(np.diff(region(frame, .235, .303, .742, .539), axis=1)).mean()

    if edges(half) <= edges(images['soft']) * 1.014 or edges(images['wire']) <= 2 * edges(half):
        raise ValueError('Missing reconstruction sharpening or native wireframe bypass')


def check_atmosphere(images):
    def sky(key):
        return region(images[key], .06, .03, .94, .55)
    noon = sky('zenith')
    sunset = sky('sunset')
    night = sky('night')
    if noon.mean() < night.mean() + 40 or sunset[:, :, 0].mean() < sunset[:, :, 1].mean() + 8:
        raise ValueError('Solar elevation did not change atmospheric radiance and chromaticity')
    if np.abs(sky('twilight') - sunset).mean() < 6:
        raise ValueError('Sky view did not follow the moving terminator')
    if np.abs(sky('no-clouds') - noon).mean() < 8 or np.abs(sky('storm') - noon).mean() < 8:
        raise ValueError('Cloud cover did not respond to cloud settings or precipitation')


def check_carried(images):
    # Compare diffuse patches on the wall, away from the stand and item textures.
    def patch(name, right=False):
        left = .61 if right else .25
        return region(images[name], left, .61, left + .14, .75).mean((0, 1))

    empty = patch('unlit')
    if np.max(np.abs(patch('released') - empty)) > 3 or np.max(np.abs(patch('dropped-false') - empty)) > 3:
        raise ValueError('An extinguished or released item retained its light')
    for source in ('lit', 'dropped-true'):
        tint = patch(source)
        if tint[0] < empty[0] + 65 or tint[0] < tint[2] + 50:
            raise ValueError(f'Copper bulb ignored the item block state in {source}')
    if patch('warm-right')[0] < patch('warm-right', True)[0] + 12 or patch('warm-left', True)[0] < patch('warm-left')[0] + 12:
        raise ValueError('Exchanging hands did not move the torch between wall receivers')
    if patch('cold-left', True)[2] < patch('cold-left', True)[0] + 42:
        raise ValueError('Soul light in the off hand lost its cold spectrum')
    raised, lowered = [region(images[key], .4, .33, .55, .53).mean((0, 1)) for key in ('raised', 'warm-right')]
    if raised[1] < lowered[1] + 20:
        raise ValueError('Raising only the arm did not move the light above the stand')
    if patch('both')[0] < patch('cold-left')[0] + 55 or patch('both', True)[2] < patch('raised', True)[2] + 40:
        raise ValueError('The two independently submitted arm lights did not coexist')
    if patch('lava-bucket')[0] < patch('lava-bucket')[2] + 88:
        raise ValueError('Missing emission from a non-block item')


def check_lights(images):
    for stage in ('warm-cold', 'far-row'):
        frame = images[stage]
        cold = region(frame, .17, .40, .44, .57).mean((0, 1))
        warm = region(frame, .57, .40, .80, .57).mean((0, 1))
        if cold[2] < cold[0] + 12 or warm[0] < warm[2] + 30:
            raise ValueError(f'Missing warm or soul lights in {stage}: {cold}, {warm}')
    if np.abs(images['dark'] - images['prepare']).mean() > 2:
        raise ValueError('Removed lights remained in the section cache')
    leak = np.abs(images['wall'] - images['occluded'])
    if np.percentile(leak, 99) > 5:
        raise ValueError('The light behind a solid wall reached the camera-facing surface')
    if region(images['exposed'] - images['dark'], .42, .45, .58, .71).mean() < 15:
        raise ValueError('Removing the occluder did not expose the lantern')
    shadow = images['point-lit'] - images['point-blocked']
    center = region(shadow, .46, .50, .54, .86)
    sides = region(shadow, .15, .50, .27, .86)
    if center.mean() < 6 or np.abs(sides).mean() > 3:
        raise ValueError('Missing or incorrectly projected off-screen torch shadow')
    for key in ('item-wall', 'item-sealed'):
        if np.percentile(np.abs(images[key] - images['item-empty']), 99) > 3:
            raise ValueError('A dropped lamp leaked through the wall or the occupancy field is stale')
    direct = images['item-open'] - images['item-empty']
    if np.percentile(direct[:, :, 2], 95) < 18 or np.mean(direct[:, :, 2] - direct[:, :, 0]) < 3:
        raise ValueError('The off-screen soul lantern did not emit blue light')
    # Exclude the beam sprite. Measure the colour reaching the adjacent white wall.
    red, blue, blocked = [region(images[key], .295, .36, .43, .59).mean((0, 1))
                          for key in ('beacon-red', 'beacon-blue', 'beacon-blocked')]
    if not (red[0] > red[2] + 16 and blue[2] > blue[0] + 16
            and min(red[0] - blocked[0], blue[2] - blocked[2]) > 26):
        raise ValueError(f'Coloured beacon sections or obstruction lost: {red} {blue} {blocked}')


def check_diagnostics(images):
    for key in ('albedo', 'normal', 'roughnessF0', 'clusteredLights', 'gtao', 'bentNormal',
                'ssgi', 'ssr', 'hiZ', 'froxels', 'shadows'):
        if images[key].std() < 15 or np.mean(images[key] > 60) < .05:
            raise ValueError(f'Missing or uniform debug channel: {key}')
    # A perforated birch canopy should reflect as partial coverage. The
    # nearby lantern is a positive control against flattening the water.
    scene = images['scene']
    canopy = region(scene, 950 / 1280, 579 / 720, 1105 / 1280, 656 / 720)
    brightness = canopy @ np.array([.2126, .7152, .0722])
    if np.percentile(np.abs(np.diff(brightness, axis=1)), 95) > 7:
        raise ValueError('Binary sky holes in the reflected tree canopy')
    lamp = region(scene, 573 / 1280, 477 / 720, 621 / 1280, 514 / 720)
    if np.mean((lamp[:, :, 0] > 153) & (lamp[:, :, 0] > lamp[:, :, 2] + 20)) < .035:
        raise ValueError('Lantern reflection lost its warm highlight')
    water = images['waterMask']
    if not .18 < np.mean(water > 128) < .35 or np.abs(water - images['water-sorted']).mean() > 1.5:
        raise ValueError('OIT and sorted water masks lost projected coverage')
    reactive = images['reactiveMask']
    if np.mean((water[:, :, 0] > 128) & (reactive[:, :, 1] > 60)) < .18:
        raise ValueError('Translucent surface did not invalidate history')
    for key in ('still', 'motionVectors'):
        if np.max(np.abs(images[key] - [188, 188, 0])) > 3:
            raise ValueError(f'Zero-motion frame contains spurious displacement: {key}')
    for key in ('articulated', 'scaled'):
        v = images[key]
        lid = region(v, .45, .56, .54, .68)
        head = region(v, .52, .75, .64, .99)
        body = region(v, .45, .69, .51, .91)
        if lid[:, :, 1].mean() > 150 or head[:, :, 0].mean() > 158 or v[:, :, 2].max() > 3:
            raise ValueError(f'Articulated block or entity lost its previous pose: {key}')
        if np.max(np.abs(body - [188, 188, 0])) > 3:
            raise ValueError('Head motion leaked into the stationary body')
    if np.abs(images['articulated'] - images['scaled']).mean() > .6:
        raise ValueError('Velocity units changed with render scale')
    if np.abs(images['restored'] - images['scene']).mean() > 2:
        raise ValueError('Debug mode changed the restored scene')


def check_actors(images):
    def crop(key, x0, y0, x1, y1):
        # The display and camera are authored at 1280 by 720.
        return region(images[key], x0 / 1280, y0 / 720, x1 / 1280, y1 / 720)

    def rgb(key, *rect):
        return crop(key, *rect).mean(axis=(0, 1))

    for x in (355, 500, 640, 780, 920):
        rect = (x - 40, 209, x + 40, 390)
        if np.abs(crop('bare', *rect) - crop('trim', *rect)).mean() < 2:
            raise ValueError(f'Armor trim disappeared at {x}')
    silver, gold, dark, diamond, copper = [rgb('bare', x - 20, 318, x + 20, 341) for x in (355, 500, 640, 780, 920)]
    if not (silver[2] > silver[0] and gold[0] > gold[2] + 26 and dark.mean() < silver.mean() - 15
            and diamond[1] > diamond[0] + 70 and copper[0] > copper[1] + 9):
        raise ValueError('Equipment lost the optical response of its material')
    rect = (545, 50, 735, 610)
    for key in ('glint', 'no-history'):
        gain = crop(key, *rect) - crop('trim-near', *rect)
        if not (1 < gain.mean() < 18 and 10 < np.percentile(gain, 99) < 80):
            raise ValueError(f'Enchanted highlights missing or overexposed in {key}')
    purple = rgb('eyes', 595, 108, 687, 123)
    red = rgb('eyes', 160, 475, 280, 536)
    arc = rgb('eyes', 980, 300, 1100, 610)
    if not (min(purple[0], purple[2]) > purple[1] + 30 and red[0] > red[1] + 50 and arc[2] > arc[0] + 35):
        raise ValueError('Emissive eyes or charged creeper energy layer missing')
    sword = (1110, 530, 1140, 630)
    for rect in ((460, 240, 820, 450), sword):
        dark, warm, cold = [rgb(key, *rect) for key in ('unlit', 'warm', 'cold')]
        if not (warm[0] > warm[2] + 35 and cold[2] > cold[0] + 35 and min(cold[2], warm[0]) > dark.max() + 75):
            raise ValueError(f'Off-hand light did not reach the wall and sword at {rect}')
    dry, wet, water = [rgb(key, *sword) for key in ('hand', 'wet', 'submerged')]
    if not (np.abs(dry - wet).mean() > 2 and water[2] > water[1] + 14 and water[0] + 15 < dry[0]):
        raise ValueError('Hand material did not respond to rain or immersion')
    rect = (1025, 265, 1235, 625)
    if np.abs(crop('half', *rect) - crop('submerged', *rect)).mean() > 5:
        raise ValueError('Internal render scale changed the view model')


def check_display_status(scenes, log):
    result = {scene['name']: scene['display'] for scene in scenes if 'display' in scene}
    base = result['automatic']
    formats = {1: 'BT709_G10_16BIT', 2: 'BT2020_G2084_10BIT'}
    available = [mode for mode, name in formats.items()
                 if base['hdrSupported'] and f'Unsupported presentation format {name}' not in log]
    auto = available[0] if available else 0
    pq = available[-1] if available else 0
    fields = ('effectivePeakNits', 'effectivePaperWhiteNits', 'effectiveUiNits')
    defaults = tuple(base[k] for k in fields)
    if not all(np.isfinite(v) and v > 0 for v in defaults) or defaults[0] < defaults[1]:
        raise ValueError(f'Invalid automatic display luminance: {defaults}')
    for keys, mode, expected in [
            (('automatic', 'reset', 'restored'), auto, defaults),
            (('off-controls', 'sdr'), 0, (1250, 290, 320)),
            (('scrgb-controls', 'scrgb'), auto, (900, 220, 220)),
            (('pq-controls', 'pq', 'aces', 'neutral'), pq, (2550, 370, 150))]:
        for key in keys:
            status = result[key]
            if status['outputMode'] != mode or status['hdrSupported'] != base['hdrSupported']:
                raise ValueError(f'{key} selected the wrong output mode: {status}')
            if tuple(status[k] for k in fields) != expected:
                raise ValueError(f'{key} changed peak, paper white or UI calibration: {status}')
    return auto, pq


def check_display(images):
    def difference(a, b):
        return np.abs(images[a] - images[b]).mean()

    if images['automatic'].std() < 20 or np.percentile(images['automatic'], 99.5) < 120:
        raise ValueError('Missing highlights or contrast in the exposure reference')
    for key in ('automatic', 'scrgb', 'pq', 'restored'):
        if difference('sdr', key) > 2:
            raise ValueError(f'{key} display headroom leaked into the SDR mirror')
    for key in ('off-controls', 'scrgb-controls', 'pq-controls', 'reset'):
        if difference('sdr', key) < 10:
            raise ValueError(f'{key} did not open the display controls')
    if min(difference('aces', 'pq'), difference('neutral', 'pq'), difference('aces', 'neutral')) < 3:
        raise ValueError('The selected tone mapping curve did not reach the mirror')


def check_settings(images):
    def difference(a, b):
        return np.abs(images[a] - images[b]).mean()
    for key in ('clean', 'cancel', 'restored', 'revert', 'defaults', 'full'):
        if difference(key, 'original') > 2.5:
            raise ValueError(f'{key} left UI or settings in the scene')
    if difference('original', 'controls') < 25:
        raise ValueError('Could not open the settings screen')
    if min(difference('controls', key) for key in ('advanced', 'diagnostics', 'preview', 'lean')) < 4:
        raise ValueError('Settings tabs or preview controls were unresponsive')
    def preset(key):
        return region(images[key], .60, .16, .85, .232)
    for a, b in (('controls', 'cinematic'), ('cinematic', 'high'), ('high', 'controls')):
        if np.abs(preset(a) - preset(b)).mean() < 1:
            raise ValueError(f'Could not change the quality preset from {a} to {b}')
    if min(difference('commit', 'original'), difference('reload', 'original')) < 12:
        raise ValueError('Saving the preview did not persist over a resource reload')
    if difference('preview', 'saved') > 3 or difference('reload', 'commit') > 9:
        raise ValueError('Reloaded controls or scene differ from the preview')


SCENES = {
    'paths': (check_paths, ('open-ssr', 'open-ssgi', 'red-ssr', 'red-ssgi', 'cyan-ssr', 'cyan-ssgi', 'off-ssr',
                            'off-ssgi', 'stack-ssr', 'stack-ssgi', 'wet-ssr', 'wet-ssgi', 'restore-ssr', 'restore-ssgi')),
    'transport': (check_transport, ('near', 'near-gloss', 'near-probe', 'middle', 'middle-gloss', 'middle-probe',
                                    'far', 'far-gloss', 'far-probe')),
    'frost': (check_frost, ('clear', 'first', 'dust', 'settled', 'deep', 'return')),
    'contact': (check_contact, ('dry', 'dry-shadow', 'dry-lit', 'dry-open', 'wet-open', 'wet-lit', 'wet-shadow', 'wet',
                                'wet-repeat', 'wet-bright', 'wet-restored')),
    'grille': (check_grille, ('empty', 'wall', 'grille', 'forward', 'foliage', 'removed', 'ice', 'ice-empty', 'pool',
                              'pool-empty', 'pool-wall', 'pool-leaves', 'pit', 'pit-empty')),
    'inset': (check_inset, ('behind', 'clear', 'gel', 'resin')),
    'reach': (check_reach, ('behind', 'high', 'above', 'returned', 'clear', 'amber', 'restored', 'white', 'ice',
                            'gel', 'resin', 'tinted', 'tinted-plain')),
    'moon': (check_moon, ('phase-0', 'phase-1', 'phase-2', 'phase-3', 'phase-4', 'phase-5', 'phase-6', 'phase-7',
                          'return', 'sorted', 'storm', 'west', 'sunset', 'after', 'arch', 'twilight', 'night',
                          'midnight')),
    'air': (check_air, ('clear', 'damp', 'storm', 'restore', 'dusk', 'return', 'dust', 'jungle', 'clean')),
    'limb': (check_limb, ('direct', 'edge', 'red', 'under', 'floor', 'belt', 'shade', 'violet', 'climb', 'above',
                          'return', 'afternoon', 'clear')),
    'stars': (check_stars, ('early', 'pole', 'late', 'turn', 'parallel', 'return', 'forward', 'temporal', 'upscaled',
                            'sun')),
    'burner': (check_burner, ('cold', 'north', 'east', 'south', 'west', 'blast', 'smoker', 'again', 'atlas', 'sorted',
                              'later', 'off')),
    'grip': (check_grip, ('raised', 'inward', 'lowered', 'other', 'restored', 'contact', 'contact-swing', 'lamp',
                          'strike', 'left', 'center', 'down', 'idle', 'dark')),
    'motes': (check_motes, ('dark', 'black', 'cave', 'spores', 'later', 'return', 'left', 'right', 'silent', 'pool',
                            'open', 'marine', 'drained', 'stratosphere', 'bank', 'pollen', 'open-air', 'below',
                            'bank-return')),
    'slit': (check_slit, ('shaft', 'swell', 'wake', 'return', 'forward', 'bare', 'bare-swell', 'bare-wake', 'dry',
                          'dry-shift')),
    'sunpath': (check_sunpath, ('clear', 'cap', 'half', 'buried', 'direct', 'shade', 'shaded-cap', 'sunlit', 'restore')),
    'guardian': (check_guardian, ('idle', 'charging', 'attack', 'slope', 'diagonal', 'unoccluded')),
    'quartz': (check_quartz, ('sunlit', 'dawn', 'facets', 'body', 'tilted', 'tilted-facets', 'restore', 'roughness',
                              'far', 'buds', 'dry', 'wet', 'soaked')),
    'bubbles': (check_bubbles, ('still', 'both', 'half', 'one', 'sorted', 'reversed', 'reverse-one', 'occluded',
                                'occluded-one', 'cleared', 'reactive', 'shield', 'vacant', 'native', 'upscaled',
                                'barrier', 'barrier-one')),
    'cascade': (check_cascade, ('low', 'one', 'two', 'half', 'sorted', 'high', 'high-one', 'split', 'short')),
    'tide': (check_tide, ('plains', 'line', 'pair', 'step', 'tile', 'across', 'sorted', 'all', 'restore')),
    'sediment': (check_sediment, ('clear', 'one', 'shift', 'two', 'three', 'four', 'split', 'thin', 'many', 'permuted',
                                  'restored')),
    'coat': (check_coat, ('bare', 'bare-raw', 'wax', 'wax-raw', 'wax-sky', 'polish', 'glaze', 'glaze-raw', 'glaze-sky',
                          'restored')),
    'leaf': (check_leaf, ('dark', 'back', 'traced', 'atlas', 'traced-atlas', 'offset', 'reverse', 'front',
                          'traced-front', 'mask', 'pine', 'traced-pine', 'soft-depth', 'solid')),
    'estuary': (check_estuary, ('clear', 'clear-fog', 'far', 'near', 'double', 'double-fog', 'right', 'forward',
                                'volumetric', 'left', 'restored')),
    'roof': (check_roof, ('calm', 'roof-calm', 'sheltered', 'sheltered-rain', 'open', 'open-rain', 'east', 'west',
                          'closed', 'forward', 'again')),
    'layers': (check_layers, ('sheet', 'sorted', 'three', 'seven', 'twelve', 'short', 'gap', 'dry-gap', 'swamp', 'warm')),
    'courtyard': (check_courtyard, ('dusk', 'dusk-scaled', 'sorted', 'sunlit', 'showers', 'lanterns', 'bridge',
                                    'tunnel', 'submerged', 'pool-no-reflection', 'pool-no-temporal', 'pool-half',
                                    'pool-sorted', 'pool-up', 'pool-deep')),
    'probe': (check_probe, ('ice', 'slate', 'ice-cloud', 'slate-cloud', 'evening', 'ice-return', 'disabled')),
    'strafe': (check_strafe, ('reference', 'half', 'half-fast', 'half-return', 'half-slow', 'odd', 'odd-fast',
                              'odd-return', 'odd-slow', 'native', 'native-fast', 'native-return', 'native-slow',
                              'stationary', 'motion', 'reverse')),
    'flame': (check_flame, ('dark', 'one', 'two', 'four', 'unlit', 'torch', 'soul', 'lantern', 'warm-cycle',
                            'soul-lamp', 'warm-again', 'lamp', 'steady', 'one-cluster', 'two-cluster', 'three',
                            'three-cluster', 'four-cluster', 'cake', 'cake-cluster', 'wall', 'wall-soul', 'wall-red',
                            'wall-again', 'standing-unmapped', 'standing-mapped', 'standing-shade',
                            'standing-return', 'hanging-unmapped', 'hanging-mapped', 'campfire-unmapped',
                            'campfire-mapped', 'copper', 'copper-lamp', 'verdigris', 'waxed', 'wall-copper')),
    'dome': (check_dome, ('dry75', 'dry40', 'dry25', 'dry15', 'dry10', 'dry5', 'dry2', 'dry1', 'dry0', 'wet1', 'wet2',
                          'wet5', 'wet10', 'wet15', 'wet25', 'wet40', 'wet75', 'forward', 'fog', 'quarter')),
    'bed': (check_bed, ('white', 'black', 'green', 'red', 'halves', 'swapped', 'sorted', 'disabled-red',
                        'disabled-green', 'no-optics', 'restored', 'luminous', 'darkened', 'rings', 'bark-x',
                        'bark-z', 'reed', 'chess', 'rings-again')),
    'fog': (check_fog, ('closed', 'window', 'corridor', 'disabled', 'restored', 'sealed', 'reopened')),
    'shapes': (check_shapes, ('open', 'bottom', 'top', 'closed', 'steps', 'flip', 'clear', 'red', 'red-off', 'blue',
                              'both', 'reverse', 'dark', 'reopened', 'torch-atlas', 'blue-atlas', 'blue-torch',
                              'red-pane', 'ice', 'gel', 'resin', 'dark-atlas', 'dark-plain', 'dark-torch',
                              'opaque-atlas', 'mixed-atlas')),
    'wind': (check_wind, ('still', 'breeze', 'storm', 'storm-aa', 'gust', 'freeze', 'shelter', 'leaves', 'stone')),
    'precipitation': (check_precipitation, ('clear', 'rain', 'rain-sorted', 'rain-colour', 'snow', 'snow-sorted',
                                            'snow-colour', 'mixed', 'mixed-sorted', 'mixed-colour',
                                            'mixed-colour-sorted', 'covered', 'reopened', 'unlit', 'light',
                                            'light-dry', 'swap', 'swap-dry')),
    'refraction': (check_refraction, ('dry', 'air', 'submerged', 'clear', 'wall', 'restored', 'tinted', 'plain')),
    'lava': (check_lava, ('empty', 'sealed', 'dark-ceiling', 'dark-wall', 'open-top', 'ceiling', 'side-shadow', 'melt',
                          'cooling', 'split', 'closed', 'open-side', 'wall', 'sheet', 'cap', 'resealed', 'dark-again')),
    'clouds': (check_clouds, ('ground', 'ground-open', 'ground-shift', 'middle', 'middle-open', 'overhead',
                              'overhead-open', 'overhead-shift', 'boundary', 'boundary-open')),
    'filters': (check_filters, ('open', 'upper', 'below-upper', 'between', 'below-stack', 'off', 'lower',
                                'below-lower', 'swap-upper', 'swap-below', 'cyan-only')),
    'columns': (check_columns, ('full-depth', 'depth-forward', 'sun-floor', 'sun-shift', 'gap', 'drained', 'relit',
                                'sky-wet', 'roof', 'emissive', 'sheltered', 'sheltered-shift', 'mixed-depth')),
    'display': (check_display, ('automatic', 'off-controls', 'sdr', 'scrgb-controls', 'scrgb', 'pq-controls',
                                'pq', 'aces', 'neutral', 'reset', 'restored')),
    'optics': (check_optics, ('unlit', 'warm', 'cool', 'occluded', 'dark-wall', 'open-warm', 'open-cool',
                              'sorted-cool', 'floor-off', 'floor-reflect', 'floor-refract', 'floor-both', 'floor-sorted')),
    'ripples': (check_ripples, ('still', 'moving', 'coasting', 'settled')),
    'weather': (check_weather, ('dry-oak', 'soaked-oak', 'under-glass', 'porous-roof', 'reopened', 'air-dry',
                                'sun-dry', 'runoff', 'dry-stone', 'frost', 'snow-glass')),
    'occlusion': (check_occlusion, tuple(s + suffix for s in ('slit', 'close', 'albedo', 'hiZ', 'foliage', 'sorted', 'opened')
                                        for suffix in ('-reference', '')) + ('close-repeat', 'sorted-repeat')),
    'status': (check_status, ('cavern', 'vision', 'gallery', 'darkness', 'blindness', 'clear-sight', 'powder',
                              'immersed', 'exterior', 'no-field', 'field', 'field-forward')),
    'celestial': (check_celestial, ('moonlight', 'new-moon', 'thunderhead', 'strike', 'lit-cloud', 'dark-cloud', 'after-strike',
                                    'nebula', 'end-flash', 'end-off-axis', 'end-south', 'obsidian', 'obsidian-flash')),
    'actors': (check_actors, ('bare', 'trim', 'trim-near', 'glint', 'no-history', 'eyes', 'unlit',
                              'warm', 'cold', 'hand', 'wet', 'submerged', 'half')),
    'diagnostics': (check_diagnostics, ('scene', 'albedo', 'normal', 'roughnessF0', 'motionVectors', 'reactiveMask',
                                       'clusteredLights', 'gtao', 'bentNormal', 'ssgi', 'ssr', 'waterMask',
                                       'hiZ', 'froxels', 'shadows', 'water-sorted', 'articulated', 'still', 'scaled', 'restored')),
    'settings': (check_settings, ('original', 'controls', 'advanced', 'diagnostics', 'cinematic', 'high',
                                 'cancel', 'restored', 'clean', 'preview', 'revert', 'commit', 'reload',
                                 'saved', 'defaults', 'lean', 'full')),
    'exposure': (check_exposure, ('manual', 'reduce', 'aces', 'neutral', 'sun-adapted', 'cave', 'cave-plain',
                                 'cave-glow', 'cave-adapted', 'cave-bias', 'returned')),
    'temporal': (check_temporal, ('native', 'bilinear', 'half', 'soft', 'odd', 'half-again', 'motion', 'scale-returned', 'wire')),
    'water': (check_water, ('lagoon', 'sorted', 'storm', 'waterline', 'waterline-off', 'window', 'reef', 'exit',
                            'lens-off', 'mangrove', 'turbid', 'jets', 'lava', 'heat-off')),
    'reflections': (check_reflections, ('sky-only', 'ice', 'metal', 'rough', 'water', 'forward-water')),
    'indirect': (check_indirect, ('baseline', 'gtao', 'bounce', 'contact', 'restored')),
    'atmosphere': (check_atmosphere, ('zenith', 'sunset', 'twilight', 'night', 'no-clouds', 'storm')),
    'carried': (check_carried, ('unlit', 'lit', 'warm-right', 'raised', 'warm-left', 'cold-left', 'both', 'released',
                                'dropped-false', 'dropped-true', 'lava-bucket')),
    'lights': (check_lights, ('prepare', 'warm-cold', 'far-row', 'dark', 'wall', 'occluded', 'exposed', 'point-blocked', 'point-lit',
                             'item-empty', 'item-wall', 'item-open', 'item-sealed', 'beacon-red', 'beacon-blue', 'beacon-blocked')),
    'particles': (check_particles, ('embers', 'embers-forward', 'burst', 'unlit', 'smoke-empty', 'smoke-soft',
                                    'smoke-hard', 'smoke-clear', 'smoke-reactive', 'smoke-reactive-empty')),
    'transmission': (check_transmission, ('canopy', 'cutout', 'sunlit', 'filters', 'forward-filters',
                                          'flat-filters', 'ice-slab', 'ice-shift', 'ice-forward')),
    'intrinsic': (check_intrinsic, ('ore-base', 'ore-optics', 'nether-ores', 'oxidation',
                                    'anchored', 'storm-bend', 'sheltered', 'sheltered-gust')),
    'materials': (check_materials, ('emission-sentinel', 'conductors', 'relief', 'mixed-normal', 'mixed-optics',
                                    'rectangular-normal', 'rectangular-optics', 'lab-metal', 'recessed-albedo',
                                    'flush-albedo', 'ribs-left', 'ribs-right', 'ribs-flat', 'cloth-base-0',
                                    'cloth-day-0', 'cloth-angle-0', 'cloth-base-1', 'cloth-day-1', 'cloth-angle-1',
                                    'cloth-base-2', 'cloth-day-2', 'cloth-angle-2')),
    'shadows': (check_shadows, ('behind-camera', 'returned', 'open-sky', 'upper-filter', 'buried-filter',
                                 'stacked-filters', 'overhead', 'overhead-returned', 'cloud-filter', 'cloud-open',
                                 'point-room', 'point-actor', 'point-no-atlas')),
}


def read(path):
    with Image.open(path) as image:
        return np.asarray(image.convert('RGB'), dtype=np.float32)


def check_captures(suite, captures):
    check, names = SCENES[suite]
    reference = None
    for directory in captures:
        log = (directory / 'game.log').read_text(encoding='utf-8', errors='replace')
        if suite in LAB_PBR_SUITES and ('file/luciora-validation' not in log or 'Removed resource pack file/luciora-validation' in log):
            raise ValueError(f'{directory}: LabPBR resource pack was not loaded')
        if suite == 'display':
            result = json.loads((directory / 'visual-result.json').read_text(encoding='utf-8'))
            modes = check_display_status(result['scenes'], log)
            print(f'{directory}: output modes for scRGB / HDR10 requests {modes}, 0=SDR 1=scRGB 2=HDR10')
        images = {key: read(directory / (key + '.png')) for key in names}
        check(images)
        if reference is None:
            reference = images
        else:
            for key, image in images.items():
                delta = np.abs(reference[key] - image)
                if delta.mean() > 2 or np.percentile(delta, 99) > 12:
                    raise ValueError(f'{directory}/{key}: backend mismatch, mean channel error {delta.mean():.3f}')
        print(f'{directory}: {len(images)} {suite} checks passed')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('suite', choices=SCENES)
    parser.add_argument('captures', type=Path, nargs='+', help='One capture directory per backend')
    args = parser.parse_args()
    check_captures(args.suite, args.captures)


if __name__ == '__main__':
    main()
