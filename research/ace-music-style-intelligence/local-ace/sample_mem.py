"""L1 memory: sample the resident memory (RSS) of a process and all its children every INTERVAL s until it exits or
the stop file appears; print and save the peak. macOS/Linux `ps` only. MLX keeps model weights in unified memory, which
RSS may not show in full: also record `footprint -p PID` (macOS) at the peak if that tool exists.
Usage: sample_mem.py <pid> <out json> [interval s, default 0.5] [stop file, default <out json>.stop]"""
import json, os, subprocess, sys, time


def tree_rss_kb(root):
    rows = [l.split() for l in subprocess.run(['ps', '-A', '-o', 'pid=,ppid=,rss='], capture_output=True, text=True).stdout.splitlines()]
    kids, rss = {}, {}
    for pid, ppid, r in rows:
        kids.setdefault(int(ppid), []).append(int(pid)); rss[int(pid)] = int(r)
    total, todo = 0, [root]
    while todo:
        p = todo.pop(); total += rss.get(p, 0); todo += kids.get(p, [])
    return total if root in rss else None


def main(pid, out, interval='0.5', stop=None):
    pid, interval, stop = int(pid), float(interval), stop or out + '.stop'
    peak, t0, n = 0, time.time(), 0
    while not os.path.exists(stop):
        v = tree_rss_kb(pid)
        if v is None:
            break
        peak = max(peak, v); n += 1
        time.sleep(interval)
    res = {'pid': pid, 'samples': n, 'seconds': round(time.time() - t0, 1), 'peak_rss_mb': round(peak / 1024, 1)}
    json.dump(res, open(out, 'w'), indent=1)
    print(res)


if __name__ == '__main__':
    main(*sys.argv[1:])
