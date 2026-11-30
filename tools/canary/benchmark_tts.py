#!/usr/bin/env python3
"""Measure local synthesis without playback or any radio connection."""
import argparse
import base64
import json
import time
import urllib.request

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--url', default='http://127.0.0.1:17865')
parser.add_argument('--voice', default='qwen-ryan')
parser.add_argument('--text', default='Q R Z please? This is Kilo Zero Kilo Oscar Zulu.')
args = parser.parse_args()
for run in range(3):
    started = time.monotonic()
    first = None
    seconds = 0.0
    done = False
    request = urllib.request.Request(args.url.rstrip('/') + '/v1/audio/speech',
        data=json.dumps({'input': args.text, 'voice': args.voice}).encode(),
        headers={'Content-Type': 'application/json', 'Accept': 'application/x-ndjson'})
    with urllib.request.urlopen(request, timeout=210) as response:
        for line in response:
            record = json.loads(line)
            if 'error' in record:
                raise RuntimeError(record['error'])
            if record.get('done'):
                done = True
                continue
            if first is None:
                first = time.monotonic() - started
            seconds += len(base64.b64decode(record['pcm_b64'], validate=True)) / (4 * record['sr'])
    if first is None or not done:
        raise RuntimeError('incomplete speech stream')
    print(json.dumps({'run': run + 1, 'first_audio_ms': round(first * 1000),
        'complete_ms': round((time.monotonic() - started) * 1000),
        'audio_seconds': round(seconds, 3)}), flush=True)
