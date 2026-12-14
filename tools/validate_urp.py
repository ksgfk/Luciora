"""Run and check the URP visual suites against the same unmodified world on each backend."""
import argparse
from pathlib import Path
import sys
import zipfile

from benchmark import ROOT, read_json, write_json
from host_platform import supported_backends
from validate_visual import build_artifacts, capture, check_capture_log
from validation import check_urp, create_resource_pack


def client_jar(classpath):
    for item in classpath:
        path = Path(item)
        if path.suffix == '.jar' and path.is_file() and path.name.startswith('minecraft-'):
            with zipfile.ZipFile(path) as jar:
                names = set(jar.namelist())
                if {'version.json', 'assets/minecraft/textures/block/bricks.png'} <= names:
                    return path
    raise FileNotFoundError('The prepared client classpath does not contain Minecraft textures')


def scenes(suite):
    path = ROOT / 'tools' / 'validation' / f'urp-{suite}.json'
    names = [scene['name'] for scene in read_json(path)['scenes']]
    missing = set(check_urp.SCENES[suite][1]).difference(names)
    if missing or len(set(names)) != len(names):
        raise ValueError(f'{path}: missing scenes {sorted(missing)} or duplicate scene names')
    return path, names


def check_session(directory, mode, names, scene_path):
    result = read_json(directory / 'visual-result.json')
    if (result['status'] != 'completed' or result['renderer'] != 'luciora' or result['backend'] != mode
            or result['index'] != len(names) or [s['name'] for s in result['scenes']] != names):
        raise ValueError(f'{directory}: incomplete capture or incorrect backend')
    if read_json(directory / 'scenes.json') != read_json(scene_path):
        raise ValueError(f'{directory}: capture predates a scene change')
    log = (directory / 'game.log').read_text(encoding='utf-8', errors='replace')
    check_capture_log(log)
    if 'SYNC-HAZARD' in log:
        raise ValueError(f'{directory}: synchronization hazard')


def run_suite(args, suite, spec):
    scene_path, names = scenes(suite)
    output = args.output / suite
    options = args.options
    if spec and suite in check_urp.LAB_PBR_SUITES:
        pack = output / 'pack'
        create_resource_pack.main(['--minecraft-jar', str(client_jar(spec['baseClasspath'])), '--options',
                                   str(options), '--output', str(pack), '--labpbr'])
        options = pack / 'options.txt'
    for mode in args.modes:
        if spec:
            capture(args.world, options, scene_path, output, mode, args.configuration, True, spec=spec,
                    in_place_world=True, render_pipeline='luciora:urp', render_scale=1.)
        check_session(output / mode, mode, names, scene_path)
    check_urp.check_captures(suite, [output / m for m in args.modes])
    return len(names)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--world', type=Path, help='Source world on the output volume. Saving is disabled.')
    parser.add_argument('--options', type=Path, help='Client options for a 1280 x 720, 16:9 capture')
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--configuration', choices=['Debug', 'Release'], default='Debug')
    parser.add_argument('--modes', nargs='+', choices=supported_backends(), default=supported_backends())
    parser.add_argument('--suites', nargs='+', choices=sorted(check_urp.SCENES), default=sorted(check_urp.SCENES))
    parser.add_argument('--check-only', action='store_true', help='Recheck prior captures without launching the game')
    args = parser.parse_args(argv)
    if len(set(args.modes)) != len(args.modes) or len(set(args.suites)) != len(args.suites):
        parser.error('Each backend and suite may be specified once')
    args.output = args.output.resolve()
    spec = None
    if not args.check_only:
        if not args.world or not (args.world / 'level.dat').is_file() or not args.options or not args.options.is_file():
            parser.error('Capture requires --world and --options')
        args.world, args.options = args.world.resolve(), args.options.resolve()
        if args.output.is_relative_to(args.world):
            parser.error('The output directory must be outside the world')
        args.output.mkdir(parents=True, exist_ok=True)
        if any((args.output / suite).exists() for suite in args.suites):
            parser.error('Choose an output directory without existing sessions for the requested suites')
        spec = build_artifacts(args.output, args.modes, args.configuration, offline=True)
    elif not args.output.is_dir():
        parser.error('No captures at --output')
    results = {}
    for suite in args.suites:
        try:
            count = run_suite(args, suite, spec)
            results[suite] = {'capturesPerBackend': count, 'passed': True}
        except (OSError, RuntimeError, ValueError, KeyError) as error:
            print(f'{suite} failed: {error}', file=sys.stderr, flush=True)
            results[suite] = {'passed': False, 'error': str(error)}
        if not args.check_only:
            write_json(args.output / 'urp-results.json', {'backends': args.modes, 'suites': results})
    return int(any(not item['passed'] for item in results.values()))


if __name__ == '__main__':
    sys.exit(main())
