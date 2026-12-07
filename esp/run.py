"""Run on the Linux broker. Only tc modifications require sudo."""
import argparse
from contextlib import contextmanager, ExitStack
import ipaddress
import json
from pathlib import Path
import socket
import subprocess
import threading
import time
import uuid
from analyze import analyze

def cmd(*args):
    return subprocess.check_output(args,text=True)

@contextmanager
def shaping(dev, target, protocol, loss, folder):
    before=cmd("tc","qdisc","show","dev",dev)
    (folder/"qdisc-before.txt").write_text(before)
    if "netem" in before:
        raise RuntimeError("Found existing netem on the lab interface")
    if not loss:
        yield
        return
    # All unclassified traffic goes to band 1. Only EMQX data to B goes to band 3.
    tc=["sudo","tc"]
    cmd(*tc,"qdisc","add","dev",dev,"root","handle","7300:","prio","bands","3","priomap",*(["0"]*16))
    try:
        cmd(*tc,"qdisc","add","dev",dev,"parent","7300:3","handle","7310:","netem","loss",f"{loss}%")
        port,ipproto=("14567","udp") if protocol=="quic" else ("8883","tcp")
        cmd(*tc,"filter","add","dev",dev,"protocol","ip","parent","7300:","prio","1",
            "flower","dst_ip",target,"ip_proto",ipproto,"src_port",port,"classid","7300:3")
        (folder/"filter.txt").write_text(cmd("tc","filter","show","dev",dev,"parent","7300:"))
        yield
    finally:
        try: (folder/"qdisc-end.txt").write_text(cmd("tc","-s","qdisc","show","dev",dev))
        finally: cmd(*tc,"qdisc","del","dev",dev,"root","handle","7300:")

@contextmanager
def clock_service(ip):
    with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as sock:
        sock.bind((ip,7491)); sock.settimeout(.2)
        stop=threading.Event()
        def serve():
            while not stop.is_set():
                try: data,addr=sock.recvfrom(128)
                except socket.timeout: continue
                t2=time.monotonic_ns()//1000
                parts=data.split()
                if len(parts)==2 and parts[0]==b"CLOCK" and parts[1].isdigit():
                    epoch=int(time.time())
                    reply=b"%s %d %d %d"%(parts[1],t2,time.monotonic_ns()//1000,epoch)
                    sock.sendto(reply,addr)
        thread=threading.Thread(target=serve,daemon=True); thread.start()
        try: yield
        finally: stop.set(); thread.join()

class Board:
    def __init__(self,stack,ip,folder,role):
        self.sock=stack.enter_context(socket.create_connection((ip,7490),timeout=10))
        self.sock.settimeout(250)
        self.stream=stack.enter_context(self.sock.makefile("r",encoding="ascii"))
        self.log=stack.enter_context((folder/f"{role}.log").open("x",encoding="ascii"))
        self.role=role

    def command(self,mode,protocol,run,count):
        self.sock.sendall(f"{mode} {protocol} {run} {count}\n".encode())

    def wait(self,marker):
        for line in self.stream:
            self.log.write(line); self.log.flush()
            if line.strip()==marker: return
            if line.strip() in {"ERROR","DONE"}: break
        raise RuntimeError(f"{self.role}: stopped before {marker}; see raw log")

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("scenario",choices=["s1","s2"])
    for k in ["broker","a","b"]:
        p.add_argument("--"+k,type=lambda x:str(ipaddress.IPv4Address(x)),required=k!="b")
    p.add_argument("--iface",required=True)
    p.add_argument("--transport",required=True,choices=["tls","quic"])
    p.add_argument("--count",type=int)
    p.add_argument("--loss",type=int,choices=[0,1,5,10],default=0)
    p.add_argument("--repeat",type=int,default=1)
    p.add_argument("--out",type=Path,default=Path("runs"))
    args=p.parse_args()
    if args.count is None: args.count=100 if args.scenario=="s1" else 1000
    if not 1<=args.count<=1000 or args.repeat<1: p.error("count 1..1000; repeat >=1")
    if args.scenario=="s1" and args.loss: p.error("S1 requires NetEm off")
    if args.scenario=="s2" and (not args.b or args.b==args.a): p.error("S2 needs two distinct ESP addresses")
    for ip in [args.a]+([args.b] if args.scenario=="s2" else []):
        route=json.loads(cmd("ip","-j","route","get",ip))[0]
        if route["dev"]!=args.iface: p.error(f"Route to {ip} uses {route['dev']}")
    with clock_service(args.broker):
        for i in range(args.repeat):
            run=args.scenario+"_"+uuid.uuid4().hex[:12]
            folder=args.out/run; folder.mkdir(parents=True,exist_ok=False)
            meta={**vars(args),"out":str(args.out),"run_id":run,"repeat_index":i+1,"started_unix":time.time()}
            (folder/"run.json").write_text(json.dumps(meta,indent=2)+"\n")
            print(folder,flush=True)
            with shaping(args.iface,args.b,args.transport,args.loss,folder), ExitStack() as stack:
                if args.scenario=="s2":
                    b=Board(stack,args.b,folder,"B")
                    b.command("SUB",args.transport,run,args.count); b.wait("READY")
                a=Board(stack,args.a,folder,"A")
                a.command("S1" if args.scenario=="s1" else "PUB",args.transport,run,args.count)
                if args.scenario=="s2":
                    a.wait("SENT"); time.sleep(10)
                    b.sock.sendall(b"!"); a.sock.sendall(b"!")
                    b.wait("DONE")
                a.wait("DONE")
            print(json.dumps(analyze(folder)),flush=True)

if __name__=="__main__":
    main()
