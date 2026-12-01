#!/bin/bash
# Dev restart loop for this repo only.
#
# The loop runs `make run` (`./Rack -d` with the dev user directory).
# A clean exit (status 0) stops the loop. The user closed the window.
# A signal exit starts `make run` again after compiles for this repo go idle.
# Signal exits are status 130, status 137, status 143, status 2 with make's
# "Terminated", "Interrupt", or "Killed" text, and any status whose output
# contains "Terminated".
# A compile error (make's "Error" text, without "Terminated") stops the loop.
#
# The loop also watches plugins/*/Makefile. When a source or plugin.json is
# newer than the installed plugin.dylib, it waits until those files stay idle,
# builds the plugin, and copies the unpacked plugin into the dev plugins
# directory. It then sends SIGKILL to `./Rack -d` so the new dylib loads.
# A failed plugin build does not signal Rack.
# The loop does not start a second `./Rack -d`.
# It does not signal /Applications/VCV Rack 2 Free.app.
# It does not read or write settings.json.
# The production app and the production Rack2 directory stay out of scope.

set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT" || exit 1

# Keep the production Rack2 directory out of scope.
export RACK_USER_DIR="${HOME}/Library/Application Support/Rack2-dev"

LOCK="/tmp/rack-dev-supervisor.lock"
PIDFILE="/tmp/rack-dev-supervisor.pid"
STOP=0
rack_pids=""
plugin_sig=""
plugin_stable=0
plugin_fail_sig=""
plugin_reload_kill=0

helper() {
  python3 - "$@" << 'PY'
import hashlib
import os
import select
import shutil
import subprocess
import sys

NOTE_EXIT = 0x80000000
NOTE_EXITSTATUS = 0x04000000
COMPILER_NAMES = {"make", "clang", "clang++", "cc", "c++"}

def pid_path(pid):
    libc = pid_path.libc
    buf = pid_path.buf
    n = libc.proc_pidpath(pid, buf, len(buf))
    if n <= 0:
        return ""
    return buf.value.decode("utf-8", "replace")

import ctypes
pid_path.libc = ctypes.CDLL("/usr/lib/libc.dylib")
pid_path.libc.proc_pidpath.argtypes = [ctypes.c_int, ctypes.c_void_p, ctypes.c_uint32]
pid_path.libc.proc_pidpath.restype = ctypes.c_int
pid_path.buf = ctypes.create_string_buffer(4096)

def each_process():
    proc = subprocess.run(
        ["ps", "-ax", "-o", "pid=", "-o", "stat=", "-o", "args="],
        text=True,
        errors="replace",
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
    )
    for line in proc.stdout.splitlines():
        line = line.strip()
        if not line:
            continue
        parts = line.split(None, 2)
        if len(parts) < 3:
            continue
        pid_s, stat, args = parts
        try:
            pid = int(pid_s)
        except ValueError:
            continue
        yield pid, stat, args

def is_dev_rack(pid, args, repo):
    tokens = args.split()
    if "-d" not in tokens and "--dev" not in tokens:
        return False
    path = pid_path(pid)
    if not path or path.startswith("/Applications/"):
        return False
    if "/Applications/" in args and "VCV Rack" in args:
        return False
    rack_bin = os.path.realpath(os.path.join(repo, "Rack"))
    try:
        real = os.path.realpath(path)
    except OSError:
        real = path
    return real == rack_bin

def references_repo(cwd, args, repo):
    repo = os.path.realpath(repo)
    if cwd:
        try:
            cwd_real = os.path.realpath(cwd)
        except OSError:
            cwd_real = cwd
        if cwd_real == repo or cwd_real.startswith(repo + os.sep):
            return True
    if not args:
        return False
    start = 0
    while True:
        index = args.find(repo, start)
        if index < 0:
            return False
        end = index + len(repo)
        before_ok = index == 0 or args[index - 1] in " \t'\""
        after_ok = end == len(args) or args[end] in " \t/'\"\\"
        if before_ok and after_ok:
            return True
        start = index + 1

def cwds_for(pids):
    if not pids:
        return {}
    cmd = ["lsof", "-n", "-P", "-a", "-p", ",".join(str(pid) for pid in pids), "-d", "cwd", "-Fn"]
    proc = subprocess.run(
        cmd,
        text=True,
        errors="replace",
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
    )
    found = {}
    current = None
    for line in proc.stdout.splitlines():
        if line.startswith("p") and line[1:].isdigit():
            current = int(line[1:])
        elif line.startswith("n") and current is not None:
            found[current] = line[1:]
    return found

def list_rack(repo):
    pids = []
    for pid, _stat, args in each_process():
        if is_dev_rack(pid, args, repo):
            pids.append(pid)
    print(" ".join(str(pid) for pid in pids))

def compile_busy(repo, skip):
    candidates = []
    for pid, stat, args in each_process():
        if pid in skip or stat.startswith("Z"):
            continue
        name = os.path.basename(args.split()[0]) if args else ""
        if name in COMPILER_NAMES:
            candidates.append((pid, args))
    cwd_map = cwds_for([pid for pid, _args in candidates])
    for pid, args in candidates:
        if references_repo(cwd_map.get(pid, ""), args, repo):
            return 0
    return 1

def classify_status(data):
    data = int(data)
    if os.WIFSIGNALED(data):
        sig = os.WTERMSIG(data)
        if sig in (2, 9, 15):
            return "relaunch"
        return "signal:%d" % sig
    if os.WIFEXITED(data):
        code = os.WEXITSTATUS(data)
        if code == 0:
            return "clean"
        if code in (2, 130, 137, 143):
            return "relaunch"
        return "exit:%d" % code
    return "unknown"

def dev_plugins_root():
    user = os.environ.get("RACK_USER_DIR", "")
    if not user:
        return ""
    root = os.path.realpath(os.path.join(user, "plugins"))
    expected = os.path.realpath(os.path.join(
        os.path.expanduser("~"),
        "Library",
        "Application Support",
        "Rack2-dev",
        "plugins",
    ))
    if root != expected:
        return ""
    return root

SOURCE_EXTS = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".m", ".mm"}
SKIP_DIRS = {"build", "dep", "dist", ".git", ".github"}
SKIP_COPY_EXT = SOURCE_EXTS | {".o", ".d", ".mk", ".obj"}

