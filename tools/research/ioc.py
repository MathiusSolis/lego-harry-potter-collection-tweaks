# ioc.py PID SECS OUT [foco]: qué llamada al sistema tiene cada hilo, en barridos seguidos (solo lee /proc)
import os,sys,time,json,subprocess
pid,secs,out=int(sys.argv[1]),float(sys.argv[2]),sys.argv[3]
def foc(): return json.loads(subprocess.run(['hyprctl','activewindow','-j'],capture_output=True,text=True).stdout or '{}').get('class')=='steam_app_2950340'
if len(sys.argv)>4:
    while not foc(): time.sleep(.3)
    time.sleep(1.5)
T=f'/proc/{pid}/task/'; fds={}; name={}
def add():
    for t in os.listdir(T):
        if t not in fds:
            try: fds[t]=os.open(T+t+'/syscall',os.O_RDONLY); name[t]=open(T+t+'/comm').read().strip()
            except OSError: pass
add(); n=0; t0=time.monotonic(); nxt=t0+1
with open(out,'w',buffering=1<<20) as o:
    o.write('#hilos '+json.dumps(name)+'\n')
    while (t:=time.monotonic())-t0<secs:
        row=[]
        for k,f in list(fds.items()):
            try: s=os.pread(f,200,0).split()
            except OSError: os.close(f); del fds[k]; continue
            if s[0]==b'running': row.append(k+':R')
            elif s[0]==b'16': row.append(f'{k}:I{int(s[2],16)&0xffffffff:x}')
            elif k==str(pid): row.append(f'{k}:S{s[0].decode()}')
        o.write(f'{t-t0:.5f} {" ".join(row)}\n'); n+=1
        if t>nxt: add(); nxt=t+1
        time.sleep(.0003)
    o.write('#hilos '+json.dumps(name)+'\n')
print('barridos',n,'por segundo %.0f'%(n/secs),'hilos',len(name))
