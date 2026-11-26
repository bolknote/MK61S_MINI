"""Publish only a live, private SSH forward and resolve it for each teacher retry."""
import json, time, urllib.parse, urllib.request
from balance_settings import HERE, read, save, sys

MODEL='deepseek-ai/DeepSeek-V4.1-Flash'
ROUTE=HERE/'teacher-route.json'

def publish(port):
    assert 22000<=port<44000
    addr=f'http://127.0.0.1:{port}'
    failures=0;published=False
    while not (HERE/'teachers-complete.json').exists():
        try:
            with urllib.request.urlopen(addr+'/v1/models',timeout=8) as response:
                if MODEL not in {m['id'] for m in json.load(response)['data']}:raise ValueError('unexpected teacher')
            if not published:
                save(ROUTE,dict(port=port,model=MODEL,verified=time.time()))
                published=True
            failures=0
        except (OSError,ValueError,KeyError):
            failures+=1
            if failures>=2:return
        time.sleep(18)

class TeacherAddress(urllib.request.BaseHandler):
    handler_order=200
    def http_request(self,request):
        target=urllib.parse.urlsplit(request.full_url)
        if target.netloc=='127.0.0.1:19586' and ROUTE.is_file():
            route=read(ROUTE)
            assert route['model']==MODEL and 22000<=route['port']<44000
            request.full_url=urllib.parse.urlunsplit(target._replace(netloc=f"127.0.0.1:{route['port']}"))
        return request

def configure():
    urllib.request.install_opener(urllib.request.build_opener(TeacherAddress()))

if __name__=='__main__':publish(int(sys.argv[1]))
