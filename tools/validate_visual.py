"""Run isolated vanilla/native scene captures sequentially and retain local image differences."""
import argparse
from contextlib import ExitStack
import json
import os
import re
from pathlib import Path
import shutil
import subprocess
import sys
import time

from host_platform import supported_backends
from benchmark import (
    LAUNCH_SPEC_PATH,
    ROOT,
    build_jvm_launch_command,
    gradle_command,
    locked_world,
    process_options,
    read_json,
    terminate_process_tree,
    write_json,
    write_luciora_config,
)


CHANNEL_TOLERANCE = 2
MAX_TEXEL_RGB_DELTA = 32


def check_capture_log(text):
    if 'Serialization errors:' in text or 'Failed to decode value' in text:
        raise RuntimeError('Scene input failed Minecraft decoding; inspect game.log before accepting its images')
    if 'Cannot prepare pipeline ' in text or 'Cannot register pipeline ' in text or 'Using packaged terrain shader after override failed' in text:
        raise RuntimeError('Shader pipeline failed; inspect game.log')
    if '[critical]' in text or 'VUID-' in text or re.search(r'\[error\][^\n]*(?:d3d12 validation|vk Validation|RHI validation)|\[error\][^\n]*\r?\n(?:d3d12 validation|vk Validation|RHI validation)', text):
        raise RuntimeError('GPU validation or native abort in capture; inspect game.log')


def build_gradle_args(modes, configuration):
    args = ['harnessClasses']
    if any(mode != 'reference' for mode in modes):
        args.extend(['classes', 'clientClasses', 'generateShaderPack', f'nativeStage{configuration}'])
    args.append('writeLaunchSpec')
    return args


def build_validation_command(spec, game, scenes_path, mode, configuration, *, tracy_images=False,
                             in_place_world=False, classpath_argfile=None):
    is_luciora = mode != 'reference'
    extra_system_properties = {'luciora.validation.config': str(scenes_path)}
    if in_place_world:
        extra_system_properties['MC_DEBUG_ENABLED'] = 'true'
        extra_system_properties['MC_DEBUG_DONT_SAVE_WORLD'] = 'true'
    extra_program_args = ['--gameDir', str(game), '--username', 'LucioraTest', '--quickPlaySingleplayer', 'validation']
    backend = 'LUCIORA_' + mode.upper() if is_luciora else 'VULKAN'
    extra_program_args.extend(['--graphicsBackend', backend])
    if tracy_images:
        extra_program_args.append('--tracy')
    return build_jvm_launch_command(
        spec,
        include_luciora=is_luciora,
        native_config=configuration if is_luciora else None,
        extra_system_properties=extra_system_properties,
        extra_program_args=extra_program_args,
        classpath_argfile=classpath_argfile,
    )


def build_artifacts(output, modes, configuration, *, offline=False):
    print(f'Building visual validation artifacts ({", ".join(modes)}, {configuration})...', flush=True)
    build = None
    try:
        with (output / 'build.log').open('wb') as log:
            build = subprocess.Popen(gradle_command(*build_gradle_args(modes, configuration), offline=offline),
                                     cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, **process_options())
            if build.wait(timeout=1800) != 0:
                raise RuntimeError(f'Build failed; see {output / "build.log"}')
    finally:
        terminate_process_tree(build)
    return read_json(LAUNCH_SPEC_PATH)


def link_region_storage(world, save, cleanup):
    cleanup.enter_context(locked_world(world))
    for directory, folders, files in os.walk(world):
        source = Path(directory)
        target = save / source.relative_to(world)
        target.mkdir(parents=True, exist_ok=True)
        for folder in tuple(folders):
            if folder in {'region', 'poi', 'entities'}:
                # 26.4 rejects linked directories inside saves. Share only existing files
                # while the world is locked and the validation client has saving disabled.
                storage = source / folder
                for original in storage.rglob('*'):
                    if original.is_file():
                        link = target / original.relative_to(source)
                        link.parent.mkdir(parents=True, exist_ok=True)
                        link.hardlink_to(original)
                        cleanup.callback(link.unlink, missing_ok=True)
                folders.remove(folder)
        for name in files:
            if name not in {'session.lock', 'level.dat_old'}:
                shutil.copy2(source / name, target / name)


