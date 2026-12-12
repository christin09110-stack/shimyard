import os, sys, threading, socket, json, platform, time, hashlib, subprocess, tempfile
print("python", sys.version.split()[0], "on", platform.system(), platform.machine(), "| os.uname:", os.uname().sysname, os.uname().release)
out = []
ts = [threading.Thread(target=lambda i=i: out.append(sum(range(i * 100000)))) for i in range(4)]
[t.start() for t in ts]; [t.join() for t in ts]
print("threads:", len(out), "results", sorted(out)[:2], "...")
a, b = socket.socketpair(); a.sendall(b"ping"); print("socketpair:", b.recv(4))
print("json:", json.dumps({"pid": os.getpid(), "cwd": os.getcwd(), "cpus": os.cpu_count()}))
print("sha256:", hashlib.sha256(b"shimx").hexdigest()[:16])
with tempfile.NamedTemporaryFile("w", delete=False, dir="/tmp") as f: f.write("data"); name = f.name
print("tempfile:", open(name).read(), os.stat(name).st_size); os.unlink(name)
print("listdir /opt/python:", sorted(os.listdir("/opt/python")))
print("time.monotonic ok:", time.monotonic() > 0)
