"""Queue Qwen-authored natural language in advance while its independent reviewer is busy."""
import fcntl,time
from authoring import CACHE,WORK,draft,make_policy,save
def run():
    with (WORK/'prefetch.lock').open('a') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        pol=make_policy()
        for n,j in enumerate(range(1,384,2),1):
            if (WORK/'seal.json').is_file():return
            try:writer,_,cases,answers=draft(j,pol)
            except (ValueError,TypeError,KeyError):continue
            assert writer=='qwen'
            save(WORK/'draft-status.json',dict(qwen_batches=n,last_batch=j,last_complete_text_sets=len(answers),updated=time.time()))
if __name__=='__main__':run()
