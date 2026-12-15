"""Bar check with meter changes (found on ACE output, local-ace E-25): a bar is checked against the meter in force
for it, in both ways ACE writes a change (inline [M:] in a voice line, and an M: line between voices' lines).
  python3 -I test_inline_meter.py   -> prints PASS or exits 1"""
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import abc2smf

GOOD = """X:1
T:meter change
M:6/8
L:1/8
Q:1/4=100
K:C
V: Vocal
V: Ins
[V: Vocal] "C"z6|"F"z6|[M:5/8]"G"z5|[M:6/8]"C"z6|"C"z6|
[V: Ins] cde fga|fed cBA|[M:5/8]GAB cd|[M:6/8]efg agf|e6|
"""
# Same, written with M: field lines instead of inline fields.
GOOD_LINES = """X:1
T:meter change, field lines
M:6/8
L:1/8
Q:1/4=100
K:C
V:1
cde fga|fed cBA|
M:5/8
GAB cd|
M:6/8
efg agf|e6|
"""
# Fault: the 5/8 bar carries six eighths.
BAD = GOOD.replace("GAB cd|", "GAB cde|")


def bad_bars(text):
    song, _ = abc2smf.convert(text)
    return abc2smf.bar_check(song)


def main():
    ok = True
    for name, text, want in (('inline', GOOD, 0), ('field lines', GOOD_LINES, 0), ('fault', BAD, 1)):
        got = len(bad_bars(text))
        print(f"{name}: bad bars {got} (want {want})")
        ok &= got == want
    print('PASS' if ok else 'FAIL')
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
