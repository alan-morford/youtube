"""Generates the EGL/GLES table fillers from Cobalt's own starboard/egl.h and
starboard/gles.h, so every member of SbEglInterface / SbGlesInterface is
assigned by name and type-checked against the headers libcobalt.so was built
with.

usage: gen_gl_tables.py <starboard dir> <out dir>
Writes egl_members.inc and gles_members.inc: one X(name) line per member,
in header order.
"""
import pathlib
import re
import sys


def members(header, struct):
  text = pathlib.Path(header).read_text()
  text = re.sub(r'//[^\n]*', '', text)
  m = re.search(r'typedef struct %s \{(.*?)\} %s;' % (struct, struct), text, re.S)
  if not m:
    sys.exit('struct %s not found in %s' % (struct, header))
  return re.findall(r'\(\*\s*(\w+)\s*\)\s*\(', m.group(1))


def main():
  sb, out = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
  out.mkdir(parents=True, exist_ok=True)
  for header, struct, name in (('egl.h', 'SbEglInterface', 'egl_members.inc'),
                               ('gles.h', 'SbGlesInterface', 'gles_members.inc')):
    names = members(sb / header, struct)
    (out / name).write_text(''.join('X(%s)\n' % n for n in names))
    print('%s: %d members' % (name, len(names)))


if __name__ == '__main__':
  main()
