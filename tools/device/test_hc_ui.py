from subprocess import CompletedProcess
import unittest
from unittest.mock import patch

from hc_ui import center, find, main


class LayoutTest(unittest.TestCase):
    def test_current_harmony_tree_and_bounds(self):
        tree = {'attributes': {'text': '页'}, 'children': [
            {'attributes': {'text': '设置', 'bounds': '[10,20][50,80]'}, 'children': [
                {'attributes': {'type': 'Image'}, 'children': []}]}]}
        matches = find(tree, text='设置')
        self.assertEqual(len(matches), 1)
        self.assertEqual(center(matches[0]), (30, 50))

    def test_flat_nodes_with_numeric_bounds(self):
        nodes = [{'text': '停止', 'bounds': {'left': 5, 'right': 11, 'top': 9, 'bottom': 21}}]
        self.assertEqual(center(find(nodes, text='停止')[0]), (8, 15))

    def test_invisible_bounds_do_not_produce_a_click(self):
        for bounds in ('[0,0][0,0]', '[20,20][5,4]', '[-100,2][-40,20]', {}):
            with self.subTest(bounds=bounds), patch('hc_ui.run', return_value=CompletedProcess(
                    [], 0, 'phone\n', '')) as run, patch('hc_ui.dump_layout',
                    return_value=[{'type': 'Button', 'text': '设置', 'bounds': bounds}]):
                with self.assertRaisesRegex(SystemExit, 'bounds'):
                    main(['tap', '--serial', 'phone', '--hdc', 'hdc', '--text', '设置'])
                self.assertEqual(run.call_count, 1)

    def test_disconnected_or_wrong_serial_does_not_attempt_device_commands(self):
        for targets in ('[Empty]\n', 'another-device\n'):
            with self.subTest(targets=targets), patch('hc_ui.run', return_value=CompletedProcess(
                    [], 0, targets, '')) as run:
                with self.assertRaisesRegex(SystemExit, 'HDC target'):
                    main(['dump', '--serial', 'phone', '--hdc', 'hdc'])
                self.assertEqual(run.call_count, 1)

    def test_failed_device_click_is_reported(self):
        targets = CompletedProcess([], 0, 'phone\n', '')
        tree = [{'text': '设置', 'bounds': '[5,10][25,30]'}]
        for failure in (CompletedProcess([], 2, '', 'disconnected'),
                        CompletedProcess([], 0, '[Fail] input unavailable', '')):
            with self.subTest(failure=failure), patch('hc_ui.dump_layout', return_value=tree), \
                    patch('hc_ui.run', side_effect=[targets, failure]):
                with self.assertRaisesRegex(SystemExit, 'click failed'):
                    main(['tap', '--serial', 'phone', '--hdc', 'hdc', '--text', '设置'])

    def test_negative_index_does_not_tap_the_last_toggle(self):
        with patch('hc_ui.run', return_value=CompletedProcess([], 0, 'phone\n', '')) as run, \
                patch('hc_ui.dump_layout', return_value=[{'type': 'Toggle', 'bounds': '[0,0][4,4]'}]):
            with self.assertRaisesRegex(SystemExit, 'index out of range'):
                main(['tap-toggle', '--serial', 'phone', '--hdc', 'hdc', '--index', '-1'])
            self.assertEqual(run.call_count, 1)


if __name__ == '__main__':
    unittest.main()
