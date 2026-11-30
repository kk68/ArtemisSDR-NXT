"""Offline API regression tests; run with the staged TTS runtime's Python."""
import importlib.util
import io
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import numpy as np
import soundfile as sf


class SpeechServiceTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.environment = patch.dict(os.environ, {"AETHER_TTS_VOICES": self.directory.name})
        self.environment.start()
        path = Path(__file__).resolve().parents[1] / "tools/canary/tts_server.py"
        spec = importlib.util.spec_from_file_location("test_tts_service", path)
        self.service = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.service)
        self.service._seed_starters()
        self.client = self.service.app.test_client()

    def tearDown(self):
        self.environment.stop()
        self.directory.cleanup()

    def test_library_and_builtin_protection(self):
        self.assertEqual(len(self.client.get('/v1/voices').json['voices']), 15)
        self.assertEqual(self.client.delete('/v1/voices/qwen-ryan').status_code, 400)
        self.assertEqual(self.client.patch('/v1/voices/qwen-ryan', json={'name': 'x'}).status_code, 400)

    def test_invalid_json_fails_closed(self):
        for value in ([], None, {'input': []}, {'input': 'x', 'voice': {}}, {'input': 'x' * 4001}):
            response = self.client.post('/v1/audio/speech', json=value)
            self.assertIn(response.status_code, (400, 413))

    def test_upload_is_bounded(self):
        self.service.app.config['MAX_CONTENT_LENGTH'] = 100
        self.assertEqual(self.client.post('/v1/voices/clone', data=b'x' * 101,
                                          content_type='multipart/form-data').status_code, 413)

    def test_speech_is_wav_and_uses_worker(self):
        pcm = np.linspace(-0.5, 0.5, 2400, dtype=np.float32)
        with patch.object(self.service.WORKERS['qwen'], 'stream', return_value=[(pcm, 24000)]) as speak:
            result = self.client.post('/v1/audio/speech', json={'input': 'Test', 'voice': 'qwen-ryan'})
        self.assertEqual(result.status_code, 200)
        samples, rate = sf.read(io.BytesIO(result.data))
        self.assertEqual((len(samples), rate), (2400, 24000))
        self.assertEqual(speak.call_args.args[0]['speaker'], 'Ryan')

    def test_stream_is_incremental_and_repeat_is_cached(self):
        pcm = np.ones(160, dtype=np.float32) * 0.25
        completed = []
        def chunks(req):
            yield pcm, 24000
            completed.append(True)
            yield pcm, 24000
        with patch.object(self.service.WORKERS['qwen'], 'stream', side_effect=chunks) as worker:
            response = self.client.post('/v1/audio/speech', json={'input': 'CQ'},
                                        headers={'Accept': 'application/x-ndjson'}, buffered=False)
            iterator = iter(response.response)
            self.assertIn('pcm_b64', json.loads(next(iterator)))
            self.assertFalse(completed, 'first chunk must precede completion')
            records = [json.loads(x) for x in iterator]
            self.assertTrue(records[-1]['done'])
            repeat = self.client.post('/v1/audio/speech', json={'input': 'CQ'})
            self.assertEqual(repeat.status_code, 200)
            self.assertEqual(worker.call_count, 1)
            self.client.post('/v1/audio/speech', json={'input': 'CQ', 'instructions': 'calm'})
            self.assertEqual(worker.call_count, 2, 'style changes must invalidate cache')

    def test_stream_failure_has_no_success_terminal_or_cache(self):
        def chunks(req):
            yield np.zeros(80, dtype=np.float32), 24000
            raise RuntimeError('test failure')
        with patch.object(self.service.WORKERS['qwen'], 'stream', side_effect=chunks):
            response = self.client.post('/v1/audio/speech', json={'input': 'CQ'},
                                        headers={'Accept': 'application/x-ndjson'})
            records = [json.loads(line) for line in response.data.splitlines()]
            self.assertEqual(records[-1]['error'], 'test failure')
            self.assertFalse(any(r.get('done') for r in records))
            self.assertFalse(self.service.SPEECH_CACHE)

    def test_cache_evicts_audio_above_budget(self):
        self.service.CACHE_LIMIT = 1000
        with patch.object(self.service.WORKERS['qwen'], 'stream',
                          side_effect=lambda req: [(np.zeros(200, dtype=np.float32), 24000)]):
            for text in ['One', 'Two']:
                self.client.post('/v1/audio/speech', json={'input': text})
        self.assertEqual(len(self.service.SPEECH_CACHE), 1)

    def test_styled_clone_retains_shared_reference(self):
        audio = io.BytesIO()
        sf.write(audio, np.zeros(48000), 24000, format='WAV')
        audio.seek(0)
        result = self.client.post('/v1/voices/clone', data={'file': (audio, 'synthetic.wav'), 'name': 'Test'})
        self.assertEqual(result.status_code, 201)
        voice = result.json['voice']
        copy = self.client.post('/v1/voices/' + voice['id'] + '/copy', json={'name': 'Copy', 'style': 'calm'})
        self.assertEqual(copy.status_code, 201)
        self.client.delete('/v1/voices/' + voice['id'])
        self.assertTrue(Path(voice['ref_audio']).exists())
        self.client.delete('/v1/voices/' + copy.json['voice']['id'])
        self.assertFalse(Path(voice['ref_audio']).exists())


if __name__ == '__main__':
    unittest.main()
