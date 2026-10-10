"""Regression tests use an isolated SQLite database, never the live account."""
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

for name in ('TURSO_DATABASE_URL', 'TURSO_AUTH_TOKEN', 'AUTH_PASSWORD_HASH', 'GROQ_API_KEY'):
    os.environ[name] = ''
os.environ.update(WORKER_ENABLED='0', ROBOT_DIRECT_STATUS='0', COOKIE_SECURE='0',
                  SECRET_KEY='test-only', DEVICE_SECRET='test-device', TRANSCRIBER='groq')
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import app
import db
import config

class DeviceControlsTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.path = Path(self.temp.name) / 'test.db'
        original = db.get_connection
        self.connection = patch.object(db, 'get_connection', lambda *a, **k: original(self.path))
        self.connection.start()
        self.client = app.app.test_client()
        self.headers = {'Authorization': 'Bearer test-device'}

    def tearDown(self):
        self.connection.stop()
        self.temp.cleanup()

    def start(self, session='session-a'):
        r = self.client.post('/api/robot/timer', json={'remaining': 60, 'total': 60,
                    'session_id': session, 'action': 'start'})
        self.assertEqual(r.status_code, 200)
        self.assertTrue(r.json['ok'])
        self.assertTrue(r.json['timer']['active'])
        return r.json

    def device(self, since=None):
        return self.client.get('/api/device/state' + (f'?since={since}' if since is not None else ''), headers=self.headers)

    def test_cloud_stop_without_direct_robot_and_conditional_poll(self):
        with patch.object(app.robot, 'push_timer', side_effect=AssertionError('no LAN calls')), patch.object(app.robot, 'stop_timer', side_effect=AssertionError('no LAN calls')):
            self.start()
            rev = self.device().json['rev']
            self.assertEqual(self.device(rev).status_code, 304)
            self.assertTrue(self.client.post('/api/robot/timer/stop', json={}).json['ok'])
            stopped = self.device(rev)
            self.assertEqual(stopped.status_code, 200)
            self.assertFalse(stopped.json['timer']['active'])

    def test_late_resync_cannot_resurrect_stop(self):
        self.start()
        self.client.post('/api/robot/timer/stop', json={'session_id': 'session-a'})
        r = self.client.post('/api/robot/timer', json={'remaining': 59, 'total': 60,
                          'session_id': 'session-a', 'action': 'sync'})
        self.assertFalse(r.json['timer']['active'])
        self.assertFalse(self.device().json['timer']['active'])

    def test_old_stop_and_correction_cannot_overwrite_new_session(self):
        self.start('old'); self.start('new')
        self.client.post('/api/device/timer/stop', json={'session_id':'old'}, headers=self.headers)
        self.client.post('/api/robot/timer', json={'remaining': 1, 'total': 60, 'session_id':'old', 'action':'sync'})
        timer = self.device().json['timer']
        self.assertEqual(timer['session_id'], 'new')
        self.assertGreater(timer['remaining'], 55)
        self.client.post('/api/device/timer/stop', json={'session_id':'new'}, headers=self.headers)
        self.assertFalse(self.client.get('/api/robot/timer').json['timer']['active'])

    def test_device_endpoints_require_device_token_even_on_localhost(self):
        self.assertEqual(self.client.get('/api/device/state').status_code, 401)
        self.assertEqual(self.client.get('/api/device/planner').status_code, 401)
        self.assertEqual(self.client.post('/api/device/timer/stop', json={'session_id':'x'}).status_code, 401)

    def test_device_sync_works_when_browser_login_is_required(self):
        self.start()
        with patch.object(config, 'AUTH_PASSWORD_HASH', 'configured-password-hash'):
            self.assertEqual(self.client.get('/api/tasks').status_code, 401)
            self.assertEqual(self.device().status_code, 200)
            self.assertEqual(self.client.get('/api/device/planner', headers=self.headers).status_code, 200)
            self.assertEqual(self.client.get('/api/device/planner').status_code, 401)
            stopped = self.client.post('/api/device/timer/stop', json={'session_id':'session-a'}, headers=self.headers)
            self.assertEqual(stopped.status_code, 200)
            self.assertFalse(self.device().json['timer']['active'])

    def test_planner_contains_all_pending_reminders_and_exams(self):
        for i in range(17):
            db.insert_manual_task('Physics', f'Worksheet {i}', '2099-11-10')
        done = db.insert_manual_task('Chemistry', 'Already submitted', '2099-11-10')
        db.mark_done(done)
        title = 'বাংলা "poetry" \\ revision'
        exam = db.insert_exam('Bangla', title, '2099-11-09', 'Full notes')
        db.insert_exam('Math', 'Past exam', '2000-01-01')
        items = self.client.get('/api/device/planner', headers=self.headers).json['items']
        self.assertEqual(len(items), 19)
        self.assertEqual(items[1]['title'], title)
        self.assertEqual(items[1]['notes'], 'Full notes')
        db.delete_exam(exam)
        self.assertEqual(len(self.client.get('/api/device/planner', headers=self.headers).json['items']), 18)

    def test_invalid_timer_does_not_change_state(self):
        self.start()
        for body in ({'remaining':61,'total':60}, {'remaining':1,'total':10801}, {'remaining':1,'total':1,'session_id':{}}):
            self.assertEqual(self.client.post('/api/robot/timer', json=body).status_code, 400)
        self.assertTrue(self.device().json['timer']['active'])

    def test_two_open_browsers_log_a_shared_focus_block_only_once(self):
        payload = dict(started_at='2026-10-09T10:00:00Z', ended_at='2026-10-09T10:01:00Z',
                       planned_minutes=25, actual_seconds=60, completed=False,
                       timer_session_id='shared-session')
        first = self.client.post('/api/focus-sessions', json=payload)
        second = self.client.post('/api/focus-sessions', json=payload)
        self.assertEqual(first.json['id'], second.json['id'])
        self.assertEqual(len(self.client.get('/api/focus-sessions').json), 1)

    def test_login_text_and_removed_about_page(self):
        self.assertEqual(self.client.get('/about').status_code, 404)
        html = self.client.get('/login').text
        self.assertIn('color:#fff', html)
        self.assertIn('Show password', html)
        self.assertNotIn('href="/about"', self.client.get('/').text)

if __name__ == '__main__':
    unittest.main()
