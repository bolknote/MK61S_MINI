"""Private loopback route for the two resident teachers while authoring is active."""
import fcntl, os, random, signal, subprocess, time
from balance_settings import *
from remote_io import SSH
from run_retest import DS_TUNNEL

def relay():
    port='19586'
    incoming=[s.replace('19546',port) for s in DS_TUNNEL]
    def outgoing():
        remote=random.SystemRandom().randrange(22000,44000)
        return ['ssh','-o','BatchMode=yes','-o','ConnectTimeout=12','-o','ExitOnForwardFailure=yes',
                '-o','ServerAliveInterval=20','-o','ServerAliveCountMax=3','-o','ControlMaster=no','-o','ControlPath=none',
                '-T','-R',f'127.0.0.1:{remote}:127.0.0.1:{port}','-J','ru3.gt.b-m-z.ru,172.18.141.231,85.233.64.133',
                '-p','6000','sad@10.224.64.2',f'python3 -B /home/sad/{HERE.name}/teacher_route.py {remote}']
    with (HERE/'relay.lock').open('a') as f:
        fcntl.flock(f,fcntl.LOCK_EX|fcntl.LOCK_NB)
        links={};check=time.monotonic()+120
        try:
            while True:
                for key in ('in','out'):
                    if key not in links or links[key].poll() is not None:
                        links[key]=subprocess.Popen(incoming if key=='in' else outgoing(),stdin=subprocess.DEVNULL)
                if time.monotonic()>=check:
                    try:
                        if subprocess.run([*SSH,'test -f /home/sad/'+HERE.name+'/teachers-complete.json'],timeout=45).returncode==0:break
                    except subprocess.TimeoutExpired:pass
                    check=time.monotonic()+180
                time.sleep(12)
        finally:
            for p in links.values():
                if p.poll() is None:p.terminate()
if __name__=='__main__':
    if '--replace' in sys.argv:
        pid=int(sys.argv[sys.argv.index('--replace')+1])
        cmd=subprocess.check_output(['ps','-p',str(pid),'-o','command='],text=True).strip()
        assert os.getpgid(pid)==pid and cmd.endswith(' -B '+str(Path(__file__).resolve()))
        os.killpg(pid,signal.SIGTERM)
        time.sleep(1)
    if '--start' in sys.argv:
        with (HERE/'relay.log').open('ab') as log:
            p=subprocess.Popen([sys.executable,'-B',__file__],stdin=subprocess.DEVNULL,stdout=log,stderr=log,start_new_session=True)
            subprocess.Popen(['/usr/bin/caffeinate','-i','-w',str(p.pid)],stdin=subprocess.DEVNULL,
                             stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,start_new_session=True)
            print(p.pid)
    else:relay()
