# SSB QSO trial

Open **Send Assist → QSO trial…**, with one receiver in USB or LSB and that
receiver selected for TX. Enable Copy Assist and choose the Send Assist voice
first. The trial uses those existing ASR/TTS services; it adds no model or server.
Enter your station callsign if the station settings did not supply it.

Use **Next over** to check the frequency, call CQ, answer CQ, give a report,
ask for the callsign again, or finish a contact. **Prepare reply** displays the
complete editable text. Confirm the callsign, report and turn, then click
**Approve and transmit once**. Each approval is consumed before speech starts.
After your transmission finishes the trial clears old audio and listens again.
For a first incoming call, click **Listen for next over**.

Completed Copy Assist text suggests callsign candidates (compact callsigns and
standard phonetics), excluding your own call. One candidate fills the caller
field and proposes an identification reply; none or several proposes a repeat
request. These are candidates, not verified identities. Partial transcripts do
not generate replies. Review remains frozen while you edit it. This first trial
does not identify who a station is addressing or manage contests, pileups, nets,
logging, or a complete conversation automatically.

For a report, choose **Give report**, select readability 1–5, verify the strength,
and prepare the reply. Strength is the peak single-RX meter reading over the
listening window, using the application's default HF scale (S9 = −73 dBm,
6 dB per S unit): −79 dBm suggests 8. It can include noise or interference,
so verify it belongs to the caller. It is not a speech-only measurement.
Readability is your assessment and is never inferred from ASR confidence.
The meter suggestion expires if samples stopped arriving before the decode.
Use only the one local RX for this trial; external/mixed receiver association
and alternate meter calibration are not implemented.

## Optional automatic clarification

**Auto reply** is off by default and never saved. Checking it explicitly arms
one automatic *callsign-repeat request* per listening cycle when no complete
callsign was recognized. The proposed words are visible first. It waits for
1.5 seconds of detected quiet with fresh ASR activity and a caught-up decoder;
it abandons the pending automatic request after 10 seconds. Multiple candidates
require manual review. Reports and other replies still need approval.

Uncheck Auto reply, edit the draft or its fields, or press Stop to cancel a
pending request. Stop, closing the window, a retune, a mode/receiver change,
disconnect or Copy Assist reset disarms it. Its own transmission does not renew
the one-attempt budget; explicitly clicking Listen starts a new cycle. The
Listen and Auto reply controls carry the application's automation TX guard,
as does Approve. All transmissions use Send Assist and the existing serialized
TX controller. No direct radio keying path is added.

Voice activity detection is not a channel-clear guarantee: noise, overlapping
stations and decoding errors still require operator supervision. The first
trial does not implement unattended contacts or repeated CQ loops.

Standard operating references: [ARRL first contact](https://www.arrl.org/making-your-first-contact)
and [operating aids](https://www.arrl.org/operating-aids). Ordinary phone contacts
use readability and strength (RS); exchanges vary with the operating activity.

## Verification boundary

Offline fake-ASR and offscreen UI tests cover stale decode rejection, receive
barriers, callsign ambiguity, meter conversion, visible drafts, one-shot approval,
TX blocking, automatic clarification quiet/budget gates and disarming. No radio
is instantiated by these tests. Live single-RX/dummy-load checks remain for the
operator: correct RX/TX selection, stop/unkey, receive return, meter attribution,
voice pronunciation, and detection of quiet on actual band audio.

Windows deployment also waits up to ten seconds for each stopped application
process to exit before copying binaries; verification exposed a Stop-Process /
Copy-Item race while the prior executable mapping was still being released.
