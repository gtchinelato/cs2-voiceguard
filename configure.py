# vim: set sts=2 ts=8 sw=2 tw=99 et:
# Based on Metamod:Source samples/s2_sample_mm/configure.py (public domain).
import sys

try:
  from ambuild2 import run, util
except:
  sys.stderr.write('AMBuild 2.2+ must be installed to build this project: pip install git+https://github.com/alliedmodders/ambuild\n')
  sys.exit(1)

ambuild_version = getattr(run, 'CURRENT_API', '2.1')
if ambuild_version.startswith('2.1'):
  sys.stderr.write("AMBuild 2.2 or higher is required; please update\n")
  sys.exit(1)

parser = run.BuildParser(sourcePath=sys.path[0], api='2.2')
parser.options.add_argument('--hl2sdk-root', type=str, dest='hl2sdk_root', default=None,
    help='Folder that CONTAINS hl2sdk-cs2 (clone of alliedmodders/s2sdk, branch cs2)')
parser.options.add_argument('--hl2sdk-manifests', type=str, dest='hl2sdk_manifests', default=None,
    help='HL2SDK manifests source tree folder')
parser.options.add_argument('--mms_path', type=str, dest='mms_path', default=None,
    help='Metamod:Source source tree folder')
parser.options.add_argument('--enable-debug', action='store_const', const='1', dest='debug',
    help='Enable debugging symbols')
parser.options.add_argument('--enable-optimize', action='store_const', const='1', dest='opt',
    help='Enable optimization')
parser.options.add_argument('-s', '--sdks', default='cs2', dest='sdks',
    help='SDKs to build against (default: cs2)')
parser.options.add_argument('--targets', type=str, dest='targets', default='x86_64',
    help='Target architecture (default: x86_64)')
parser.Configure()