def capture(world, options, scenes, output, mode, configuration, validation, tracy_images=False, in_place_world=False, spec=None, mod_jars=(), render_pipeline=None, render_scale=None):
    with ExitStack() as cleanup:
        return capture_session(world, options, scenes, output, mode, configuration, validation, tracy_images, in_place_world, cleanup, spec, mod_jars, render_pipeline, render_scale)


def capture_session(world, options, scenes, output, mode, configuration, validation, tracy_images, in_place_world, cleanup, spec=None, mod_jars=(), render_pipeline=None, render_scale=None):
    if spec is None:
        spec = read_json(LAUNCH_SPEC_PATH)
    session = output / mode
    session.mkdir(parents=True, exist_ok=False)
    game = session / 'game'
    save = game / 'saves/validation'
    if in_place_world:
        link_region_storage(world, save, cleanup)
    else:
        with locked_world(world):
            shutil.copytree(world, save, ignore=shutil.ignore_patterns('session.lock'))
    shutil.copyfile(options, game / 'options.txt')
    packs = options.parent / 'resourcepacks'
    if packs.is_dir():
        shutil.copytree(packs, game / 'resourcepacks')
    if mod_jars:
        mods = game / 'mods'
        mods.mkdir()
        for jar in mod_jars:
            shutil.copyfile(jar, mods / jar.name)
    if mode != 'reference':
        settings = {'luciora:urp': {'renderScale': render_scale}} if render_scale is not None else None
        write_luciora_config(game, rhi_validation=validation, terrain_submission='auto', render_pipeline=render_pipeline, world_renderers=settings)
    scenes_copy = session / 'scenes.json'
    shutil.copyfile(scenes, scenes_copy)
    command = build_validation_command(
        spec,
        game,
        scenes_copy,
        mode,
        configuration,
        tracy_images=tracy_images,
        in_place_world=in_place_world,
        classpath_argfile=session / 'classpath.args',
    )
    write_json(session / 'command.json', command)
    print(f'Capturing {mode}: {session}', flush=True)
    count = len(json.loads(scenes.read_text(encoding='utf-8-sig'))['scenes'])
    process = None
    try:
        with (session / 'game.log').open('wb') as log:
            process = subprocess.Popen(command, cwd=game, stdout=log, stderr=subprocess.STDOUT, **process_options())
            deadline = time.monotonic() + 300 * (count + 2)
            while process.poll() is None:
                if time.monotonic() > deadline:
                    raise TimeoutError(f'{mode} capture exceeded scene timeouts')
                # Native abort may leave a Windows crash dialog with a live Java process.
                text = (session / 'game.log').read_text(encoding='utf-8', errors='replace')
                if '[critical]' in text:
                    raise RuntimeError(f'{mode} native abort; inspect game.log')
                time.sleep(1)
        if process.returncode:
            raise RuntimeError(f'{mode} exited with code {process.returncode}; inspect {session / "game.log"}')
        result = json.loads((session / 'visual-result.json').read_text(encoding='utf-8'))
        if result['status'] != 'completed' or result['index'] != count:
            detail = {key: result.get(key) for key in ('status', 'phase', 'index', 'error')}
            raise RuntimeError(f'{mode} failed: {detail}')
        check_capture_log((session / 'game.log').read_text(encoding='utf-8', errors='replace'))
    finally:
        terminate_process_tree(process)
    print(f'Completed {mode}: {count} captures', flush=True)


def inside_envelope(samples, neighbors, y, x):
    import numpy as np
    low = neighbors[y, x].copy()
    high = low.copy()
    for dy in (-1, 0, 1):
        rows = np.clip(y + dy, 0, neighbors.shape[0] - 1)
        for dx in (-1, 0, 1):
            values = neighbors[rows, np.clip(x + dx, 0, neighbors.shape[1] - 1)]
            np.minimum(low, values, out=low)
            np.maximum(high, values, out=high)
    return ((samples >= low - CHANNEL_TOLERANCE) & (samples <= high + CHANNEL_TOLERANCE)).all(axis=1)


