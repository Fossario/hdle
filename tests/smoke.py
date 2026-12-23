#!/usr/bin/env python3
"""drives hdle through a pty and checks what ends up on disk.

usage: tests/smoke.py ./hdle
the clipboard test needs xclip and Xvfb, it is skipped if they are missing.
"""
import fcntl, os, pty, select, shutil, struct, subprocess, sys, tempfile, termios, time

BIN = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./hdle")
ESC = "\x1b"
tmp = tempfile.mkdtemp(prefix="hdle-test-")
fails = 0


def start(path, env=None):
    pid, fd = pty.fork()
    if pid == 0:
        e = dict(os.environ, TERM="xterm")
        if env is None:
            e.pop("DISPLAY", None)
            e.pop("WAYLAND_DISPLAY", None)
        else:
            e.update(env)
        os.execve(BIN, [BIN, path], e)
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
    return pid, fd


def drain(fd, wait=0.15):
    out = b""
    while select.select([fd], [], [], wait)[0]:
        try:
            chunk = os.read(fd, 65536)
        except OSError:
            break
        if not chunk:
            break
        out += chunk
    return out


def run(keys, init, env=None):
    path = os.path.join(tmp, "f%d.txt" % run.n)
    run.n += 1
    with open(path, "w", newline="") as f:
        f.write(init)
    pid, fd = start(path, env)
    drain(fd)
    for k in keys:
        os.write(fd, k.encode())
        drain(fd)
    try:
        os.waitpid(pid, 0)
    except ChildProcessError:
        pass
    with open(path, newline="") as f:
        return f.read()
run.n = 0


def check(name, got, want):
    global fails
    if got == want:
        print("ok    " + name)
    else:
        fails += 1
        print("FAIL  %s\n      got  %r\n      want %r" % (name, got, want))


Q = [":wq\r"]

check("insert", run(["ihello ", ESC] + Q, "world\n"), "hello world\n")
check("undo steps", run(["ia", ESC, "ib", ESC, "ic", ESC, "uu"] + Q, "x\n"), "ax\n")
check("redo", run(["ia", ESC, "ib", ESC, "ic", ESC, "uuu\x12\x12"] + Q, "x\n"), "bax\n")
check("undo past start is harmless", run(["ia", ESC, "uuuu"] + Q, "x\n"), "x\n")
check("dd p", run(["dd", "p"] + Q, "1\n2\n3\n"), "2\n1\n3\n")
check("yyP, G, o", run(["yyP", "Goend", ESC] + Q, "1\n2\n"), "1\n1\n2\nend\n")
check("3dd", run(["3dd"] + Q, "a\nb\nc\nd\n"), "d\n")
check("dw stays on the line", run(["wdw"] + Q, "a b\nc\n"), "a \nc\n")
check("cw", run(["wcwX", ESC] + Q, "foo bar baz\n"), "foo X baz\n")
check("search + cw", run(["/foo\rcwbar", ESC] + Q, "a foo b\n"), "a bar b\n")
check("x with count", run(["3x"] + Q, "abcdef\n"), "def\n")
check("J", run(["J"] + Q, "a\n   b\n"), "a b\n")
check("r", run(["rX"] + Q, "abc\n"), "Xbc\n")
check("visual delete", run(["lvld"] + Q, "abcd\n"), "ad\n")
check("visual line delete", run(["Vjd"] + Q, "a\nb\nc\n"), "c\n")
check("indent", run([">>"] + Q, "a\n"), "\ta\n")
check("unindent", run(["<<"] + Q, "\t\ta\n"), "\ta\n")
check("bracket match + d", run(["%", "x"] + Q, "(a)\n"), "(a\n")
check("paragraph motion", run(["}", "dd"] + Q, "a\nb\n\nc\n"), "a\nb\nc\n")
check("goto line", run([":3\r", "x"] + Q, "a\nb\nc\n"), "a\nb\n\n")
check("unicode", run(["A żółć", ESC, "0xx"] + Q, "éa\n"), " żółć\n")
check("autoindent", run(["A\rx", ESC] + Q, "\tfoo\n"), "\tfoo\n\tx\n")
check("no trailing newline kept", run(["x"] + Q, "ab"), "b")
check("crlf kept", run(["x"] + Q, "ab\r\ncd\r\n"), "b\r\ncd\r\n")
check("paste is one undo step, no autoindent",
      run(["A", ESC + "[200~\n  x\n    y" + ESC + "[201~", ESC, "u"] + Q, "a\n"), "a\n")
check("paste keeps text", run(["A", ESC + "[200~\n  x\n    y" + ESC + "[201~", ESC] + Q, "a\n"),
      "a\n  x\n    y\n")
check("q refuses when dirty, q! discards", run(["x", ":q\r", ":q!\r"], "abc\n"), "abc\n")

# a big file, mostly to catch anything quadratic
big = "".join("line %d foo%d\n" % (i, i) for i in range(300000))
t = time.time()
out = run(["G", "dd", "gg", "/foo299998\r", "x", ":wq\r"], big)
check("300k lines", out.count("\n"), 299999)
print("      (%.1fs incl. key delays)" % (time.time() - t))

# system clipboard round trip, real X server
if shutil.which("xclip") and shutil.which("Xvfb"):
    disp = ":87"
    xv = subprocess.Popen(["Xvfb", disp], stderr=subprocess.DEVNULL)
    time.sleep(1)
    env = {"DISPLAY": disp}
    xc = lambda: subprocess.run(["xclip", "-selection", "clipboard", "-o"],
                                env=dict(os.environ, **env), capture_output=True, text=True).stdout
    try:
        path = os.path.join(tmp, "clip.txt")
        open(path, "w").write("alpha\nbeta\ngamma\n")
        pid, fd = start(path, env)
        drain(fd)
        for k in ["Vj", "\x03"]:
            os.write(fd, k.encode())
            drain(fd)
        check("ctrl-c copies to system clipboard", xc(), "alpha\nbeta\n")
        os.write(fd, b":q!\r")
        drain(fd)
        os.waitpid(pid, 0)
        check("clipboard survives exit", xc(), "alpha\nbeta\n")

        subprocess.run(["xclip", "-selection", "clipboard", "-i"], env=dict(os.environ, **env),
                       input=b"from outside\n")
        check("p pastes what another app copied",
              run(["p"] + Q, "one\ntwo\n", env), "one\nfrom outside\ntwo\n")
    finally:
        xv.kill()
else:
    print("skip  clipboard (needs xclip + Xvfb)")

shutil.rmtree(tmp, ignore_errors=True)
print("\n%s" % ("all passed" if not fails else "%d failed" % fails))
sys.exit(1 if fails else 0)
