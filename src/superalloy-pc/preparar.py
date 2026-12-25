"""First-run installer from original Super Alloy Crush PC data, without bundled game/engine."""
import argparse
import json
import os
from pathlib import Path
import shutil
import signal
import sys
import zipfile

ROOT = Path(__file__).resolve().parent
TOOLS = ROOT / 'tools'
sys.path.insert(0, str(TOOLS))
from base_preparer import digest, write_atomic, status, patch_managed
import cleanup_sources as cleanup
import fmod_extract

VERSION = '2022.3.12f1'
DATA_DIR_NAME = 'Super Alloy Crush_Data'
ANDROID = 'https://download.unity3d.com/download_unity/4fe6e059c7ef/TargetSupportInstaller/UnitySetup-Android-Support-for-Editor-2022.3.12f1.exe'
EDITOR = 'https://download.unity3d.com/download_unity/4fe6e059c7ef/Windows64EditorInstaller/UnitySetup64-2022.3.12f1.exe'
SHARP_NAMES = r'(?i)(font|atlas|text|icon|cursor|arrow|logo|neverland|discord)'


def valid_tree(directory, hashes):
    return all(
        (directory / name).is_file() and digest(directory / name) == pin
        for name, pin in hashes.items()
        if name != 'player.json'
    )


def ready(root, recipe, full=False):
    try:
        state = json.loads((root / 'game/installed.json').read_text(encoding='utf-8'))
        if state['recipe'] != recipe:
            return False
        for name, row in state['files'].items():
            p = (root / 'game' / name)
            if not p.resolve().is_relative_to((root / 'game').resolve()) or p.is_symlink():
                return False
            st = p.stat()
            if st.st_size != row['size'] or st.st_mtime_ns != row['mtime_ns']:
                return False
            if full and digest(p) != row['sha256']:
                return False
        return bool(state['files'])
    except (OSError, KeyError, TypeError, ValueError):
        return False


def verify_originals(root, manifest):
    candidates = [p.parent for p in (root / 'gamedata').rglob(DATA_DIR_NAME) if p.is_dir()]
    if len(candidates) != 1:
        raise ValueError('Pon en gamedata las carpetas originales: Super Alloy Crush_Data y MonoBleedingEdge.')
    source = candidates[0].resolve()
    if not source.is_relative_to((root / 'gamedata').resolve()):
        raise ValueError('Ruta de origen fuera de gamedata.')
    items = list(manifest['game'].items())
    for i, (relative, row) in enumerate(items):
        src = source / relative
        if not src.resolve().is_relative_to(source) or src.is_symlink() or not src.is_file():
            raise ValueError('Falta el archivo original ' + relative)
        if src.stat().st_size != row['size'] or digest(src) != row['sha256']:
            raise ValueError('La edicion de Windows no coincide: ' + relative)
        if i % 16 == 0 or row['size'] > (64 << 20):
            status(2 + int(16 * i / len(items)), 'VERIFICANDO ORIGINALES', f'{i}/{len(items)} ARCHIVOS')
    return source / DATA_DIR_NAME, source


def optimize_globalgamemanagers(ggm_path):
    import UnityPy
    env = UnityPy.load(str(ggm_path))
    changed = False
    for obj in env.objects:
        if obj.type.name == 'TimeManager':
            tree = obj.read_typetree()
            tree['Fixed Timestep'] = 0.02
            tree['Maximum Allowed Timestep'] = 0.05
            tree['Maximum Particle Timestep'] = 0.05
            obj.save_typetree(tree)
            changed = True
        elif obj.type.name == 'Physics2DSettings':
            tree = obj.read_typetree()
            tree['m_VelocityIterations'] = 4
            tree['m_PositionIterations'] = 2
            tree['m_ReuseCollisionCallbacks'] = True
            if isinstance(tree.get('m_JobOptions'), dict):
                tree['m_JobOptions']['useMultithreading'] = True
            obj.save_typetree(tree)
            changed = True
        elif obj.type.name == 'ResourceManager':
            tree = obj.read_typetree()
            if tree.get('m_DependentAssets'):
                tree['m_DependentAssets'] = []
                obj.save_typetree(tree)
                changed = True
    if changed:
        ggm_path.write_bytes(env.file.save())


