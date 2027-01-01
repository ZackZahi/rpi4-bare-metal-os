#!/usr/bin/env python3
# copy_runtime.py - Copies the part of vim's own files that runtime.txt asks for
#
#   copy_runtime.py RUNTIME LIST DESTINATION

import glob
import os
import shutil
import sys

runtime, list_file, destination = sys.argv[1:]


def find(pattern):
    found = []
    for path in glob.glob(os.path.join(runtime, pattern)):
        if os.path.isdir(path):
            for folder, _, names in os.walk(path):
                found += [os.path.join(folder, name) for name in names]
        else:
            found.append(path)
    return {os.path.relpath(path, runtime) for path in found}


chosen = set()
with open(list_file) as lines:
    for line in lines:
        line = line.strip()
        if not line or line[0] == '#':
            continue
        if line[0] == '+':
            for language in line[1:].split():
                files = set()
                for folder in ('syntax', 'ftplugin', 'indent'):
                    files |= find(f'{folder}/{language}.vim')
                if not files:
                    sys.exit(f'{list_file}: vim has no files for {language}')
                chosen |= files
            continue
        leave_out = line[0] == '!'
        files = find(line.lstrip('!'))
        if not files:
            sys.exit(f'{list_file}: vim has no {line.lstrip("!")}')
        chosen = chosen - files if leave_out else chosen | files

shutil.rmtree(destination, ignore_errors=True)
for name in sorted(chosen):
    target = os.path.join(destination, name)
    os.makedirs(os.path.dirname(target), exist_ok=True)
    if name == 'doc/tags':
        # Without the ones that lead to a file that isn't there
        with open(os.path.join(runtime, name), encoding='utf-8') as tags, \
                open(target, 'w', encoding='utf-8', newline='\n') as out:
            out.writelines(tag for tag in tags if 'doc/' + tag.split('\t')[1] in chosen)
        shutil.copystat(os.path.join(runtime, name), target)
    else:
        shutil.copy2(os.path.join(runtime, name), target)