def plugin_source_info(plugin_dir):
    rows = []
    latest = None
    manifest = os.path.join(plugin_dir, "plugin.json")
    if os.path.isfile(manifest):
        ns = os.stat(manifest).st_mtime_ns
        rows.append(("plugin.json", ns))
        latest = ns
    for root, dirs, files in os.walk(plugin_dir):
        dirs[:] = [d for d in dirs if d not in SKIP_DIRS and not d.startswith(".")]
        for filename in files:
            if filename == "settings.json":
                continue
            ext = os.path.splitext(filename)[1].lower()
            if ext not in SOURCE_EXTS:
                continue
            path = os.path.join(root, filename)
            rel = os.path.relpath(path, plugin_dir)
            ns = os.stat(path).st_mtime_ns
            rows.append((rel, ns))
            if latest is None or ns > latest:
                latest = ns
    if not rows or latest is None:
        return None
    rows.sort()
    payload = "\n".join("%s %d" % (rel, ns) for rel, ns in rows)
    digest = hashlib.sha256(payload.encode("utf-8")).hexdigest()[:16]
    return latest, digest

def plugin_dirty(repo):
    dest_root = dev_plugins_root()
    if not dest_root:
        print("The dev plugin directory is not available.", file=sys.stderr)
        return 2
    plugins_dir = os.path.join(repo, "plugins")
    if not os.path.isdir(plugins_dir):
        return 0
    for name in sorted(os.listdir(plugins_dir)):
        if not name or name.startswith(".") or name in {".", ".."}:
            continue
        plugin_dir = os.path.join(plugins_dir, name)
        if not os.path.isdir(plugin_dir):
            continue
        if not os.path.isfile(os.path.join(plugin_dir, "Makefile")):
            continue
        if not os.path.isfile(os.path.join(plugin_dir, "plugin.json")):
            continue
        info = plugin_source_info(plugin_dir)
        if info is None:
            continue
        latest, digest = info
        dylib = os.path.join(dest_root, name, "plugin.dylib")
        if os.path.isfile(dylib) and latest <= os.stat(dylib).st_mtime_ns:
            continue
        print("%s %d %s" % (name, latest, digest))
    return 0

