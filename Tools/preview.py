#!/usr/bin/env python3
"""Local sample-data preview. Never connects to Turso or a physical robot."""
import os
import sys
import tempfile
from pathlib import Path
for key in ('TURSO_DATABASE_URL', 'TURSO_AUTH_TOKEN', 'AUTH_PASSWORD_HASH', 'GROQ_API_KEY'):
    os.environ[key] = ''
os.environ.update(SECRET_KEY='local-preview-only', DEVICE_SECRET='local-preview-device',
                  WORKER_ENABLED='0', ROBOT_DIRECT_STATUS='0', COOKIE_SECURE='0',
                  TRUSTED_PROXY='0', DEMO_MODE='1', TRANSCRIBER='groq')
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'Backend'))
import db
preview_data = tempfile.TemporaryDirectory(prefix='studybot-preview-')
preview_db = Path(preview_data.name) / 'preview.db'
db.DB_PATH = preview_db
original_connection = db.get_connection
db.get_connection = lambda *args, **kwargs: original_connection(preview_db)
from app import app
app.config['TEMPLATES_AUTO_RELOAD'] = True
app.jinja_env.auto_reload = True
from datetime import datetime, timedelta
from zoneinfo import ZoneInfo

today = datetime.now(ZoneInfo('Asia/Dhaka')).date()
for subject, title, days in [('Physics', 'Finish the density worksheet', 3),
                              ('Chemistry', 'Reaction rate explanation', 1),
                              ('I&S', 'Compare two communities', 2),
                              ('Mathematics', 'Revise linear equations', 4)]:
    db.insert_manual_task(subject, title, str(today + timedelta(days=days)), 'Submit on ManageBac')
db.insert_exam('Physics', 'Forces and motion', str(today + timedelta(days=6)), 'Chapters 2 and 3. Bring a calculator.')
db.insert_exam('Chemistry', 'Rates of reaction', str(today + timedelta(days=9)), 'Review the lab notes and key definitions.')
print('Preview: http://127.0.0.1:5055/robot-preview', flush=True)
app.run(host='127.0.0.1', port=5055, debug=False)