def matches_isolated_texel(left, right, error, y, x):
    """Require both center colors to recur at stable nearby pixels in both images."""
    import numpy as np
    if error[y, x] > MAX_TEXEL_RGB_DELTA or abs(left[y, x, 3] - right[y, x, 3]) > CHANNEL_TOLERANCE:
        return False
    adjacent = error[max(0, y - 1):y + 2, max(0, x - 1):x + 2]
    if np.count_nonzero(adjacent > CHANNEL_TOLERANCE) != 1:
        return False

    window = np.s_[max(0, y - 3):y + 4, max(0, x - 3):x + 4]
    stable = error[window] <= CHANNEL_TOLERANCE
    for color in (left[y, x], right[y, x]):
        left_match = (np.abs(left[window] - color) <= CHANNEL_TOLERANCE).all(axis=2)
        right_match = (np.abs(right[window] - color) <= CHANNEL_TOLERANCE).all(axis=2)
        if not np.any(stable & left_match & right_match):
            return False
    return True


def classify_tiles(left, right, error):
    import numpy as np
    tiles = []
    candidate = None
    for y in range(0, error.shape[0], 64):
        for x in range(0, error.shape[1], 64):
            tile = error[y:y+64, x:x+64]
            rows, columns = np.nonzero(tile > CHANNEL_TOLERANCE)
            count = rows.size
            if count == 0:
                continue
            rows += y
            columns += x
            jitter = (inside_envelope(right[rows, columns], left, rows, columns)
                      & inside_envelope(left[rows, columns], right, rows, columns))
            edges = int(jitter.sum())
            entry = {'x': x, 'y': y, 'max': int(tile.max()), 'pixelsAbove2': count,
                     'edgeJitterPixels': edges, 'texelBoundaryPixels': 0, 'outlierPixels': count - edges}
            tiles.append(entry)
            if entry['outlierPixels'] == 1:
                index = np.flatnonzero(~jitter)[0]
                candidate = entry, rows[index], columns[index]
    if candidate is not None and sum(t['outlierPixels'] for t in tiles) == 1:
        entry, row, column = candidate
        if matches_isolated_texel(left, right, error, row, column):
            entry['edgeJitterPixels'] += 1
            entry['texelBoundaryPixels'] = 1
            entry['outlierPixels'] = 0
    return tiles


def compare(output, modes, max_edge_jitter=16):
    import numpy as np
    from PIL import Image
    reference = output / 'reference'
    reports = {}
    if not reference.is_dir():
        return reports
    for mode in modes:
        if mode == 'reference':
            continue
        directory = output / mode / 'differences'
        directory.mkdir(exist_ok=True)
        images = []
        paths = set(reference.glob('*.png'))
        result = read_capture_result(reference)
        for scene in result['scenes']:
            paths.add(reference / (scene['name'] + '.png'))
            paths.update(reference / name for name in scene.get('exports', []))
        if not paths:
            raise RuntimeError(f'No reference images: {reference}')
        for path in sorted(paths):
            relative = path.relative_to(reference)
            target = output / mode / relative
            if not target.is_file():
                raise RuntimeError(f'Missing image: {target}')
            left = np.array(Image.open(path).convert('RGBA'), dtype=np.int16)
            right = np.array(Image.open(target).convert('RGBA'), dtype=np.int16)
            if left.shape != right.shape:
                raise RuntimeError(f'Image extent differs: {target}')
            delta = np.abs(left - right).astype(np.uint8)
            error = delta.max(axis=2)
            difference = directory / relative
            difference.parent.mkdir(parents=True, exist_ok=True)
            visible = np.maximum(delta[:, :, :3], delta[:, :, 3:4])
            Image.fromarray(np.minimum(visible.astype(np.uint16) * 8, 255).astype(np.uint8)).save(difference)
            tiles = classify_tiles(left, right, error)
            edges = sum(tile['edgeJitterPixels'] for tile in tiles)
            outliers = sum(tile['outlierPixels'] for tile in tiles)
            images.append({'name': relative.with_suffix('').as_posix(), 'passed': outliers == 0 and edges <= max_edge_jitter,
                           'maximumChannelError': int(error.max()), 'maximumRgbaErrors': delta.max(axis=(0, 1)).tolist(),
                           'pixelsAbove2': edges + outliers, 'edgeJitterPixels': edges,
                           'texelBoundaryPixels': sum(tile['texelBoundaryPixels'] for tile in tiles),
                           'outlierPixels': outliers, 'tiles': tiles})
        failed = [image['name'] for image in images if not image['passed']]
        report = {'status': 'failed' if failed else 'passed', 'maxEdgeJitter': max_edge_jitter,
                  'totalImages': len(images), 'passedImages': len(images) - len(failed), 'failedImages': failed, 'images': images}
        write_json(directory / 'report.json', report)
        reports[mode] = report
    return reports


