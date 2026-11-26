"""Keep only the loopback DeepSeek relay open until remote authoring is complete."""
import fcntl, os, subprocess, sys, time
from settings24 import HERE, Path
from remote_io import SSH
from run_retest import DS_TUNNEL

def run():
    with (HERE/'teacher-relay.lock').open('a') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        inward=[x.replace('19546','19566') for x in DS_TUNNEL]
        # Disable multiplexing on this connection so its lifetime owns the reverse listener.
        outward=['ssh','-o','BatchMode=yes','-o','ExitOnForwardFailure=yes','-o','ConnectTimeout=12',
                 '-o','ServerAliveInterval=20','-o','ServerAliveCountMax=3','-NT',
                 '-R','127.0.0.1:19566:127.0.0.1:19566',
                 '-J','ru3.gt.b-m-z.ru,172.18.141.231,85.233.64.133','-p','6000','sad@10.224.64.2']
        running={};next_check=time.monotonic()+120
        try:
            while True:
                for name,cmd in [('local',inward),('remote',outward)]:
                    if name not in running or running[name].poll() is not None:
                        running[name]=subprocess.Popen(cmd,stdin=subprocess.DEVNULL)
                if time.monotonic()>=next_check:
                    try:
                        result=subprocess.run([*SSH,'test -f /home/sad/'+HERE.name+'/author-complete.json'],timeout=50,check=False)
                        if result.returncode==0:break
                    except subprocess.TimeoutExpired:
                        pass
                    next_check=time.monotonic()+180
                time.sleep(10)
        finally:
            for proc in running.values():
                if proc.poll() is None:proc.terminate()
if __name__=='__main__':
    if '--start' in sys.argv:
        with (HERE/'teacher-relay.log').open('ab') as out:
            child=subprocess.Popen([sys.executable,'-B',__file__],cwd=HERE,stdin=subprocess.DEVNULL,
                                   stdout=out,stderr=subprocess.STDOUT,start_new_session=True)
            subprocess.Popen(['/usr/bin/caffeinate','-i','-w',str(child.pid)],stdin=subprocess.DEVNULL,
                             stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,start_new_session=True)
            print(child.pid)
    else:run()

