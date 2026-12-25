"""Remove consumed originals only after a successful, verified console install."""
import json
import os
from pathlib import Path, PurePosixPath
import stat
import subprocess
import zipfile

PENDING = '.source-cleanup.pending.json'
PROTECTED_DIRS = {'save','saves','savedata','savegame','savegames','userdata','home','backup','backups','.git'}
PROTECTED_NAMES = {'prod.keys','title.keys','leeme.txt','readme.txt','readme.md','version requerida.txt','game.rxdata','game.rvdata','game.rvdata2','playerprefs'}


def within(path,parent):
    try:Path(path).resolve().relative_to(Path(parent).resolve());return True
    except ValueError:return False


def saved_name(value):
    parts=[p.casefold() for p in PurePosixPath(value.replace('\\','/')).parts]
    if not parts:return False
    name=parts[-1]
    return (any(p in PROTECTED_DIRS for p in parts[:-1]) or name.endswith(('.sav','.save','.srm','.state')) or
            (name.startswith(('save','game')) and name.endswith(('.rxdata','.rxdata.bak','.rvdata','.rvdata2'))))


def archive_has_saves(root,path):
    suffix=path.suffix.casefold()
    if suffix not in ('.zip','.rar','.7z'):return False
    try:
        if suffix=='.zip':
            with zipfile.ZipFile(path) as z:return any(saved_name(n) for n in z.namelist())
        tools=[root/'setup/archive/7zzs',root/'tools/7zz',root/'7zz']
        tool=next((p for p in tools if p.is_file()),None)
        if tool is None:return True
        result=subprocess.run([str(tool),'l','-ba','-slt','--',str(path)],stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=30)
        if result.returncode:return True
        return any(saved_name(line[7:]) for line in result.stdout.decode('utf-8',errors='replace').splitlines() if line.startswith('Path = '))
    except (OSError,ValueError,subprocess.SubprocessError):return True


def pending(root):
    return os.name == 'posix' and (Path(root)/PENDING).is_file()


def identity(path):
    s=path.stat()
    return [s.st_dev,s.st_ino,s.st_size,s.st_mtime_ns]


def eligible(root,path):
    root=Path(root).resolve()
    gd=root/'gamedata'
    path=Path(path).absolute()
    if gd.is_symlink() or not gd.is_dir() or not within(gd,root) or path.is_symlink():return False
    try:
        relative=path.relative_to(gd)
        if not relative.parts or '..' in relative.parts or not within(path,gd):return False
        parts=[s.casefold() for s in relative.parts]
        if any(p in PROTECTED_DIRS for p in parts[:-1]):return False
        name=parts[-1]
        if name in PROTECTED_NAMES or name.startswith(('coloca aqui','coloca aquí')):return False
        if name.endswith(('.sav','.save','.srm','.state','.keys')):return False
        if name.startswith(('save','savedata','savegame','game')) and name.endswith(('.rxdata','.rxdata.bak','.rvdata','.rvdata2','.dat','.json','.bak')):return False
        parent=path.parent
        while parent!=gd:
            if parent.is_symlink():return False
            parent=parent.parent
        return stat.S_ISREG(path.stat().st_mode)
    except (OSError,ValueError):return False


def capture(root,paths):
    root=Path(root).resolve()
    rows={}
    for selected in paths:
        selected=Path(selected)
        candidates=selected.rglob('*') if selected.is_dir() and not selected.is_symlink() else [selected]
        for p in candidates:
            if eligible(root,p):
                rows[p.absolute().relative_to(root).as_posix()]=identity(p)
    return {'schema':1,'files':rows}


def store(root,plan):
    root=Path(root).resolve()
    p=root/PENDING
    temp=p.with_name(p.name+'.next')
    with temp.open('w',encoding='utf-8') as f:
        json.dump(plan,f,ensure_ascii=False)
        f.flush()
        os.fsync(f.fileno())
    temp.replace(p)


