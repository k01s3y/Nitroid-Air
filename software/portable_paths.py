"""Use GCC prefix maps so diagnostic strings don't disclose local paths."""
from pathlib import Path
import os


def prefix_flags(project):
    flags = []
    for folder, alias in ((Path.home(), 'user'), (Path(project).resolve(), 'nitroid-air')):
        variants = [str(folder)]
        if os.name == 'nt':
            variants.extend([str(folder)[0].swapcase() + str(folder)[1:], folder.as_posix()])
        for path in dict.fromkeys(variants):
            flags.append('"-ffile-prefix-map=' + path + '=' + alias + '"')
    return ' '.join(flags)


if __name__ == '__main__':
    print(prefix_flags(Path(__file__).resolve().parents[2]))
