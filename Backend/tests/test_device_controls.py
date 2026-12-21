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

    def test_pause_survives_polling_and_resumes_from_frozen_time(self):
        self.start()
        running_rev = self.device().json['rev']
        paused = self.client.post('/api/device/timer/pause',
                                  json={'session_id': 'session-a', 'paused': True}, headers=self.headers)
        self.assertEqual(paused.status_code, 200)
        frozen = self.device(running_rev).json
        self.assertTrue(frozen['timer']['paused'])
        self.assertIsNone(frozen['timer']['ends_at'])
        self.assertGreater(frozen['timer']['remaining_ms'], 58000)
        self.client.post('/api/robot/timer', json={'remaining': 1, 'total': 60,
                         'session_id': 'session-a', 'action': 'sync'})
        self.assertEqual(self.device().json['timer']['remaining_ms'], frozen['timer']['remaining_ms'])
        with patch.object(config, 'AUTH_PASSWORD_HASH', 'configured-password-hash'):
            self.assertEqual(self.client.post('/api/robot/timer/pause', json={}).status_code, 401)
            self.assertEqual(self.client.post('/api/device/timer/pause', json={}).status_code, 401)
            self.assertEqual(self.client.post('/api/device/timer/pause',
                               json={'session_id': 'session-a', 'paused': False},
                               headers=self.headers).status_code, 200)
        resumed = self.device(frozen['rev']).json['timer']
        self.assertFalse(resumed['paused'])
        self.assertGreater(resumed['remaining_ms'], frozen['timer']['remaining_ms'] - 1000)

    def test_stopping_while_paused_reports_elapsed_work_and_never_resumes(self):
        self.start()
        self.client.post('/api/device/timer/pause', json={'session_id': 'session-a', 'paused': True},
                         headers=self.headers)
        remaining = self.device().json['timer']['remaining_ms']
        self.client.post('/api/device/timer/stop', json={'session_id': 'session-a'}, headers=self.headers)
        self.client.post('/api/device/timer/pause', json={'session_id': 'session-a', 'paused': False},
                         headers=self.headers)
        stopped = self.device().json['timer']
        self.assertFalse(stopped['active'])
        self.assertAlmostEqual(stopped['remaining_at_stop'], remaining / 1000, places=2)
        self.start('new-session')
        self.client.post('/api/device/timer/pause', json={'session_id': 'session-a', 'paused': True},
                         headers=self.headers)
        self.assertFalse(self.device().json['timer']['paused'])

    def test_sync_requires_consent_before_queuing_a_recording(self):
        recording = {'filename': 'lecture_example.wav', 'lecture_date': '2026-12-20'}
        with patch.object(app.jobs, 'ensure_worker_running'):
            self.assertEqual(self.client.post('/api/sync', json=recording).status_code, 400)
            self.assertEqual(db.list_jobs(), [])
            response = self.client.post('/api/sync', json={**recording, 'consent': True})
            self.assertEqual(response.status_code, 202)
            self.assertEqual(len(db.list_jobs()), 1)

    def test_empty_readings_do_not_displace_earlier_lesson_notes(self):
        job = db.enqueue_transcription("lesson.wav", "2026-10-10")
        db.save_lecture_notes(job, summary="Density is mass divided by volume.")
        for number in range(51):
            trial = db.enqueue_transcription(f"trial_{number}.wav", "2026-12-15")
            db.save_lecture_notes(trial, insufficient_content=True)
        notes = self.client.get("/api/lectures/notes?content=1").json
        self.assertEqual([note["job_id"] for note in notes], [job])
        self.assertEqual(len(db.list_lecture_notes()), 50)

    def test_lesson_notes_have_their_own_page(self):
        sync = self.client.get('/lecture-sync').text
        self.assertIn('href="/notes"', sync)
        self.assertIn('send this recording to Groq for processing', sync)
        self.assertNotIn('How AI processes a recording', sync)
        self.assertNotIn('id="notes-list"', sync)
        notes = self.client.get('/notes')
        self.assertEqual(notes.status_code, 200)
        self.assertIn('id="notes-list"', notes.text)

    def test_cleanup_removes_only_the_requested_note_once(self):
        target = db.enqueue_transcription("lecture_01.wav", "2026-10-10")
        other = db.enqueue_transcription("lecture_02.wav", "2026-10-10")
        later = db.enqueue_transcription("lecture_01.wav", "2026-10-11")
        for job_id, filename, date in [(target, "lecture_01.wav", "2026-10-10"),
                                       (other, "lecture_02.wav", "2026-10-10"),
                                       (later, "lecture_01.wav", "2026-10-11")]:
            db.save_lecture_notes(job_id, filename, date, summary="Lesson notes")
        # Simulate a database from before this release.
        conn = db.get_connection()
        conn.execute("DELETE FROM data_migrations WHERE name = ?", ("remove_october_10_practice_note",))
        db._apply_migrations(conn)
        self.assertIsNone(db.get_lecture_notes(target))
        self.assertIsNotNone(db.get_lecture_notes(other))
        self.assertIsNotNone(db.get_lecture_notes(later))
        self.assertIn(target, [job["id"] for job in db.list_jobs()])
        # A future re-sync must not be deleted again on restart.
        db.save_lecture_notes(target, "lecture_01.wav", "2026-10-10", summary="New notes")
        db._apply_migrations(conn)
        self.assertIsNotNone(db.get_lecture_notes(target))
        conn.close()

    def test_removed_copy_is_absent_from_web_pages(self):
        self.assertNotIn("Worth knowing:", self.client.get('/progress').text)
        inside = self.client.get('/inside').text
        self.assertIn('microSD card', inside)
        self.assertNotIn('>Speaker<', inside)
        self.assertNotIn('speaker grille', inside)
        with self.client.get('/static/js/exploded.js') as response:
            self.assertEqual(response.status_code, 200)
            model = response.text
        self.assertNotIn("key: 'speaker'", model)
        self.assertNotIn("spec.shape === 'speaker'", model)
        self.assertIn("key: 'board'", model)
        self.assertIn("key: 'battery'", model)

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
