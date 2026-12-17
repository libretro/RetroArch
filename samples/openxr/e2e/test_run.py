"""run.py's case selection and GL lanes, without a GPU.

python3 -m unittest discover -s samples/openxr/e2e -p 'test_*.py'
"""

import copy
import importlib.util
import os
import unittest

# Under another name: run.py imports the views harness's run module.
_spec = importlib.util.spec_from_file_location(
    'openxr_e2e_run', os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                   'run.py'))
run = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(run)


class GlLanes(unittest.TestCase):
    def setUp(self):
        self.before = copy.deepcopy(
            [{k: v for k, v in c.items() if k != 'check'} for c in run.CASES])
        self.gl_cases = run.gl_cases()

    def test_custom_selection(self):
        names = ['custom-' + k for k in ('offset', 'rotation', 'hidden',
                 'recenter', 'menu', 'tracked', 'repeat')]
        selected, error = run.select(names, False, False)
        self.assertIsNone(error)
        self.assertEqual([c['name'] for c in selected], names)
        for lane, driver, context in run.GL_LANES:
            wanted = [lane + '-' + n for n in names]
            selected, error = run.select(wanted, True, False)
            self.assertIsNone(error)
            self.assertEqual([c['name'] for c in selected], wanted)

    def test_names(self):
        names = [c['name'] for c in self.gl_cases]
        self.assertEqual(len(set(names)), len(names))
        for c in self.gl_cases:
            self.assertTrue(c['name'].startswith(c['lane'] + '-'))

    def test_lanes(self):
        lanes = {c['lane']: (c['driver'], c['context'])
                 for c in self.gl_cases}
        self.assertEqual(lanes, {'glcore-egl': ('glcore', 'wayland'),
                                 'glcore-glx': ('glcore', 'x'),
                                 'gl-egl': ('gl', 'egl_x'),
                                 'gl-glx': ('gl', 'x')})
        self.assertTrue(all(c['driver'] in ('glcore', 'gl')
                            for c in self.gl_cases))

    def test_hardware(self):
        old = run.GL_BASE['glcore']
        run.GL_BASE['glcore'] = ['3ds-stereo', 'hw-3ds-stereo']
        try:
            gl_cases = run.gl_cases()
        finally:
            run.GL_BASE['glcore'] = old
        hw = [c for c in gl_cases if c.get('gl_hardware')]
        self.assertTrue(hw)
        # A core context is glcore's; gl takes a compatibility one.
        self.assertTrue(all(
            c['options']['video_views_test_hw']
            == ('gl' if c['driver'] == 'glcore' else 'gl_compat')
            for c in hw))
        self.assertEqual(set(c['driver'] for c in hw), {'glcore', 'gl'})
        self.assertTrue(all(c.get('options', {}).get('video_views_test_hw',
                                                     'off') == 'off'
                            for c in gl_cases if not c.get('gl_hardware')))

    def test_vulkan_left_out(self):
        self.assertTrue(all('VK_INSTANCE_LAYERS' not in c.get('env', {})
                            for c in self.gl_cases))
        self.assertTrue(all('baseline' not in c for c in self.gl_cases))

    def test_cases_unchanged(self):
        after = [{k: v for k, v in c.items() if k != 'check'}
                 for c in run.CASES]
        self.assertEqual(after, self.before)
        self.assertTrue(all('driver' not in c for c in run.CASES))

    def test_checks_kept(self):
        by_name = {c['name']: c for c in run.CASES + run.GL_EXTRA}
        for c in self.gl_cases:
            name = c['name'][len(c['lane']) + 1:]
            base = by_name[name]
            self.assertIs(c['check'], run.GL_CHECKS[c['driver']].get(
                name, base['check']))
            self.assertEqual(c['steps'], base['steps'])

    def test_lane_skips(self):
        names = [c['name'] for c in self.gl_cases]
        self.assertIn('glcore-glx-focus', names)
        self.assertNotIn('glcore-egl-focus', names)

    def test_gl_window(self):
        # gl's window shows the packed frame whole.
        for c in self.gl_cases:
            self.assertEqual(c.get('top_px'),
                             (400, 240) if c['driver'] == 'gl' else None)
        self.assertEqual(run.Result('.').top_px, (800, 240))

    def test_reinit_grace(self):
        # A Wayland lane's window comes back later after a reinit.
        for c in self.gl_cases:
            self.assertEqual(c.get('reinit_grace'),
                             1.5 if c['context'] == 'wayland' else None)
        self.assertEqual(run.Result('.').reinit_grace, 0.5)

    def test_smoke_lane(self):
        egl = set(c['name'][len('gl-egl-'):] for c in self.gl_cases
                  if c['lane'] == 'gl-egl')
        glx = set(c['name'][len('gl-glx-'):] for c in self.gl_cases
                  if c['lane'] == 'gl-glx')
        self.assertEqual(glx, set(run.GL_ONLY['gl-glx']))
        self.assertTrue(glx < egl)

    def test_extra_cases_gl_only(self):
        names = {c['name'] for c in run.CASES}
        self.assertTrue(all(c['name'] not in names for c in run.GL_EXTRA))
        self.assertEqual(len(run.CASES), 238)

    def test_screens_lanes(self):
        # A hidden, a blank, a left-out tracked and a turned core's
        # UPRIGHT screen on each driver, once per GL driver.
        names = [c['name'] for c in self.gl_cases]
        for n in ('screens-hidden', 'screens-blank', 'tracked-screen-off',
                  'screens-upright-over'):
            self.assertIn(n, [c['name'] for c in run.CASES])
            for lane in ('glcore-egl', 'glcore-glx', 'gl-egl'):
                self.assertIn(lane + '-' + n, names)
            self.assertNotIn('gl-glx-' + n, names)

    def test_screens_image_lanes(self):
        # Image screens on vulkan and glcore; gl reads IMAGES 0.
        names = [c['name'] for c in self.gl_cases]
        for n in ('screens-image', 'screens-image-over', 'screens-image-null'):
            self.assertIn(n, [c['name'] for c in run.CASES])
            for lane in ('glcore-egl', 'glcore-glx'):
                self.assertIn(lane + '-' + n, names)
            for lane in ('gl-egl', 'gl-glx'):
                self.assertNotIn(lane + '-' + n, names)
        for lane, driver, context in run.GL_LANES:
            self.assertEqual(lane + '-screens-image-gl' in names,
                             driver == 'gl')

    def test_screens_shader_lanes(self):
        # A screen's None and Filter in the headset: vulkan and glcore.
        names = [c['name'] for c in self.gl_cases]
        for c in run.SCREEN_SHADER_CASES:
            for lane, driver, context in run.GL_LANES:
                self.assertEqual(lane + '-' + c['name'] in names,
                                 driver == 'glcore')

    def test_screens_image_shader_lanes(self):
        # An image screen through the preset in the headset: vulkan and
        # glcore.
        names = [c['name'] for c in self.gl_cases]
        for c in run.SCREEN_IMAGE_SHADER_CASES:
            self.assertIn(c, run.CASES)
            for lane, driver, context in run.GL_LANES:
                if driver == 'glcore':
                    self.assertIn(lane + '-' + c['name'], names)
                else:
                    self.assertNotIn(lane + '-' + c['name'], names)

    def test_screens_stack_lanes(self):
        names = [c['name'] for c in self.gl_cases]
        for c in run.SCREEN_STACK_CASES:
            self.assertIn(c, run.CASES)
            for lane, driver, context in run.GL_LANES:
                self.assertEqual(lane + '-' + c['name'] in names,
                                 driver == 'glcore')
        for lane, driver, context in run.GL_LANES:
            self.assertEqual(lane + '-screens-stack-gl' in names,
                             driver == 'gl')

    def test_edit_lanes(self):
        names = [c['name'] for c in self.gl_cases]
        for n in ('edit-grab', 'edit-reset', 'edit-menu-front',
                  'edit-follow', 'edit-no-map', 'edit-fallback'):
            self.assertIn('glcore-egl-' + n, names)
        for n in ('edit-grab', 'edit-reset', 'edit-outlines'):
            self.assertIn('glcore-egl-' + n, names)
            self.assertIn('gl-egl-' + n, names)
        self.assertIn('glcore-egl-edit-beam', names)
        self.assertIn('gl-egl-edit-beam', names)
        self.assertNotIn('glcore-glx-edit-beam', names)
        self.assertIn('laser-beam-always', [c['name'] for c in run.CASES])
        self.assertIn('gl-glx-edit-grab', names)
        self.assertIn('glcore-glx-edit-command', names)
        self.assertNotIn('glcore-glx-edit-reset', names)
        self.assertNotIn('gl-egl-edit-menu-front', names)
        self.assertNotIn('gl-egl-edit-menu-size', names)
        self.assertNotIn('glcore-egl-edit-tilt', names)
        self.assertIn('glcore-egl-edit-choose', names)
        self.assertIn('gl-egl-edit-choose', names)
        self.assertNotIn('glcore-glx-edit-choose', names)
        self.assertNotIn('glcore-egl-edit-handle-first', names)
        self.assertIn('glcore-egl-edit-snap', names)
        self.assertIn('gl-egl-edit-snap', names)
        self.assertIn('glcore-egl-edit-tag', names)
        self.assertIn('gl-egl-edit-tag', names)
        self.assertNotIn('glcore-glx-edit-tag', names)
        self.assertIn('glcore-egl-edit-tag-narrow', names)
        self.assertIn('gl-egl-edit-tag-narrow', names)
        self.assertIn('glcore-egl-edit-back', names)
        self.assertIn('gl-egl-edit-back', names)
        selected, error = run.select(['edit-grab', 'edit-pause'], False,
                                     False)
        self.assertIsNone(error)
        self.assertEqual([c['name'] for c in selected],
                         ['edit-grab', 'edit-pause'])


