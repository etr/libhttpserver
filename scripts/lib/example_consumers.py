"""Copy, compile and smoke all examples outside the source/build trees."""
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
from example_inventory import HEADERS, SOURCES
from package_integration import compile_probe

def traced_dependencies(text):
    """Extract (soname, resolved path) pairs from ldd trace output.

    ldd still exits 0 when the loader interleaves diagnostic lines naming
    the traced binary -- and the consumer directory name itself contains
    'libhttpserver' -- so linkage is decided only by actual dependency
    lines (resolved or 'not found'), never by a substring scan over the
    whole output.
    """
    pairs = []
    for line in text.splitlines():
        match = re.match(r'\s*(\S+)\s*(?:=>\s*(\S+))?\s*\(0x[0-9a-fA-F]+\)\s*$', line)
        if match:
            pairs.append((match.group(1), match.group(2)))
            continue
        missing = re.match(r'\s*(\S+)\s+=>\s+not found\s*$', line)
        if missing:
            pairs.append((missing.group(1), None))
    return pairs

def static_link_rpaths(libraries):
    """Runtime search directories for a static link's shared dependencies.

    DT_RUNPATH is not transitive: the installed shared library resolves its
    own provider dependencies through its baked runpath, but a consumer
    linked against the static archive carries the DT_NEEDED entries itself
    and falls through to the system libraries, whose symbol versions the
    provider archives' verneed may not match (round-15 cxx20-on: "version
    'OPENSSL_3.5.0' not found" against the runner's system OpenSSL 3.0).
    Every -L directory of the static link is therefore baked as a runpath,
    mirroring how the shared library reaches its provider dependencies.
    """
    directories = []
    for flag in libraries:
        if not flag.startswith('-L') or len(flag) == 2:
            continue
        path = Path(flag[2:]).resolve()
        if path.is_dir() and path not in directories:
            directories.append(path)
    return directories

source, build, prefix, consumer = map(lambda p: Path(p).resolve(), sys.argv[1:])
env = dict(os.environ, PKG_CONFIG_PATH='', PKG_CONFIG_LIBDIR=str(prefix / 'lib/pkgconfig'),
           LD_LIBRARY_PATH=str(prefix / 'lib'), DYLD_LIBRARY_PATH=str(prefix / 'lib'))
compiler = os.environ.get('CXX', 'c++')

def command(argv, cwd, environment, **kwargs):
    result = subprocess.run(argv, cwd=cwd, env=environment, capture_output=True, text=True, timeout=120)
    if result.returncode:
        raise RuntimeError(shlex.join(argv) + '\n' + result.stdout + result.stderr)
    return result.stdout + result.stderr

def pkg(*arguments):
    return shlex.split(command(['pkg-config', '--define-variable=prefix=' + str(prefix), *arguments, 'libhttpserver'], consumer, env))

consumer.mkdir(exist_ok=True)
for name, unit in SOURCES.items():
    shutil.copy2(source / unit, consumer / (name + '.cpp'))
for name in HEADERS:
    shutil.copy2(source / 'examples' / name, consumer / name)
flags = pkg('--cflags') + ['-pthread']
for linkage in ('shared', 'static'):
    directory = consumer / linkage; directory.mkdir()
    libraries = pkg('--libs', *(['--static'] if linkage == 'static' else []))
    if linkage == 'static':
        libraries = [str(prefix / 'lib/libhttpserver.a') if flag == '-lhttpserver' else flag for flag in libraries]
    libraries += ['-pthread', '-Wl,-rpath,' + str(prefix / 'lib')]
    if linkage == 'static':
        libraries += ['-Wl,-rpath,' + str(path) for path in static_link_rpaths(libraries)]
    for name in SOURCES:
        compile_probe(compiler, [consumer / (name + '.cpp')], flags, libraries, directory / name,
                      command, env, source, build, prefix, False, ['-O1', '-g'])
        if sys.platform.startswith('linux'):
            loaded = command(['ldd', str(directory / name)], consumer, env)
            staged = [(soname, path) for soname, path in traced_dependencies(loaded)
                      if 'libhttpserver' in soname]
            if linkage == 'static' and staged:
                raise RuntimeError('static example loaded a shared libhttpserver: ' + name
                                   + '\n' + '\n'.join(soname if path is None else soname + ' => ' + path
                                                      for soname, path in staged))
            if linkage == 'shared' and (not staged or any(path is None or str(prefix / 'lib') not in path
                                                          for soname, path in staged)):
                raise RuntimeError('shared example did not load the staged library: ' + name
                                   + '\n' + loaded)
        print('PASS installed native example: ' + name + ' (' + linkage + ')', flush=True)
    lane = os.environ.get('V3_TLS_MODE')
    if lane is None:
        lane = 'yes' if 'S["enable_v3_tls"]="yes"' in (build / 'config.status').read_text() else 'no'
    smoke_env = dict(env, V3_EXAMPLES_DIR=str(directory), V3_ROTATION_EXAMPLE=str(directory / 'tls_rotation'),
                     V3_TLS_FIXTURES=str(source / 'test/data/tls_credentials'), V3_TLS_MODE=lane)
    python = shlex.split(os.environ.get('PYTHON', sys.executable))
    output = command(python + [str(source / 'test/integ/examples_test.py')], consumer, smoke_env)
    print(output, end='')
    print('PASS installed example runtime (' + linkage + ')', flush=True)
