"""Check the app identity and actool plist merging without Apple SDKs."""
import plistlib
import tempfile
import unittest
from pathlib import Path
from merge_icon_plist import merge

IOS = Path(__file__).resolve().parent


class AppResourcesTest(unittest.TestCase):
    def test_app_identity(self):
        app = plistlib.loads((IOS / 'Info.plist').read_bytes())
        self.assertEqual(app['CFBundleDisplayName'], 'MCXONE')
        self.assertEqual(app['CFBundleName'], 'MCXONE')
        self.assertEqual(app['CFBundleExecutable'], 'MCXONE')
        self.assertEqual(app['CFBundleIdentifier'], 'com.devz.mcxone')
        self.assertEqual(app['CFBundleVersion'], '3')

    def test_merge_keeps_application_configuration(self):
        app = plistlib.loads((IOS / 'Info.plist').read_bytes())
        icons = {key: {'CFBundlePrimaryIcon': {'CFBundleIconName': 'AppIcon'}}
                 for key in ('CFBundleIcons', 'CFBundleIcons~ipad')}
        with tempfile.TemporaryDirectory() as temp:
            destination, partial = Path(temp) / 'Info.plist', Path(temp) / 'icons.plist'
            destination.write_bytes(plistlib.dumps(app))
            partial.write_bytes(plistlib.dumps(icons))
            merge(destination, partial)
            merged = plistlib.loads(destination.read_bytes())
            self.assertEqual(merged, app | icons)
            self.assertTrue(merged['UIRequiresFullScreen'])
            self.assertTrue(merged['UIStatusBarHidden'])
            partial.write_bytes(plistlib.dumps({}))
            before = destination.read_bytes()
            with self.assertRaises(ValueError):
                merge(destination, partial)
            self.assertEqual(destination.read_bytes(), before)


if __name__ == '__main__':
    unittest.main()
