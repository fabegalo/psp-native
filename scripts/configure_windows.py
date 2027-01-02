"""Configure a Windows Ninja build with the same verified LLVM used to prepare games."""
import os
from pathlib import Path
import subprocess
import sys

import psp


def main():
    if os.name != 'nt':
        raise SystemExit('Use the native CMake toolchain on Linux and macOS.')
    options = psp.compiler_args()
    compiler = Path(next(arg.split('=', 1)[1] for arg in options if arg.startswith('-DCMAKE_CXX_COMPILER=')))
    version = psp.llvm_pin()['version']
    banner = subprocess.check_output([compiler, '--version'], text=True)
    if not banner.startswith(f'clang version {version} '):
        raise SystemExit(f'Expected LLVM {version} at {compiler}')
    subprocess.run([psp.ensure_cmake(), *sys.argv[1:], f'-DCMAKE_C_COMPILER={compiler.as_posix()}', *options], check=True)


if __name__ == '__main__':
    main()