def copy_file_atomic(src, dest):
    if os.path.basename(src) == "settings.json" or os.path.basename(dest) == "settings.json":
        return
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    tmp = dest + ".new"
    try:
        shutil.copy2(src, tmp)
        os.replace(tmp, dest)
    finally:
        if os.path.exists(tmp):
            os.remove(tmp)

def copy_tree(src, dest):
    os.makedirs(dest, exist_ok=True)
    for root, dirs, files in os.walk(src):
        dirs[:] = [d for d in dirs if d not in SKIP_DIRS and not d.startswith(".")]
        rel = os.path.relpath(root, src)
        target_root = dest if rel == "." else os.path.join(dest, rel)
        os.makedirs(target_root, exist_ok=True)
        for filename in files:
            if filename == "settings.json" or filename.startswith("."):
                continue
            ext = os.path.splitext(filename)[1].lower()
            if ext in SKIP_COPY_EXT:
                continue
            copy_file_atomic(os.path.join(root, filename), os.path.join(target_root, filename))

def plugin_copy(repo, name, src_ns):
    if not name or name in {".", ".."} or name.startswith(".") or "/" in name or "\\" in name:
        print("The plugin name is not valid.", file=sys.stderr)
        return 2
    dest_root = dev_plugins_root()
    if not dest_root:
        print("The dev plugin directory is not available.", file=sys.stderr)
        return 2
    plugin_dir = os.path.join(repo, "plugins", name)
    dest = os.path.realpath(os.path.join(dest_root, name))
    if not dest.startswith(dest_root + os.sep):
        print("The plugin destination is outside the dev plugin directory.", file=sys.stderr)
        return 2
    dylib_src = os.path.join(plugin_dir, "plugin.dylib")
    if not os.path.isfile(dylib_src):
        print("The build did not write plugin.dylib.", file=sys.stderr)
        return 1
    os.makedirs(dest, exist_ok=True)
    for entry in sorted(os.listdir(plugin_dir)):
        if entry.startswith(".") or entry in SKIP_DIRS or entry in {"Makefile", "settings.json"}:
            continue
        src = os.path.join(plugin_dir, entry)
        target = os.path.join(dest, entry)
        if os.path.isdir(src):
            copy_tree(src, target)
        elif os.path.isfile(src):
            ext = os.path.splitext(entry)[1].lower()
            if ext in SKIP_COPY_EXT:
                continue
            copy_file_atomic(src, target)
    dylib = os.path.join(dest, "plugin.dylib")
    if not os.path.isfile(dylib):
        print("The build did not write plugin.dylib.", file=sys.stderr)
        return 1
    new_ns = int(src_ns) + 1
    os.utime(dylib, ns=(new_ns, new_ns))
    if os.stat(dylib).st_mtime_ns <= int(src_ns):
        print("The installed plugin.dylib must be newer than the sources.", file=sys.stderr)
        return 1
    return 0

def wait_rack(pids, timeout):
    alive = []
    for pid in pids:
        if pid_path(pid):
            alive.append(pid)
    if not alive:
        print("gone")
        return 0
    kq = select.kqueue()
    changes = []
    for pid in alive:
        changes.append(select.kevent(
            pid,
            select.KQ_FILTER_PROC,
            select.KQ_EV_ADD | select.KQ_EV_ONESHOT,
            NOTE_EXIT | NOTE_EXITSTATUS,
        ))
    try:
        kq.control(changes, 0)
    except OSError:
        print("gone")
        return 0
    results = {}
    remaining = set(alive)
    while remaining:
        got = kq.control(None, len(remaining), timeout)
        if not got:
            if timeout is None:
                continue
            print("pending")
            return 0
        for event in got:
            ident = int(event.ident)
            flags = int(event.flags)
            if flags & select.KQ_EV_ERROR:
                results[ident] = "gone"
            else:
                results[ident] = classify_status(event.data)
            remaining.discard(ident)
    kinds = list(results.values())
    if any(kind == "clean" for kind in kinds):
        print("clean")
    elif any(kind == "relaunch" for kind in kinds):
        print("relaunch")
    elif kinds and all(kind == "gone" for kind in kinds):
        print("gone")
    elif kinds:
        print(kinds[0])
    else:
        print("gone")
    return 0

