"""No VPS, Docker, credentials or MQTT connection are needed for these checks."""
from pathlib import Path
import json
import secrets
import shutil
import tempfile
import unittest
import zipfile
import prepare
import viewer
import package_public

ROOT = Path(__file__).resolve().parent


class ConfigTests(unittest.TestCase):
    def test_device_acl_has_no_cross_device_or_command_grants(self):
        acl = prepare.make_acl(['ABC123', 'b12345'])
        groups = {}
        for line in acl.splitlines():
            if line.startswith('user '):
                current = line[5:]
                groups[current] = []
            elif line.startswith('topic '):
                groups[current].append(line)
        self.assertEqual(groups['device-ABC123'], [
            'topic write nitroid-air/ABC123/state',
            'topic write nitroid-air/ABC123/availability'])
        self.assertEqual(groups['viewer-ABC123'], [
            'topic read nitroid-air/ABC123/state',
            'topic read nitroid-air/ABC123/availability'])
        self.assertEqual(len(groups), 4)
        for account, rules in groups.items():
            self.assertTrue(all(account.split('-')[1] in rule for rule in rules))
            self.assertTrue(all('#' not in rule and '+' not in rule for rule in rules))

    def test_topic_and_username_injection_are_rejected(self):
        for bad in ('ABC123/#', '../secret', 'ABC123\nuser evil', '+', '', 'ABC1231'):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                prepare.make_acl([bad])

    def test_prepare_preserves_existing_private_runtime(self):
        with tempfile.TemporaryDirectory() as tmp:
            runtime = Path(tmp) / 'runtime'
            prepare.prepare(runtime, ['ABC123'], ownership=False)
            private = runtime / 'auth/passwords'
            private.write_text('existing-secret-hash')
            with self.assertRaisesRegex(ValueError, 'already exists'):
                prepare.prepare(runtime, ['B12345'], ownership=False)
            self.assertEqual(private.read_text(), 'existing-secret-hash')

    def test_broker_has_only_authenticated_tls_listener(self):
        lines = [line.strip() for line in (ROOT / 'mosquitto.conf').read_text().splitlines() if not line.startswith('#')]
        self.assertEqual([x for x in lines if x.startswith('listener ')], ['listener 8883'])
        for required in ('allow_anonymous false', 'password_file /mosquitto/auth/passwords',
                         'acl_file /mosquitto/auth/acl', 'tls_version tlsv1.2',
                         'certfile /mosquitto/tls/fullchain.pem', 'keyfile /mosquitto/tls/privkey.pem'):
            self.assertIn(required, lines)
        self.assertNotIn('protocol websockets', lines)
        compose = (ROOT / 'compose.yaml').read_text()
        self.assertIn('"8883:8883"', compose)
        self.assertNotIn('1883:1883', compose.replace('user: "1883:1883"', ''))

    def test_read_only_viewer_has_no_publish_or_insecure_tls(self):
        source = (ROOT / 'viewer.py').read_text(encoding='utf-8')
        self.assertNotIn('.publish(', source)
        self.assertNotIn('CERT_NONE', source)
        self.assertNotIn('tls_insecure_set', source)
        self.assertIn('ssl.create_default_context', source)

    def test_viewer_marks_retained_old_data_and_nulls(self):
        payload = {'schema': 1, 'device_id': 'ABC123', 'epoch': 1000,
                   'interval_s': 30, 'co2_ppm': 700, 'temperature_c': None}
        text = viewer.format_state(json.dumps(payload), 'ABC123', retained=True, now=1400)
        self.assertIn('сохранённое сообщение', text)
        self.assertIn('ДАННЫЕ УСТАРЕЛИ', text)
        self.assertIn('CO2: 700 ppm', text)
        self.assertIn('Температура: нет свежего значения', text)

    def test_viewer_rejects_wrong_device_or_schema(self):
        for payload in ({'schema': 1, 'device_id': 'B12345'}, {'schema': 2, 'device_id': 'ABC123'}):
            with self.assertRaises(ValueError):
                viewer.format_state(json.dumps(payload), 'ABC123')

    def test_viewer_never_prints_untrusted_text_as_terminal_commands(self):
        payload = {'schema': 1, 'device_id': 'ABC123', 'epoch': None,
                   'name': '\x1b[2J', 'co2_ppm': 'secret\x1b[2J', 'humidity_pct': float('nan')}
        text = viewer.format_state(json.dumps(payload), 'ABC123', retained=True)
        self.assertNotIn('\x1b', text)
        self.assertNotIn('nan', text)
        self.assertIn('Время прибора неизвестно', text)

    def test_public_zip_excludes_runtime_credentials_and_backups(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            canary = secrets.token_bytes(32)
            for name in package_public.PUBLIC_FILES:
                shutil.copyfile(ROOT / name, folder / name)
            for name in ('runtime/auth/passwords', 'runtime/tls/privkey.pem', 'runtime/data/mosquitto.db',
                         '.env', 'backup.zip', 'viewer-password.txt'):
                path = folder / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(canary)
            archive = package_public.build_archive(folder)
            with zipfile.ZipFile(archive) as handle:
                self.assertEqual(len(handle.namelist()), len(package_public.PUBLIC_FILES) + 1)
                for name in handle.namelist():
                    self.assertNotIn(canary, handle.read(name))
                    self.assertNotIn('/runtime/', name)


if __name__ == '__main__':
    unittest.main()
