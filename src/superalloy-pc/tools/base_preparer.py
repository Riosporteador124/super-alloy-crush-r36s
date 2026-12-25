import hashlib, os, subprocess, tarfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
DLL = "Assembly-CSharp.dll"
HELPER = "SuperAlloyLocal.dll"


def digest(path, algorithm='sha256'):
    with path.open('rb') as source:
        return hashlib.file_digest(source, algorithm).hexdigest()


def write_atomic(path, content):
    pending = path.with_name(path.name + '.part')
    pending.write_text(content, encoding='utf-8')
    pending.replace(path)


def status(percent, title, detail='', code=0):
    print(f'[{percent:3d}%] {title} {detail}', flush=True)
    target = os.environ.get('DANI_PREP_STATUS')
    if target:
        write_atomic(Path(target), f'{percent}\n{title}\n{detail}\n{code}\n')


def patch_managed(source, work, hashes):
    dotnet_override = os.environ.get('DANI_DOTNET')
    if dotnet_override:
        dotnet_bin = Path(dotnet_override)
    else:
        dotnet = work / 'dotnet'
        archive = HERE / 'dotnet-runtime.tar.gz'
        if digest(archive, 'sha512') != hashes['dotnet_sha512']:
            raise ValueError('El runtime del preparador no coincide con la distribucion de Microsoft.')
        dotnet.mkdir(exist_ok=True)
        if not (dotnet / 'dotnet').is_file():
            with tarfile.open(archive) as package:
                package.extractall(dotnet, filter='data')
        dotnet_bin = dotnet / 'dotnet'
    result = work / DLL
    patch = HERE / 'managed'
    env = dict(
        os.environ,
        DOTNET_SYSTEM_GLOBALIZATION_INVARIANT='1',
        DOTNET_CLI_TELEMETRY_OPTOUT='1',
        DOTNET_NOLOGO='1',
        DOTNET_CLI_HOME=str(work),
    )
    subprocess.run(
        [str(dotnet_bin), str(patch / 'PatchManaged.dll'), str(source / 'Managed' / DLL),
         str(patch / HELPER), str(result)],
        env=env,
        check=True,
    )
    return result, patch / HELPER