def main():
    if len(sys.argv) < 3:
        print("helper arguments are missing", file=sys.stderr)
        return 2
    repo = sys.argv[1]
    command = sys.argv[2]
    rest = sys.argv[3:]
    if command == "list-rack":
        list_rack(repo)
        return 0
    if command == "compile-busy":
        skip = set()
        for item in rest:
            if item.isdigit():
                skip.add(int(item))
        return compile_busy(repo, skip)
    if command == "wait-rack":
        timeout = None
        args = rest
        if args and args[0].startswith("timeout="):
            try:
                timeout = float(args[0].split("=", 1)[1])
            except ValueError:
                print("helper arguments are missing", file=sys.stderr)
                return 2
            args = args[1:]
        pids = [int(item) for item in args if item.isdigit()]
        return wait_rack(pids, timeout)
    if command == "plugin-dirty":
        return plugin_dirty(repo)
    if command == "plugin-copy":
        if len(rest) != 2 or not rest[1].isdigit():
            print("helper arguments are missing", file=sys.stderr)
            return 2
        return plugin_copy(repo, rest[0], int(rest[1]))
    print("unknown helper command", file=sys.stderr)
    return 2

if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print("helper error: %s" % exc, file=sys.stderr)
        sys.exit(1)
PY
}

skip_pids() {
  local pid="$$"
  local out=""
  while [ -n "$pid" ] && [ "$pid" != "0" ]; do
    out="${out} ${pid}"
    if [ "$pid" = "1" ]; then
      break
    fi
    pid="$(ps -o ppid= -p "$pid" 2>/dev/null | tr -d ' ')"
  done
  printf '%s\n' "$out"
}

list_rack() {
  local out
  if ! out="$(helper "$ROOT" list-rack)"; then
    return 1
  fi
  printf '%s' "${out//$'\n'/}"
}

# Sets the global rack_pids. Exits if process listing fails.
refresh_rack_pids() {
  if ! rack_pids="$(list_rack)"; then
    echo "The supervisor could not list dev Rack processes. The supervisor stopped."
    exit 1
  fi
}

install_dirty_plugins() {
  local sig="$1"
  local line name src_ns dir failed=0
  while IFS= read -r line; do
    [ -n "$line" ] || continue
    name="${line%% *}"
    src_ns="${line#* }"
    src_ns="${src_ns%% *}"
    case "$name" in
      ""|*[!A-Za-z0-9_-]*)
        echo "The supervisor skipped a plugin name it cannot use."
        failed=1
        continue
        ;;
    esac
    dir="$ROOT/plugins/$name"
    echo "The supervisor builds plugins/${name}."
    # Build only. Do not run the plugin install target.
    # Drop make's jobserver flags so this build stays independent of `make dev`.
    if ! env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL make -C "$dir"; then
      echo "The plugin build failed for ${name}. Dev Rack stays up."
      failed=1
      continue
    fi
    if ! helper "$ROOT" plugin-copy "$name" "$src_ns"; then
      echo "The plugin copy failed for ${name}. Dev Rack stays up."
      failed=1
      continue
    fi
    echo "The supervisor copied plugins/${name} into the dev plugin directory."
  done <<< "$sig"
  return "$failed"
}

apply_plugin_updates() {
  local mode="$1"
  local sig
  if ! sig="$(helper "$ROOT" plugin-dirty)"; then
    echo "The supervisor cannot inspect plugin sources."
    return 0
  fi
  if [ -z "$sig" ]; then
    plugin_sig=""
    plugin_stable=0
    plugin_fail_sig=""
    return 0
  fi
  if [ "$sig" = "$plugin_fail_sig" ]; then
    return 0
  fi
  if [ "$mode" = "restart" ]; then
    if [ "$sig" != "$plugin_sig" ]; then
      plugin_sig="$sig"
      plugin_stable=0
      echo "Plugin sources changed. The supervisor waits until the files stay idle."
      return 0
    fi
    plugin_stable=$((plugin_stable + 1))
    if [ "$plugin_stable" -lt 3 ]; then
      return 0
    fi
  fi
  if ! install_dirty_plugins "$sig"; then
    if ! plugin_fail_sig="$(helper "$ROOT" plugin-dirty)"; then
      plugin_fail_sig="$sig"
    fi
    plugin_stable=0
    return 0
  fi
  plugin_fail_sig=""
  plugin_sig=""
  plugin_stable=0
  if [ "$mode" != "restart" ]; then
    return 0
  fi
  refresh_rack_pids
  if [ -z "$rack_pids" ]; then
    return 0
  fi
  echo "The supervisor stops Dev Rack so the new plugin loads."
  plugin_reload_kill=1
  # SIGKILL only. A normal quit saves settings.
  pkill -9 -f './Rack -d' || true
}

