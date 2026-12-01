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
from benchmark import (
    LAUNCH_SPEC_PATH, ROOT, build_jvm_launch_command, gradle_command, process_options,
    read_json, terminate_process_tree, write_raynium_config,
)
from validate_visual import check_capture_log, link_region_storage


def probe_jar(path):
    classes = ROOT / 'build/classes/java/test'
    package = 'dev/raynium/worldprobe'
    with zipfile.ZipFile(path, 'w') as jar:
        for file in sorted((classes / package).rglob('*.class')):
            jar.write(file, file.relative_to(classes).as_posix())
        helper = 'dev/raynium/bridge/NativeModuleProbe.class'
        jar.write(classes / helper, helper)
        jar.writestr('fabric.mod.json', json.dumps({
            'schemaVersion': 1,
            'id': 'raynium-world-probe',
            'version': '1',
            'environment': 'client',
            'entrypoints': {'client': ['dev.raynium.worldprobe.WorldIntegrationProbe']},
            'mixins': ['raynium-world-probe.mixins.json'],
        }))
        jar.writestr('raynium-world-probe.mixins.json', json.dumps({
            'required': True,
            'package': 'dev.raynium.worldprobe.mixin',
            'compatibilityLevel': 'JAVA_25',
            'client': ['LevelProbeMixin', 'WorldNodeProbeMixin', 'CapturedWorldDrawProbeMixin', 'ProbePipelineAccessor', 'GlslInputsProbeMixin',
                       'GlslTranslatorProbeMixin', 'NativeCompilerProbeMixin', 'TerrainOverrideProbeMixin'],
            'injectors': {'defaultRequire': 1},
        }))


def run(spec, probe, game, world, options, backend, configuration):
    game.mkdir()
    shutil.copyfile(options, game / 'options.txt')
    write_raynium_config(game, rhi_validation=True)
    log_path = game / 'game.log'
    with ExitStack() as cleanup:
        link_region_storage(world, game / 'saves/probe', cleanup)
        command = build_jvm_launch_command(
            spec, include_raynium=True, native_config=configuration,
            extra_system_properties={
                'fabric.addMods': str(probe),
                'MC_DEBUG_ENABLED': 'true',
                'MC_DEBUG_DONT_SAVE_WORLD': 'true',
            },
            extra_program_args=['--graphicsBackend', 'RAYNIUM_' + backend.upper(), '--gameDir', str(game), '--username', 'RayniumTest', '--quickPlaySingleplayer', 'probe'],
            classpath_argfile=game / 'classpath.args',
        )
        with log_path.open('wb') as log:
            process = subprocess.Popen(command, cwd=game, stdout=log, stderr=subprocess.STDOUT, **process_options())
            try:
                status = process.wait(timeout=180)
            finally:
                terminate_process_tree(process)
    if status or not (game / 'world-integration.ok').is_file():
        raise RuntimeError(f'{backend} world integration probe failed; see {log_path}')
    check_capture_log(log_path.read_text(encoding='utf-8', errors='replace'))
    print(f'{backend}: {(game / "world-integration.ok").read_text(encoding="utf-8")}', flush=True)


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
