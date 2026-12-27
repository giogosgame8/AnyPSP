import sys
from pathlib import Path
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
from music_browser_report import analyze, markdown


class MusicBrowserReportTest(unittest.TestCase):
    def test_links_only_matching_library_and_nid(self):
        rows = analyze('''
[MOD_LOAD] name=music_browser
[IMPORT_LIB] mod=music_browser lib=sceAudio
[NID] sceAudio::0x12345678
[EXPORT_LIB] mod=music_browser lib=music_browser
[EXP_NID] music_browser::0xABCDEF01
[EXP_OFFSET] mod=music_browser lib=music_browser nid=0xABCDEF01 offset=0x00001234
[MOD_LOAD] name=music_player
[IMPORT_LIB] mod=music_player lib=music_browser
[NID] music_browser::0xABCDEF01
[IMPORT_LIB] mod=music_player lib=other
[NID] other::0xABCDEF01
'''.splitlines())
        self.assertEqual(len(rows), 2)
        browser = next(r for r in rows if r['library'] == 'music_browser')
        self.assertEqual(browser['importers'], ['music_player'])
        self.assertEqual(browser['exporters'], ['music_browser'])
        self.assertEqual(browser['text_offsets'], {'music_browser': '00001234'})
        self.assertIn('0x00001234', markdown(rows))

    def test_old_traces_and_unobserved_exports(self):
        rows = analyze(['[IMPORT_LIB] mod=music_browser.prx lib=music_browser',
                        '[NID] music_browser::0x00000001',
                        '[NID] wrong_library::0x00000002'])
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]['exporters'], [])
        self.assertEqual(rows[0]['text_offsets'], {})


if __name__ == '__main__':
    unittest.main()