compile_is_busy() {
  local status
  # shellcheck disable=SC2046
  helper "$ROOT" compile-busy $(skip_pids)
  status=$?
  if [ "$status" -eq 0 ] || [ "$status" -eq 1 ]; then
    return "$status"
  fi
  echo "The supervisor could not inspect compile processes. The supervisor stopped."
  exit 1
}

wait_for_compile_idle() {
  local quiet=0
  local announced=0
  # A rebuild often starts after the kill. Require five idle seconds
  # so make run does not launch a stale binary.
  while [ "$STOP" -eq 0 ]; do
    refresh_rack_pids
    if [ -n "$rack_pids" ]; then
      echo "Dev Rack is already up. PID ${rack_pids}. The supervisor waits for that process."
      return 0
    fi
    if compile_is_busy; then
      if [ "$announced" -eq 0 ]; then
        echo "A compile for this repo is active. The supervisor waits."
        announced=1
      fi
      quiet=0
      sleep 1
      continue
    fi
    quiet=$((quiet + 1))
    if [ "$quiet" -ge 5 ]; then
      echo "The compile is idle."
      return 0
    fi
    sleep 1
  done
}

classify_make() {
  local status="$1"
  local out="$2"
  if [ "$status" -eq 0 ]; then
    echo clean
    return
  fi
  # make prints "Terminated: 15" or "Interrupt: 2" when the recipe dies on a signal.
  if grep -E -q 'make(\[[0-9]+\])?: \*\*\* \[.*\] (Terminated|Interrupt|Killed)' "$out"; then
    echo relaunch
    return
  fi
  case "$status" in
    130|137|143)
      echo relaunch
      ;;
    2)
      if grep -E -q 'make: \*\*\*.*Error' "$out"; then
        echo "build:${status}"
      else
        echo relaunch
      fi
      ;;
    *)
      echo "stop:${status}"
      ;;
  esac
}

acquire_lock() {
  local attempt old
  for attempt in 1 2; do
    if mkdir "$LOCK" 2>/dev/null; then
      echo $$ > "$LOCK/pid"
      echo $$ > "$PIDFILE"
      return 0
    fi
    old=""
    if [ -f "$LOCK/pid" ]; then
      old="$(cat "$LOCK/pid" 2>/dev/null || true)"
    fi
    if [ -n "$old" ] && ps -p "$old" >/dev/null 2>&1; then
      echo "A dev supervisor is already running. PID ${old}."
      exit 0
    fi
    rm -rf "$LOCK"
  done
  echo "A dev supervisor is already running."
  exit 0
}

release_lock() {
  local owner=""
  if [ -f "$LOCK/pid" ]; then
    owner="$(cat "$LOCK/pid" 2>/dev/null || true)"
  fi
  if [ "$owner" = "$$" ]; then
    rm -rf "$LOCK"
    if [ -f "$PIDFILE" ] && [ "$(cat "$PIDFILE" 2>/dev/null || true)" = "$$" ]; then
      rm -f "$PIDFILE"
    fi
  fi
}

on_stop() {
  STOP=1
  echo "The supervisor received a stop signal. Dev Rack keeps running."
}

