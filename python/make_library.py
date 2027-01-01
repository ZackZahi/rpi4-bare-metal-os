#!/usr/bin/env python3
"""Puts Python's standard library in one zip file, compiled.

It is thousands of files otherwise, and the OS keeps all of /usr in RAM. Python can read its library
from a zip file without unpacking it.

  make_library.py compile LIB FOLDER NAME   Compile what is in LIB. NAME: what the zip file will be
                                            called on the OS, for error messages. This has to run
                                            in the same version of Python, and only uses modules
                                            that _bootstrap_python has (see python.mk).
  make_library.py zip FOLDER FILE           Any version can do this
"""

import os
import sys

# These can't work on this OS, or make no sense there
LEAVE_OUT = {
    "test", "__pycache__", "idlelib", "tkinter", "turtledemo", "turtle.py",     # No windows
    "ensurepip", "venv", "site-packages",                                       # No network for pip
    "ctypes", "curses", "sqlite3",                                              # Their C library isn't there
    "__phello__", "__hello__.py", "_ios_support.py", "_android_support.py", "_apple_support.py",
    "_osx_support.py", "_aix_support.py",
}


def find(folder, leave_out=()):
    """All the files below a folder, as paths that start there, in a fixed order"""
    for name in sorted(os.listdir(folder)):
        path = os.path.join(folder, name)
        if name in leave_out:
            continue
        if os.path.isdir(path):
            for inside in find(path, {"__pycache__"}):
                yield name + "/" + inside
        else:
            yield name


def compile_library(source, target, zip_name):
    import _imp
    from importlib._bootstrap_external import _code_to_hash_pyc

    count = 0
    for name in find(source, LEAVE_OUT):
        with open(os.path.join(source, name), "rb") as file:
            data = file.read()
        if name.endswith(".py"):
            code = compile(data, zip_name + "/" + name, "exec", dont_inherit=True, optimize=0)
            # "Unchecked": Python doesn't look for the source to see if it has changed
            source_hash = _imp.source_hash(_imp.pyc_magic_number_token, data)
            data = _code_to_hash_pyc(code, source_hash, checked=False)
            name += "c"
            count += 1
        path = os.path.join(target, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as file:
            file.write(data)
    print("python: compiled", count, "files of the standard library")


def make_zip(source, target):
    import zipfile

    with zipfile.ZipFile(target + ".part", "w", zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for name in find(source):
            # Always the same date, so that the same files give the same zip file
            info = zipfile.ZipInfo(name, (2026, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            with open(os.path.join(source, name), "rb") as file:
                archive.writestr(info, file.read())
    os.replace(target + ".part", target)


if sys.argv[1] == "compile":
    compile_library(*sys.argv[2:])
else:
    make_zip(*sys.argv[2:])