def install(root, manifest):
    if ready(root, manifest['recipe']):
        if cleanup.pending(root):
            if not ready(root, manifest['recipe'], full=True):
                raise ValueError('La instalacion requiere verificacion.')
            cleanup.finish(root, verified=True)
        status(100, 'DATOS YA PREPARADOS', '', 1)
        return
    from pmunity import player, winbcl, android_data, textures, settings, quality, unity_version
    from pmunity.job import Job
    from pmunity.shaders import step

    work = root / '.preparacion'
    if work.is_symlink():
        raise ValueError('La preparacion no puede ser un enlace.')
    work.mkdir(exist_ok=True)
    used = sum(p.stat().st_size for p in work.rglob('*') if p.is_file() and not p.is_symlink())
    if shutil.disk_usage(root).free < max(256 << 20, manifest['minimum_free_bytes'] - used):
        raise ValueError('Espacio insuficiente para preparar esta edicion de Windows. Consulta VERSION REQUERIDA.txt.')

    data, original_root = verify_originals(root, manifest)
    consumed = [original_root / name for name in manifest['game']]
    if os.name == 'posix':
        cleanup.store(root, cleanup.capture(root, consumed))
    if str(unity_version.of_data(str(data))) != VERSION:
        raise ValueError('La copia debe usar Unity ' + VERSION)

    official = work / 'unity-player'
    if not valid_tree(official, manifest['unity']):
        status(20, 'PREPARANDO MOTOR OFICIAL', 'REQUIERE INTERNET O MODULO OFICIAL LOCAL')
        local = root / 'gamedata' / ('UnitySetup-Android-Support-for-Editor-' + VERSION + '.exe')
        player.fetch(VERSION, str(official), installer=str(local) if local.is_file() else ANDROID)
        if not valid_tree(official, manifest['unity']):
            raise ValueError('El modulo oficial de Unity no coincide con la revision.')
        if local.is_file():
            consumed.append(local)

    bcl = work / 'winbcl'
    if not valid_tree(bcl, manifest['winbcl']):
        status(26, 'ADAPTANDO BIBLIOTECAS MONO', 'DESCARGANDO ARCHIVOS OFICIALES NECESARIOS')
        local = root / 'gamedata' / ('UnitySetup64-' + VERSION + '.exe')
        winbcl.supply(str(data), str(bcl), version=VERSION, installer=str(local) if local.is_file() else EDITOR, player=str(official))
        if not valid_tree(bcl, manifest['winbcl']):
            raise ValueError('Las bibliotecas Mono oficiales no coinciden con la revision.')
        if local.is_file():
            consumed.append(local)
    if os.name == 'posix':
        cleanup.store(root, cleanup.capture(root, consumed))

    converted = work / 'converted'
    config = {
        'version': 1,
        'textures': {
            'quality': 'fast',
            'mode': 'search',
            'block': [6, 6],
            'sharp_block': [4, 4],
            'sharp_names': SHARP_NAMES,
            'scale': 1.0,
            'scale_sharp': 1.0,
            'keep_max': 32,
            'min_convert': 8,
            'mips': 'keep',
            'threads': 2,
            'spill_mb': 64,
        },
        'settings': {'graphics_apis': [11], 'mouse_events': False},
        'quality': {
            'profile': 'handheld',
            'pixel_lights': 0,
            'msaa': 0,
            'shadow_resolution': 0,
            'anisotropic': 0,
            'soft_particles': False,
        },
    }
    job = Job(str(data), str(converted), config)

    status(32, 'CONVIRTIENDO SHADERS A GLES3', '17 SHADERS DEL JUEGO (FP16 FRAG)')
    step.run(job, sources=('d3d11',), hlslcc=str(TOOLS / 'pmhlslcc'), precision='mediump-frag')

    status(42, 'OPTIMIZANDO TEXTURAS', 'ASTC 6X6 Y 4X4 SIN REDUCIR RESOLUCION')
    textures.run(job)

    status(64, 'OPTIMIZANDO MOTOR Y FISICAS')
    settings.run(job)
    quality.run(job)
    optimize_globalgamemanagers(converted / 'globalgamemanagers')

    aa_dir = converted / 'StreamingAssets/aa/StandaloneWindows64'
    if aa_dir.is_dir():
        for vb in aa_dir.glob('*video*.bundle'):
            vb.unlink(missing_ok=True)
    for src in data.rglob('*'):
        if not src.is_file():
            continue
        rel = src.relative_to(data)
        if rel.parts[0] == 'Plugins':
            continue
        if rel.parts[0] == 'StreamingAssets' and 'video' in src.name.lower() and src.suffix.lower() == '.bundle':
            continue
        dst = converted / rel
        if rel.parts[0] == 'StreamingAssets' and src.suffix.lower() == '.bank':
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes(b'SRF1STUBBANK0000')
            continue
        if not dst.exists():
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, dst)

    (converted / 'boot.config').write_text(
        'wait-for-native-debugger=0\n'
        'hdr-display-enabled=0\n'
        'gc-max-time-slice=2\n'
        'job-worker-count=3\n'
        'gfx-enable-gfx-jobs=1\n'
        'gfx-enable-native-gfx-jobs=1\n',
        encoding='utf-8',
        newline='\n',
    )

    audio_dir = work / 'audio'
    if not (audio_dir / 'fmod.pak').is_file() or not (audio_dir / 'fmod.idx').is_file():
        status(70, 'EXTRAYENDO AUDIO FMOD', '244 PISTAS VORBIS ORIGINALES')
        fmod_extract.extract_banks(data / 'StreamingAssets', audio_dir)

    status(76, 'APLICANDO CONTROLES Y OPTIMIZACION RAM')
    patched, helper = patch_managed(data, work, manifest)

    stage = work / 'android'
    if stage.exists():
        shutil.rmtree(stage)
    args = [
        '--src', str(converted),
        '--pkg', str(official),
        '--out', str(stage),
        '--name', 'superalloy',
        '--mono-etc', str(original_root / 'MonoBleedingEdge/etc'),
        '--package', 'com.portlandia.superalloy',
        '--graphics-apis', '11',
        '--mt-rendering', 'on',
        '--blit', 'never',
        '--swappy', 'off',
        '--min-sdk', '22',
        '--min-gles', '3.0',
        '--pack', 'all',
    ]
    for dll in sorted(bcl.glob('*.dll')):
        args += ['--managed-file', str(dll)]
    args += ['--managed-file', str(patched), '--managed-file', str(helper)]

    status(82, 'EMPAQUETANDO DATOS LOCALES', 'LOS ORIGINALES NO SE MODIFICAN')
    android_data.main(args)

    output = stage / 'zip'
    with zipfile.ZipFile(output / 'superalloy.apk') as apk:
        if apk.testzip():
            raise ValueError('El paquete generado esta incompleto.')
        for p in (patched, helper):
            if apk.read('assets/bin/Data/Managed/' + p.name) != p.read_bytes():
                raise ValueError('Falta el parche administrado: ' + p.name)

    (output / 'lib').mkdir(exist_ok=True)
    for p in official.rglob('*.so'):
        if p.parent.name == 'armeabi-v7a':
            shutil.copyfile(p, output / 'lib' / p.name)
            if p.name == 'libmonobdwgc-2.0.so':
                shutil.copyfile(p, output / 'lib/libmono.so')

    fmod_out = output / 'fmod'
    fmod_out.mkdir(exist_ok=True)
    shutil.copyfile(audio_dir / 'fmod.pak', fmod_out / 'fmod.pak')
    shutil.copyfile(audio_dir / 'fmod.idx', fmod_out / 'fmod.idx')

    bundles_dir = output / 'bundles'
    bundles_dir.mkdir(exist_ok=True)
    patched_aa = stage / 'superalloy/assets/aa/StandaloneWindows64'
    for prefix in ('hintimg', 'storyimg', 'charaimg'):
        matches = list(patched_aa.glob(f'{prefix}_assets_all_*.bundle'))
        if not matches:
            raise ValueError('Falta el bundle convertido: ' + prefix)
        shutil.copyfile(matches[0], bundles_dir / f'{prefix}.bundle')
    for obb in output.glob('*.obb'):
        obb.unlink()

    pmap = output / 'plugins.map'
    pmap_txt = pmap.read_text(encoding='utf-8') if pmap.is_file() else ''
    lines = [l for l in pmap_txt.splitlines() if not l.startswith(('map fmodstudio', 'map resonanceaudio'))]
    lines.insert(0, 'map fmodstudio stub fmod')
    lines.insert(1, 'map fmodstudioL stub fmod')
    lines.insert(2, 'map resonanceaudio stub fmod')
    pmap.write_text('\n'.join(lines) + '\n', encoding='utf-8', newline='\n')

    game = root / 'game'
    if game.exists():
        raise ValueError('game existe pero no pasa la verificacion. Conserva saves y retira solo game para reinstalar.')
    status(94, 'VERIFICANDO INSTALACION FINAL')
    files = {}
    for p in output.rglob('*'):
        if p.is_file():
            st = p.stat()
            files[p.relative_to(output).as_posix()] = {'size': st.st_size, 'mtime_ns': st.st_mtime_ns, 'sha256': digest(p)}
    write_atomic(output / 'installed.json', json.dumps({'recipe': manifest['recipe'], 'files': files}))
    output.rename(game)
    if cleanup.pending(root):
        if not ready(root, manifest['recipe'], full=True):
            raise ValueError('La instalacion no paso la verificacion final; se conservan los originales.')
        cleanup.finish(root, verified=True)
    if not work.resolve().is_relative_to(root.resolve()) or work.is_symlink():
        raise ValueError('Ruta temporal no valida.')
    shutil.rmtree(work)
    status(100, 'INSTALACION COMPLETA', 'ABRIENDO SUPER ALLOY CRUSH', 1)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--root', type=Path, default=ROOT)
    p.add_argument('--check', action='store_true')
    args = p.parse_args()
    root = args.root.resolve()
    manifest = json.loads((TOOLS / 'inputs.json').read_text(encoding='utf-8'))
    if args.check:
        return 0 if ready(root, manifest['recipe']) and not cleanup.pending(root) else 4
    install(root, manifest)
    return 0


if __name__ == '__main__':
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(130))
    try:
        sys.exit(main())
    except Exception as e:
        status(0, 'INSTALACION PENDIENTE', str(e).splitlines()[0], -1)
        sys.exit(2)
