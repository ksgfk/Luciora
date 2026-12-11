"""Exercise real LevelRenderer world nodes with both native backends."""
import argparse
import json
import shutil
import subprocess
import tempfile
import zipfile
from contextlib import ExitStack
from pathlib import Path

from host_platform import supported_backends
from shader_pack import read_pack
from benchmark import (
    LAUNCH_SPEC_PATH, ROOT, build_jvm_launch_command, gradle_command, process_options,
    read_json, terminate_process_tree, write_luciora_config,
)
from validate_visual import check_capture_log, link_region_storage


def probe_jar(path):
    classes = ROOT / 'build/classes/java/test'
    package = 'dev/luciora/worldprobe'
    with zipfile.ZipFile(path, 'w') as jar:
        for file in sorted((classes / package).rglob('*.class')):
            jar.write(file, file.relative_to(classes).as_posix())
        helper = 'dev/luciora/bridge/NativeModuleProbe.class'
        jar.write(classes / helper, helper)
        jar.writestr('fabric.mod.json', json.dumps({
            'schemaVersion': 1,
            'id': 'luciora-world-probe',
            'version': '1',
            'environment': 'client',
            'entrypoints': {'client': ['dev.luciora.worldprobe.WorldIntegrationProbe']},
            'mixins': ['luciora-world-probe.mixins.json'],
        }))
        jar.writestr('luciora-world-probe.mixins.json', json.dumps({
            'required': True,
            'package': 'dev.luciora.worldprobe.mixin',
            'compatibilityLevel': 'JAVA_25',
            'client': ['LevelProbeMixin', 'WorldNodeProbeMixin', 'CapturedWorldDrawProbeMixin', 'ProbePipelineAccessor', 'GlslInputsProbeMixin',
                       'GlslTranslatorProbeMixin', 'NativeCompilerProbeMixin', 'TerrainOverrideProbeMixin'],
            'injectors': {'defaultRequire': 1},
        }))


def check_glsl_families(game):
    """Every GLSL program has one ordinary family and, for terrain, one resident companion."""
    programs = families = paired = 0
    for path in (game / '.luciora/shader-cache/v6').glob('*.zip'):
        with zipfile.ZipFile(path) as archive:
            resident = json.loads(archive.read('interface.json'))['resident']
            pack = read_pack(archive.read('program.lcsp'))
        if len(pack.shaders) != 1:
            raise RuntimeError(f'Expected one translated GLSL shader in {path}')
        passes = pack.shaders[0][2]
        index = {(mode, mask): family for mode, _, family, mask in passes}
        expected = {('luciora:immediate', 0), ('luciora:vanilla_compat', 0)}
        if resident:
            expected.add(('luciora:vanilla_compat', 1))
        if set(index) != expected or len(passes) != len(expected):
            raise RuntimeError(f'Unexpected GLSL passes in {path}: {index}')
        ordinary = set(index.values())
        local = set(pack.pairs.values())
        if (index['luciora:immediate', 0] != index['luciora:vanilla_compat', 0] or
                len(ordinary) != 1 + int(resident) or ordinary & local or
                ordinary | local != set(range(len(pack.families)))):
            raise RuntimeError(f'Unexpected GLSL families in {path}: {index}, {pack.pairs}')
        programs += 1
        families += len(ordinary)
        paired += len(local)
    if not paired or families <= programs:
        raise RuntimeError('Expected the terrain override to exercise resident and pixel-local variants')
    return f'{programs} GLSL programs, {families} ordinary/resident families, {paired} pixel-local companions'


def run(spec, probe, game, world, options, backend, configuration):
    game.mkdir()
    shutil.copyfile(options, game / 'options.txt')
    write_luciora_config(game, rhi_validation=True)
    log_path = game / 'game.log'
    with ExitStack() as cleanup:
        link_region_storage(world, game / 'saves/probe', cleanup)
        command = build_jvm_launch_command(
            spec, include_luciora=True, native_config=configuration,
            extra_system_properties={
                'fabric.addMods': str(probe),
                'MC_DEBUG_ENABLED': 'true',
                'MC_DEBUG_DONT_SAVE_WORLD': 'true',
            },
            extra_program_args=['--graphicsBackend', 'LUCIORA_' + backend.upper(), '--gameDir', str(game), '--username', 'LucioraTest', '--quickPlaySingleplayer', 'probe'],
            classpath_argfile=game / 'classpath.args',
        )
        with log_path.open('wb') as log:
            process = subprocess.Popen(command, cwd=game, stdout=log, stderr=subprocess.STDOUT, **process_options())
            try:
                # Two live renderer switches and a resource-pack override each complete a full game reload.
                status = process.wait(timeout=360)
            finally:
                terminate_process_tree(process)
    if status or not (game / 'world-integration.ok').is_file():
        raise RuntimeError(f'{backend} world integration probe failed; see {log_path}')
    check_capture_log(log_path.read_text(encoding='utf-8', errors='replace'))
    variants = check_glsl_families(game)
    print(f'{backend}: {(game / "world-integration.ok").read_text(encoding="utf-8")}, {variants}', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--world', type=Path, required=True)
    parser.add_argument('--options', type=Path, required=True)
    parser.add_argument('--configuration', choices=['Debug', 'Release'], default='Release')
    parser.add_argument('--backends', choices=supported_backends(), nargs='+', default=supported_backends())
    args = parser.parse_args()
    parent = ROOT / 'build/verification'
    parent.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix='world-probe-', dir=parent))
    print(f'Game reports: {directory}', flush=True)
    with (directory / 'build.log').open('wb') as log:
        subprocess.run(gradle_command('testClasses', 'writeLaunchSpec', 'generateShaderPack', 'nativeStage' + args.configuration),
                       cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, check=True)
    probe = directory / 'world-probe.jar'
    probe_jar(probe)
    spec = read_json(LAUNCH_SPEC_PATH)
    for backend in args.backends:
        run(spec, probe, directory / backend, args.world.resolve(), args.options.resolve(), backend, args.configuration)


if __name__ == '__main__':
    main()