def finish(root,verified=False,allow_windows=False):
    if verified is not True:raise ValueError('No se borran originales sin verificar la instalacion.')
    root=Path(root).resolve()
    if os.name!='posix' and not allow_windows:return {'removed':[],'skipped_platform':True}
    p=root/PENDING
    if not p.is_file():return {'removed':[]}
    plan=json.loads(p.read_text(encoding='utf-8'))
    report={'removed':[],'kept':[],'freed_bytes':0}
    parents=set()
    for name,old in plan['files'].items():
        relative=PurePosixPath(name)
        if relative.is_absolute() or '..' in relative.parts or not relative.parts or relative.parts[0]!='gamedata':
            report['kept'].append([name,'unsafe path']);continue
        path=root.joinpath(*relative.parts)
        if not path.exists():continue
        if not eligible(root,path) or identity(path)!=old:
            report['kept'].append([name,'protected or changed since preparation']);continue
        if archive_has_saves(root,path):
            report['kept'].append([name,'archive may contain personal saves']);continue
        try:
            path.unlink()
            report['removed'].append(name)
            report['freed_bytes']+=old[2]
            parents.add(path.parent)
        except OSError as e:report['kept'].append([name,type(e).__name__])
    gd=root/'gamedata'
    for parent in sorted(parents,key=lambda x:len(x.parts),reverse=True):
        while parent!=gd and within(parent,gd) and not parent.is_symlink():
            try:parent.rmdir()
            except OSError:break
            parent=parent.parent
    reports=root/'reports'
    reports.mkdir(exist_ok=True)
    (reports/'source-cleanup.json').write_text(json.dumps(report,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
    p.unlink(missing_ok=True)
    return report


def android_install(root,config,paths,force,prepare,check,load,save,progress,mod_signature):
    if os.name!='posix':return prepare(root,config,paths,force)
    root=Path(root).resolve()
    old=load(root/PENDING,{})
    finishing=old.get('verified') is True
    if paths and not finishing:
        consumed=list(paths)
        mod=config.get('optional_mod_dir')
        if mod:
            directory=root/'gamedata'/mod
            if directory.is_dir():
                consumed += [p for p in directory.iterdir() if p.is_file() and p.suffix.lower() in ('.apk','.obb','.zip')]
        store(root,capture(root,consumed))
    if not (root/PENDING).is_file():raise ValueError('Faltan archivos originales para instalar.')
    namespace=progress.__globals__
    namespace['_cleanup_defer_complete']=True
    old_defer=os.environ.get('DANI_DEFER_INSTALL_SUCCESS')
    os.environ['DANI_DEFER_INSTALL_SUCCESS']='1'
    try:
        if paths and not finishing:prepare(root,config,paths,force)
        progress(99,'VERIFICANDO INSTALACION','COMPROBANDO LOS DATOS ANTES DE LIBERAR ESPACIO',force=True)
        state=check(root,config,quick=False)
        plan=load(root/PENDING,{})
        plan['files']={name:row for name,row in plan['files'].items() if name not in state['files']}
        plan['verified']=True
        store(root,plan)
        report=finish(root,verified=True)
        # Removing an installed optional FIFA mod's source must not look like
        # a request to revert the already installed mod on the next startup.
        if config.get('optional_mod_dir'):
            directory=root/'gamedata'/config['optional_mod_dir']
            remaining=[p for p in directory.iterdir() if p.is_file() and p.suffix.lower() in ('.apk','.obb','.zip')] if directory.is_dir() else []
            if not remaining:state['recipe']['mod_signature']=mod_signature(root,config)
        state['source_cleanup']=report
        save(root/'preparacion.json',state)
    finally:
        namespace['_cleanup_defer_complete']=False
        if old_defer is None:os.environ.pop('DANI_DEFER_INSTALL_SUCCESS',None)
        else:os.environ['DANI_DEFER_INSTALL_SUCCESS']=old_defer
    progress(100,'INSTALACION COMPLETA','ORIGINALES INSTALADOS LIBERADOS',final=1,force=True)


def rgss_install(root,source,check_only,install,progress):
    root=Path(root).resolve()
    if os.name!='posix':return install(root,source,check_only)
    if check_only:
        result=install(root,source,True)
        if pending(root):raise ValueError('Falta finalizar la liberacion de originales.')
        return result
    from rgss_source import discover
    selected=discover(root,source)
    if selected is not None:store(root,capture(root,[selected]))
    namespace=progress.__globals__
    namespace['_cleanup_defer_complete']=True
    old_defer=os.environ.get('DANI_DEFER_INSTALL_SUCCESS')
    os.environ['DANI_DEFER_INSTALL_SUCCESS']='1'
    try:
        install(root,source,False)
        install(root,source,True)
        for name in ('resources.zip',):
            path=root/'game'/name
            if path.is_file():
                with zipfile.ZipFile(path) as z:
                    if z.testzip():raise ValueError('Los recursos instalados no pasan CRC; se conservan los originales.')
        finish(root,verified=True)
    finally:
        namespace['_cleanup_defer_complete']=False
        if old_defer is None:os.environ.pop('DANI_DEFER_INSTALL_SUCCESS',None)
        else:os.environ['DANI_DEFER_INSTALL_SUCCESS']=old_defer
    progress(100,'INSTALACION COMPLETA','ORIGINALES INSTALADOS LIBERADOS',1)


def sparklite_install(root,apk,encoder,install,prepared,sha256):
    if os.name!='posix':return install(root,apk,encoder)
    root=Path(root).resolve()
    if apk is not None:store(root,capture(root,[apk]))
    info=install(root,apk,encoder)
    if info is None:raise ValueError('No hay instalacion verificada de Sparklite.')
    if pending(root):
        active=root/'installed'
        if not info.get('runtime_sha256') or sha256(active/'runtime-assets.apk')!=info['runtime_sha256']:
            raise ValueError('La instalacion no pasa la verificacion; se conserva el APK.')
        for name,pin in info['original_libraries_sha256'].items():
            if not within(active/name,active) or sha256(active/name)!=pin:
                raise ValueError('Una biblioteca instalada no coincide; se conserva el APK.')
        finish(root,verified=True)
    return info


def wild_install(root,install,find_input,progress):
    if os.name!='posix':return install(root)
    root=Path(root).resolve()
    if not (pending(root) and (root/'game/installed.json').is_file()):
        selected=find_input(root/'gamedata')
        store(root,capture(root,[selected]))
        old=os.environ.get('DANI_DEFER_INSTALL_SUCCESS')
        os.environ['DANI_DEFER_INSTALL_SUCCESS']='1'
        try:install(root)
        finally:
            if old is None:os.environ.pop('DANI_DEFER_INSTALL_SUCCESS',None)
            else:os.environ['DANI_DEFER_INSTALL_SUCCESS']=old
    game=root/'game'
    if not (game/'installed.json').is_file():raise ValueError('La instalacion no ha terminado.')
    import hashlib
    def sha(path):
        h=hashlib.sha256()
        with path.open('rb') as f:
            for block in iter(lambda:f.read(4<<20),b''):h.update(block)
        return h.hexdigest()
    pins=json.loads((root/'tools/inputs.json').read_text(encoding='utf-8'))['unity']
    for name in ('libmain.so','libunity.so','libmono.so'):
        accepted={pin for path,pin in pins.items() if Path(path).name==name}
        if sha(game/'lib'/name) not in accepted:raise ValueError('Biblioteca instalada no verificada; se conservan los originales.')
    packages=[p for p in game.iterdir() if p.suffix.lower() in ('.apk','.obb') and p.is_file()]
    if not any(p.suffix.lower()=='.apk' for p in packages):raise ValueError('Falta el APK preparado.')
    for path in packages:
        with zipfile.ZipFile(path) as z:
            if z.testzip():raise ValueError('Los datos preparados no pasan CRC; se conservan los originales.')
    finish(root,verified=True)
    progress(100,'INSTALACION COMPLETA','ORIGINALES INSTALADOS LIBERADOS',1)


def apple_cleanup(root):
    if os.name!='posix':return
    root=Path(root).resolve()
    import hashlib
    def sha(path):
        h=hashlib.sha256()
        with path.open('rb') as f:
            for block in iter(lambda:f.read(4<<20),b''):h.update(block)
        return h.hexdigest()
    expected=(root/'installer/apk.sha256').read_text().split()[0]
    packages=[p for p in (root/'gamedata').glob('*') if p.is_file() and p.suffix.lower()=='.apk' and not p.is_symlink()]
    packages=[p for p in packages if sha(p)==expected]
    if not packages:return
    installed=root/'game.apk'
    if installed.is_symlink() or not installed.is_file() or sha(installed)!=expected:
        raise ValueError('game.apk no es una copia independiente verificada; se conserva el original.')
    if not (root/'data-ready.json').is_file():raise ValueError('Falta la marca de instalacion.')
    for line in (root/'installer/files.tsv').read_text().splitlines():
        fields=line.split('\t')
        if len(fields)!=7:raise ValueError('Manifiesto de instalacion no reconocido.')
        path=root/fields[1]
        if not within(path,root) or path.stat().st_size!=int(fields[4]) or sha(path)!=fields[5]:
            raise ValueError('Los archivos instalados no pasan la verificacion; se conserva el APK.')
    store(root,capture(root,packages))
    finish(root,verified=True)


if __name__=='__main__':
    import sys
    if len(sys.argv)==3 and sys.argv[2]=='apple':apple_cleanup(Path(sys.argv[1]))
    else:raise SystemExit('Uso: cleanup_sources.py RUTA apple')
