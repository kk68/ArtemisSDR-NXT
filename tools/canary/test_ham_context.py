#!/usr/bin/env python3

from ham_context import HamTranscriptContext, normalize_ham_phrases, reject_hallucination


assert normalize_ham_phrases("see queue see queue") == "CQ CQ"
assert normalize_ham_phrases("Q R Z please") == "QRZ please"
assert normalize_ham_phrases("thank you") == "thank you"
assert reject_hallucination("Thanks for watching!") == ""
assert reject_hallucination("It's done, it's done, it's done, it's done") == ""
assert reject_hallucination("Thanks for the invitation") == "Thanks for the invitation"

context = HamTranscriptContext()
selected, _ = context.choose(["see you contest", "CQ contest"], [-0.10, -0.16])
assert selected == "CQ contest"
selected, _ = context.choose(["thank you", "test"], [-0.10, -0.17])
assert selected == "test"

print("ham context tests: PASS")
