"""Retry interrupted stages of this one experiment, including post-training evaluation."""
import fcntl,time
from study import *
import steward24

def run():
    steward24.HERE=HERE
    with (HERE/'supervisor.lock').open('a') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        while not (HERE/'complete.json').is_file():
            if not all((HERE/'mining'/f's{r}'/'complete.json').is_file() for r in (1,2)):
                steward24.maintain('prepare','prepare.py','complete.json')
            if (HERE/'design.json').is_file():
                steward24.maintain('author','author.py','author-complete.json')
                steward24.maintain('launch','launch.py','training-complete.json')
                steward24.maintain('evaluate','evaluate.py','complete.json')
            if all((HERE/'runs'/f's{r}-{a}'/'resume.json').is_file() for r in (1,2) for a in ARMS):
                steward24.maintain('launch-proof','launch_proof.py','launch-proof.json')
            time.sleep(35)
if __name__=='__main__':run()
