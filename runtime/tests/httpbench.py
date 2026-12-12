"""Keep-alive HTTP load: N threads, each with one persistent connection, for D seconds.
usage: python3 httpbench.py URL [threads=8] [seconds=10]"""
import http.client, sys, threading, time, urllib.parse

url = urllib.parse.urlparse(sys.argv[1])
threads = int(sys.argv[2]) if len(sys.argv) > 2 else 8
secs = float(sys.argv[3]) if len(sys.argv) > 3 else 10
count = [0] * threads; errors = [0] * threads
stop = time.time() + secs

def run(i):
    c = http.client.HTTPConnection(url.hostname, url.port, timeout=10)
    while time.time() < stop:
        try:
            c.request("GET", url.path or "/")
            r = c.getresponse(); r.read()
            if r.status == 200: count[i] += 1
            else: errors[i] += 1
        except Exception:
            errors[i] += 1
            c.close(); c = http.client.HTTPConnection(url.hostname, url.port, timeout=10)

ts = [threading.Thread(target=run, args=(i,)) for i in range(threads)]
t0 = time.time(); [t.start() for t in ts]; [t.join() for t in ts]; el = time.time() - t0
print(f"{sys.argv[1]}: {sum(count)} ok, {sum(errors)} errors in {el:.1f} s = {sum(count)/el:.0f} requests/s ({threads} keep-alive connections)")