watch_running_rack() {
  local result
  echo "Dev Rack is up. PID ${rack_pids}. The supervisor waits for that process to exit."
  while [ "$STOP" -eq 0 ]; do
    refresh_rack_pids
    if [ -z "$rack_pids" ]; then
      if [ "$plugin_reload_kill" -eq 1 ]; then
        plugin_reload_kill=0
        echo "Dev Rack stopped for a plugin reload. The supervisor waits until the compile is idle."
        wait_for_compile_idle
        return 0
      fi
      echo "Dev Rack exited before the supervisor read the status. The supervisor stopped."
      exit 0
    fi
    if ! result="$(helper "$ROOT" wait-rack timeout=1 $rack_pids)"; then
      if [ "$STOP" -eq 1 ]; then
        echo "The supervisor stopped."
        exit 0
      fi
      echo "The supervisor could not read the dev Rack status. The supervisor stopped."
      exit 1
    fi
    if [ "$STOP" -eq 1 ]; then
      echo "The supervisor stopped."
      exit 0
    fi
    case "$result" in
      pending)
        apply_plugin_updates restart
        ;;
      clean)
        echo "Dev Rack exited cleanly. The supervisor stopped."
        exit 0
        ;;
      relaunch)
        plugin_reload_kill=0
        echo "Dev Rack stopped on a signal. The supervisor waits until the compile is idle."
        wait_for_compile_idle
        return 0
        ;;
      gone)
        if [ "$plugin_reload_kill" -eq 1 ]; then
          plugin_reload_kill=0
          echo "Dev Rack stopped for a plugin reload. The supervisor waits until the compile is idle."
          wait_for_compile_idle
          return 0
        fi
        echo "Dev Rack exited before the supervisor read the status. The supervisor stopped."
        exit 0
        ;;
      *)
        echo "Dev Rack exited (${result}). The supervisor stopped."
        exit 0
        ;;
    esac
  done
  echo "The supervisor stopped."
  exit 0
}

if [ "${1:-}" = "--check" ]; then
  refresh_rack_pids
  echo "Dev Rack PID: ${rack_pids}"
  if compile_is_busy; then
    echo "Compile: active"
  else
    echo "Compile: idle"
  fi
  if plugin_out="$(helper "$ROOT" plugin-dirty)"; then
    if [ -n "$plugin_out" ]; then
      echo "Plugins dirty:"
      printf '%s\n' "$plugin_out"
    else
      echo "Plugins: current"
    fi
  else
    echo "Plugins: unavailable"
  fi
  exit 0
fi

acquire_lock
trap release_lock EXIT
trap on_stop INT TERM

echo "The dev supervisor started. PID $$."
echo "A clean exit stops the loop. A signal exit starts make run again. A plugin update restarts Dev Rack."

while true; do
  if [ "$STOP" -eq 1 ]; then
    echo "The supervisor stopped."
    exit 0
  fi

  refresh_rack_pids
  if [ -n "$rack_pids" ]; then
    watch_running_rack
    continue
  fi

  refresh_rack_pids
  if [ -n "$rack_pids" ]; then
    continue
  fi

  apply_plugin_updates prepare

  refresh_rack_pids
  if [ -n "$rack_pids" ]; then
    continue
  fi

  echo "The supervisor starts make run."
  run_out="$(mktemp "${TMPDIR:-/tmp}/rack-dev-run.XXXXXX")"
  perl -e 'setpgrp(0,0); exec @ARGV or die $!' make run >"$run_out" 2>&1 &
  child=$!
  while [ "$STOP" -eq 0 ]; do
    if ! kill -0 "$child" 2>/dev/null; then
      break
    fi
    apply_plugin_updates restart
    if ! kill -0 "$child" 2>/dev/null; then
      break
    fi
    sleep 1
  done
  if [ "$STOP" -eq 1 ]; then
    disown "$child" 2>/dev/null || true
    rm -f "$run_out"
    echo "The supervisor stopped. Dev Rack keeps running."
    exit 0
  fi
  wait "$child"
  status=$?
  cat "$run_out"
  result="$(classify_make "$status" "$run_out")"
  rm -f "$run_out"
  case "$result" in
    clean)
      echo "make run exited cleanly. The supervisor stopped."
      exit 0
      ;;
    relaunch)
      plugin_reload_kill=0
      echo "make run stopped on a signal (status ${status}). The supervisor waits until the compile is idle."
      wait_for_compile_idle
      continue
      ;;
    build:*)
      echo "make run failed with status ${status}. The failure is a build error. The supervisor stopped."
      exit "$status"
      ;;
    *)
      echo "make run exited with status ${status}. The supervisor stopped."
      exit "$status"
      ;;
  esac
done
