"""Merge actool's icon metadata into the bundled application plist."""
import plistlib
import sys
from pathlib import Path


def merge(app_path, icon_path):
    app_path = Path(app_path)
    with app_path.open('rb') as source:
        app = plistlib.load(source)
    with Path(icon_path).open('rb') as source:
        icons = plistlib.load(source)
    if 'CFBundleIcons' not in icons or 'CFBundleIcons~ipad' not in icons:
        raise ValueError('actool did not produce both iPhone and iPad icon metadata')
    app.update(icons)
    with app_path.open('wb') as destination:
        plistlib.dump(app, destination, sort_keys=False)


if __name__ == '__main__':
    merge(*sys.argv[1:])
