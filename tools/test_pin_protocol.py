"""Build the in-memory PIN pairing regression with DevEco's host OpenSSL."""
from pathlib import Path
import subprocess
import sys
import tempfile

from prepare_deps import ROOT, host_dead_code_flags, host_libcrypto, native_sdk

cpp = ROOT / 'entry/src/main/cpp'
ux = cpp / 'uxplay-lib'
plist = cpp / 'libplist'
sdk = native_sdk(sys.argv[1] if len(sys.argv) == 2 else None)
crypto = host_libcrypto(sdk)
plist_units = 'plist bplist xplist jplist base64 bytearray hashtable ptrarray time64 jsmn common node node_list'.split()
units = [plist/'src'/(name + '.c') for name in plist_units]
units += [ux/(name + '.c') for name in ['crypto', 'pairing', 'srp', 'logger', 'http_request',
          'http_response', 'utils', 'llhttp/llhttp', 'llhttp/api', 'llhttp/http']]
with tempfile.TemporaryDirectory(prefix='flowcast-pin-') as folder:
    out = Path(folder) / 'test_pin'
    cmd = ['clang', '-std=gnu11', *host_dead_code_flags(), '-D_DARWIN_C_SOURCE', '-DHAVE_CONFIG_H',
           '-DPLIST_230', '-DNOHOLD', '-DSTANDALONE', '-DOPENSSL_API_COMPAT=0x10101000L',
           '-DFLOWCAST_TEST_SRP_CLIENT', '-I'+str(ROOT/'.deps/openssl-aarch64/include'),
           '-I'+str(plist/'src'), '-I'+str(plist/'include'), '-I'+str(ux), '-I'+str(ux/'llhttp'),
           str(ROOT/'tools/test_pin_protocol.c'), *map(str, units), str(crypto),
           '-Wl,-rpath,'+str(crypto.parent), '-o', str(out)]
    subprocess.run(cmd, check=True)
    subprocess.run([str(out)], check=True, timeout=10)
