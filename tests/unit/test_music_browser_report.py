import sys
import json
from pathlib import Path
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
from music_browser_report import analyze, markdown
from music_browser_nid_lookup import DATA, lookup
from import_music_browser_nids import build_map, catalog_lines


class MusicBrowserReportTest(unittest.TestCase):
    def test_firmware_lookup_and_catalog(self):
        data = json.loads(DATA.read_text(encoding='utf-8'))
        self.assertEqual(lookup(data, '0x03816c9f', '6.60')['candidate_nid'], 'DD16C14D')
        with self.assertRaises(ValueError):
            lookup(data, '03816C9F', '6.61')
        with self.assertRaises(ValueError):
            lookup(data, 'not-a-nid')
        catalog = (DATA.parents[2] / 'core/libs/prx/scePsplibdoc/sce_psplibdoc.cpp').read_text(encoding='utf-8')
        for line in catalog_lines(data).splitlines()[1:]:
            self.assertIn(line.strip(), catalog)
        self.assertEqual(len(data['families']), 25)
        self.assertEqual(sum('6.60' in f['versions'] for f in data['families']), 23)

    def test_importer_rejects_ambiguous_pairs(self):
        events = [['music_browser.prx', 'music_browser', '1.00', '2.00', 'OLD', '11111111'],
                  ['music_browser.prx', 'music_browser', '1.00', '2.00', 'OLD', '22222222']]
        pairs = [['music_browser_11111111', 'music_browser_22222222']]
        with self.assertRaises(ValueError):
            build_map(events, pairs)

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

    def test_browser_module_name_in_capture(self):
        rows = analyze(['[MOD_LOAD] name=music_browser_module',
                        '[IMPORT_LIB] mod=music_browser_module lib=sceAudio',
                        '[NID] sceAudio::0x12345678'])
        self.assertEqual(rows[0]['importers'], ['music_browser_module'])


if __name__ == '__main__':
    unittest.main()
