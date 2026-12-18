#!/usr/bin/env python3
# Copyright 2026 Philip Meulengracht
# SPDX-License-Identifier: MIT

"""Generate a COFF module definition (.def) file for gallium_dri on Vali.

Reads the global export patterns from the configured linker version script
(dri.sym), inspects the defined external symbols of the given static archives
with llvm-nm, and writes an EXPORTS list containing every matching symbol
except excluded patterns (such as TLS variables that cannot be imported across
Vali DLLs).
"""

import argparse
import fnmatch
from pathlib import Path
import shutil
import subprocess
import sys


def parse_version_script_globals(sym_path: Path) -> list[str]:
    """Return the glob patterns listed in the global section of a version script."""
    patterns: list[str] = []
    in_global = False
    for raw_line in sym_path.read_text(encoding='utf-8').splitlines():
        line = raw_line.split('#', 1)[0].strip()
        if not line:
            continue
        if line.startswith('global:'):
            in_global = True
            line = line[len('global:'):].strip()
            if not line:
                continue
        elif line.startswith('local:'):
            in_global = False
            continue
        if not in_global:
            continue
        if line in {'{', '}', '};'}:
            continue
        for entry in line.split(';'):
            token = entry.strip()
            if token and token not in {'{', '}'}:
                patterns.append(token)
    return patterns


def resolve_nm_tool(nm_arg: str | None, compiler_arg: str | None) -> str:
    """Locate llvm-nm next to the cross-compiler, or fall back to nm on PATH."""
    if nm_arg:
        return nm_arg
    if compiler_arg:
        compiler_dir = Path(compiler_arg).resolve().parent
        for candidate in ('llvm-nm', 'nm'):
            tool = compiler_dir / candidate
            if tool.is_file():
                return str(tool)
    for candidate in ('llvm-nm', 'nm'):
        found = shutil.which(candidate)
        if found:
            return found
    raise SystemExit('gen_gallium_def.py: could not locate llvm-nm or nm')


def collect_defined_symbols(nm_tool: str, archives: list[Path], cpu_family: str) -> set[str]:
    """Return external defined symbol names from one or more static archives."""
    symbols: set[str] = set()
    strip_leading_underscore = cpu_family == 'x86'
    for archive in archives:
        result = subprocess.run(
            [nm_tool, '--defined-only', '--extern-only', '--format=posix', str(archive)],
            capture_output=True,
            text=True,
        )
        if result.returncode != 0:
            raise SystemExit(
                f'gen_gallium_def.py: {nm_tool} failed on {archive}: {result.stderr.strip()}'
            )
        for line in result.stdout.splitlines():
            parts = line.split()
            if len(parts) < 2:
                continue
            name, sym_type = parts[0], parts[1]
            # Archive member headers end with ':' (e.g. "dri_util.c.o:").
            if name.endswith(':'):
                continue
            # Keep only defined external symbols (uppercase POSIX nm type codes).
            if not sym_type.isupper():
                continue
            if strip_leading_underscore and name.startswith('_'):
                name = name[1:]
            symbols.add(name)
    return symbols


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sym', type=Path, required=True, help='Configured dri.sym version script')
    parser.add_argument('--output', type=Path, required=True, help='Output .def file path')
    parser.add_argument('--nm', default=None, help='Explicit path to llvm-nm/nm')
    parser.add_argument('--compiler', default=None, help='Cross-compiler path used to locate sibling llvm-nm')
    parser.add_argument('--cpu-family', default='', help='Meson host_machine.cpu_family()')
    parser.add_argument('--extra', action='append', default=[], help='Additional symbol or glob to export')
    parser.add_argument('--exclude', action='append', default=[], help='Symbol or glob to exclude')
    parser.add_argument('--require', action='append', default=[], help='Symbol that must be present in output')
    parser.add_argument('archives', nargs='+', type=Path, help='Static archives to scan for defined symbols')
    args = parser.parse_args()

    patterns = parse_version_script_globals(args.sym) + args.extra
    if not patterns:
        raise SystemExit(f'gen_gallium_def.py: no global patterns found in {args.sym}')

    nm_tool = resolve_nm_tool(args.nm, args.compiler)
    defined = collect_defined_symbols(nm_tool, args.archives, args.cpu_family)

    exported = sorted(
        sym for sym in defined
        if any(fnmatch.fnmatchcase(sym, pat) for pat in patterns)
        and not any(fnmatch.fnmatchcase(sym, pat) for pat in args.exclude)
    )

    if not exported:
        raise SystemExit('gen_gallium_def.py: matched zero symbols from input archives')

    missing = [sym for sym in args.require if sym not in exported]
    if missing:
        raise SystemExit(
            'gen_gallium_def.py: required exports missing from archives: ' + ', '.join(missing)
        )

    lines = ['EXPORTS'] + [f'\t{sym}' for sym in exported]
    args.output.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    return 0


if __name__ == '__main__':
    sys.exit(main())
