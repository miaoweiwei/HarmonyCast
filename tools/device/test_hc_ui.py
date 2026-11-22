import unittest
from hc_ui import center, find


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


if __name__ == '__main__':
    unittest.main()