class Select(unittest.TestCase):
    def test_unknown_refused(self):
        cases, error = run.select(['3ds-stereo', 'no-such-case'], False,
                                  False)
        self.assertIsNone(cases)
        self.assertIn('no-such-case', error)
        cases, error = run.select(['3ds-stereo'], True, False)
        self.assertIsNone(cases)
        self.assertIn('3ds-stereo', error)

    def test_named(self):
        cases, error = run.select(['glcore-glx-3ds-stereo'], True, False)
        self.assertIsNone(error)
        self.assertEqual([c['name'] for c in cases],
                         ['glcore-glx-3ds-stereo'])
        cases, error = run.select([], False, False)
        self.assertEqual(len(cases), len(run.CASES))

    def test_gl_validate_refused(self):
        cases, error = run.select([], True, True)
        self.assertIsNone(cases)
        self.assertIn('Vulkan', error)


class Menu(unittest.TestCase):
    VIDEO = ('MENU Video\nPATH Main Menu > Settings > Video\n'
             '0\tOutput\t\n1\tThreading\t\n2\tHeadset\t\n'
             'SELECTED 1\nCOUNT 5\nMORE 3\n')
    REST = ('MENU Video\n3\tScaling\t\n4\tVertical Sync (VSync)\tON\n'
            'SELECTED 1\nCOUNT 5\n')

    def answers(self, replies):
        sent = []

        def query(cmd):
            sent.append(cmd)
            return replies.get(cmd, '')
        return sent, query

    def test_rows(self):
        self.assertEqual(run.menu_rows(self.VIDEO),
                         ('Video', [(0, 'Output'), (1, 'Threading'),
                                    (2, 'Headset')], 3))
        self.assertEqual(run.menu_rows(self.REST),
                         ('Video', [(3, 'Scaling'),
                                    (4, 'Vertical Sync (VSync)')], None))
        self.assertEqual(run.menu_rows('CLOSED\n'), ('', [], None))

    def test_row_by_label(self):
        sent, query = self.answers({'MENU show from 0': self.VIDEO,
                                    'MENU a 2': 'MENU Headset\n'})
        self.assertIsNone(run.menu_act('a Headset', query))
        self.assertEqual(sent, ['MENU show from 0', 'MENU a 2'])

    def test_row_on_a_later_page(self):
        sent, query = self.answers({'MENU show from 0': self.VIDEO,
                                    'MENU show from 3': self.REST,
                                    'MENU select 4': self.REST})
        self.assertIsNone(run.menu_act('select Vertical Sync (VSync)', query))
        self.assertEqual(sent, ['MENU show from 0', 'MENU show from 3',
                                'MENU select 4'])

    def test_no_such_row(self):
        sent, query = self.answers({'MENU show from 0': self.VIDEO,
                                    'MENU show from 3': self.REST})
        error = run.menu_act('a Headsets', query)
        for word in ('Headsets', 'Video', 'Output', 'Threading', 'Headset',
                     'Scaling', 'Vertical Sync (VSync)'):
            self.assertIn(repr(word), error)
        self.assertEqual(sent, ['MENU show from 0', 'MENU show from 3'])

    def test_no_label(self):
        sent, query = self.answers({'MENU b': 'MENU Main Menu\n'})
        self.assertIsNone(run.menu_act('b', query))
        self.assertEqual(sent, ['MENU b'])

    def test_refused(self):
        closed = 'MENU ERROR the menu is closed: MENU open opens it\n'
        sent, query = self.answers({'MENU b': closed,
                                    'MENU show from 0': 'CLOSED\n'})
        self.assertIn('the menu is closed', run.menu_act('b', query))
        self.assertIn('CLOSED', run.menu_act('a Settings', query))
        self.assertIn('no answer', run.menu_act('up', query))
        self.assertEqual(sent, ['MENU b', 'MENU show from 0', 'MENU up'])

    def test_first_of_two_rows(self):
        twice = ('MENU Input\n0\tPort 1\t...\n1\tBinds\t...\n'
                 '2\tBinds\t...\nSELECTED 0\nCOUNT 3\n')
        sent, query = self.answers({'MENU show from 0': twice,
                                    'MENU a 1': twice})
        self.assertIsNone(run.menu_act('a Binds', query))
        self.assertEqual(sent, ['MENU show from 0', 'MENU a 1'])

    def test_value_is_not_a_label(self):
        drivers = ('MENU Drivers\n0\tMenu\trgui\n1\trgui\tchecked\n'
                   'SELECTED 0\nCOUNT 2\n')
        self.assertEqual(run.menu_rows(drivers),
                         ('Drivers', [(0, 'Menu'), (1, 'rgui')], None))
        sent, query = self.answers({'MENU show from 0': drivers,
                                    'MENU a 1': drivers})
        self.assertIsNone(run.menu_act('a rgui', query))
        self.assertEqual(sent, ['MENU show from 0', 'MENU a 1'])

    def test_message_is_not_paging(self):
        self.assertEqual(
            run.menu_rows('MENU Quit\nMESSAGE MORE 7\n0\tQuit\t\n'
                          'SELECTED 0\nCOUNT 1\n'),
            ('Quit', [(0, 'Quit')], None))

    def test_lines_end_at_newline_only(self):
        self.assertEqual(
            run.menu_rows('MENU A\x0bB\n0\tUp\x1cDown\tC\u2028D\n'
                          '1\tLast\t\nSELECTED 0\nCOUNT 2\n'),
            ('A\x0bB', [(0, 'Up\x1cDown'), (1, 'Last')], None))


class Capture(unittest.TestCase):
    class Res:
        def __init__(self, events):
            self.events = events

    def test_failed_read(self):
        res = self.Res([{'ev': 'capture_failed', 'sc': 3, 'status': 36054,
                         'error': 0}])
        self.assertTrue(run.capture_errors(res, {}))

    def test_binding(self):
        res = self.Res([{'ev': 'session', 'graphics': 'egl'}])
        self.assertTrue(run.capture_errors(
            res, {'lane': 'glcore-glx', 'context': 'x'}))
        self.assertFalse(run.capture_errors(
            res, {'lane': 'glcore-egl', 'context': 'wayland'}))
        self.assertFalse(run.capture_errors(res, {}))


if __name__ == '__main__':
    unittest.main()
