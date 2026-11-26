"""Own the lifetime of this one server experiment and recover interrupted stages."""
import fcntl, os, signal, subprocess, sys, time
from settings24 import *

def running(label,script):
    f=HERE/(label+'.pid')
    if not f.is_file():return None
    pid=int(f.read_text());p=Path('/proc')/str(pid)
    try:
        if (p/'stat').read_text().split(') ',1)[1][0]=='Z':return None
        argv=(p/'cmdline').read_bytes().split(b'\0')
        if os.path.realpath(p/'cwd')==str(HERE) and any(Path(os.fsdecode(a)).name==script for a in argv):return pid
    except (FileNotFoundError,ProcessLookupError):pass
    return None
def maintain(label,script,done,extra=()):
    if (HERE/done).exists() or running(label,script):return
    with (HERE/(label+'.start.lock')).open('a') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX)
        if running(label,script):return
        with (HERE/(label+'.log')).open('ab',buffering=0) as log:
            p=subprocess.Popen(['nice','-n','6',sys.executable,'-B','-u',script,*extra],
                cwd=HERE,stdout=log,stderr=log,stdin=subprocess.DEVNULL,start_new_session=True)
        atomic(HERE/(label+'.pid'),str(p.pid).encode())
def reload_stage(label,script,done):
    assert not (HERE/'selection-lock.json').exists()
    if label=='author':assert (HERE/'quantity-isolation.json').exists() and not any(HERE.glob('panels/*/seal.json'))
    pid=running(label,script)
    if pid is not None:
        assert os.getpgid(pid)==pid
        os.killpg(pid,signal.SIGTERM)
        for _ in range(80):
            if not running(label,script):break
            time.sleep(.1)
    maintain(label,script,done)
def run():
    with (HERE/'steward.lock').open('a') as lease:
        fcntl.flock(lease,fcntl.LOCK_EX|fcntl.LOCK_NB)
        while True:
            for args in [('course','course24.py','course-complete.json'),('author','teacher24.py','author-complete.json'),
                         ('launch','launch24.py','training-complete.json'),('measure','measure24.py','complete.json')]:
                maintain(*args)
            f=HERE/'continuation-decision.json'
            follow=f.exists() and bool(read(f)['arms'])
            if follow and not (HERE/'follow-complete.json').exists():
                # The evaluator initially starts this worker itself; a lock protects its lease.
                with (HERE/'follow.lock').open('a') as test:
                    try:fcntl.flock(test,fcntl.LOCK_EX|fcntl.LOCK_NB)
                    except BlockingIOError:pass
                    else:maintain('follow-supervisor','follow24.py','follow-complete.json',('supervise',))
            if (HERE/'complete.json').exists() and (not follow or (HERE/'follow-complete.json').exists()):return
            time.sleep(45)
if __name__=='__main__':
    if len(sys.argv)>1 and sys.argv[1]=='reload-author':reload_stage('author','teacher24.py','author-complete.json')
    elif len(sys.argv)>1 and sys.argv[1]=='reload-measure':reload_stage('measure','measure24.py','complete.json')
    else:run()