def read_capture_result(directory):
    return json.loads((directory / 'visual-result.json').read_text(encoding='utf-8'))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--world', type=Path)
    parser.add_argument('--options', type=Path)
    parser.add_argument('--scenes', type=Path, default=ROOT / 'tools/validation/vanilla-scenes.json')
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--modes', nargs='+', choices=['reference', *supported_backends()], default=['reference', *supported_backends()])
    parser.add_argument('--configuration', choices=['Debug', 'Release'], default='Debug')
    parser.add_argument('--mod', type=Path, action='append', default=[], help='Install this Fabric mod JAR in each isolated game directory')
    parser.add_argument('--render-pipeline', choices=['luciora:vanilla', 'luciora:urp'])
    parser.add_argument('--render-scale', type=float, help='Internal URP render scale, from 0.25 to 1.0')
    parser.add_argument('--offline', action='store_true', help='Use only the local Gradle dependency cache')
    parser.add_argument('--no-validation', action='store_true')
    parser.add_argument('--tracy-images', action='store_true', help='Exercise explicit Minecraft Tracy image capture')
    parser.add_argument('--compare-only', action='store_true')
    parser.add_argument('--in-place-world', action='store_true', help='Link original region data read-only and isolate session metadata')
    parser.add_argument('--max-edge-jitter', type=int, default=16, help='Maximum edge-jitter pixels per image (default: 16)')
    parser.add_argument('--enforce-gate', action='store_true', help='Exit with status 1 if any image fails comparison')
    args = parser.parse_args()
    if args.render_scale is not None and (args.render_pipeline != 'luciora:urp' or not 0.25 <= args.render_scale <= 1.0):
        parser.error('--render-scale requires --render-pipeline luciora:urp and a value between 0.25 and 1.0')
    if len({jar.name for jar in args.mod}) != len(args.mod) or any(not jar.is_file() or jar.suffix != '.jar' for jar in args.mod):
        parser.error('--mod requires existing JARs with distinct names')
    if args.max_edge_jitter < 0:
        parser.error('--max-edge-jitter must be nonnegative')
    output = args.output.resolve()
    if not args.compare_only:
        if args.world is None or args.options is None:
            parser.error('--world and --options are required for capture')
        if output.is_relative_to(args.world.resolve()):
            parser.error('--output must be outside the source world')
        output.mkdir(parents=True, exist_ok=True)
        spec = build_artifacts(output, args.modes, args.configuration, offline=args.offline)
        for mode in args.modes:
            capture(args.world.resolve(), args.options.resolve(), args.scenes.resolve(), output, mode,
                    args.configuration, not args.no_validation, args.tracy_images, args.in_place_world, spec, args.mod, args.render_pipeline, args.render_scale)
    reports = compare(output, args.modes, args.max_edge_jitter)
    if args.enforce_gate:
        if not reports:
            parser.error('--enforce-gate needs reference images and at least one comparison mode')
        for mode, report in reports.items():
            for image in report['images']:
                if not image['passed']:
                    print(f"{mode} {image['name']}: outlierPixels={image['outlierPixels']} "
                          f"edgeJitterPixels={image['edgeJitterPixels']} maximumChannelError={image['maximumChannelError']} "
                          f"texelBoundaryPixels={image['texelBoundaryPixels']}", file=sys.stderr)
        return int(any(report['failedImages'] for report in reports.values()))
    return 0


if __name__ == '__main__':
    sys.exit(main())
