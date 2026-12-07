"""Offline checks for clock calibration, missing seq, failed handshakes and control ordering."""
import json
from pathlib import Path
import socket
import tempfile
import threading
import unittest
from unittest.mock import patch
import sys
import run
from analyze import analyze

def fixture_sync(local,offset):
    return [f"SYNC,pre,{local+10*i},{local+10*i+offset+3},{local+10*i+offset+4},{local+10*i+7}" for i in range(3)]

class HostTest(unittest.TestCase):
    def test_one_way_with_two_clock_origins(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder=Path(tmp)
            (folder/"run.json").write_text(json.dumps(dict(scenario="s2",run_id="test",count=3)))
            def save(role,base,offset,lines):
                pre=fixture_sync(base,offset)
                post=[s.replace("pre","post") for s in fixture_sync(base+2000,offset)]
                (folder/f"{role}.log").write_text("\n".join(pre+lines+post+["DONE"]))
            save("A",100,10000,["TX,1,501,0","TX,2,601,0","TX,3,701,0"])
            save("B",1100,9000,["RX,1,1511,0","RX,1,1512,0","RX,3,1715,0","COUNTERS,0,0"])
            result=analyze(folder)
            self.assertEqual((result["median_us"],result["p95_us"]),(12,14))
            self.assertEqual(result["duplicates"],1)
            self.assertEqual(result["receive_ratio"],2/3)
            self.assertEqual(result["clock_path_uncertainty_us"],6)
    def test_s1_errors_are_not_zero_latency(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder=Path(tmp)
            (folder/"run.json").write_text('{"scenario":"s1","count":3}')
            (folder/"A.log").write_text("HS,1,8020,ok\nHS,2,-1,timeout\nHS,3,-1,error\nDONE\n")
            result=analyze(folder)
            self.assertEqual((result["n"],result["timeouts"],result["errors"]),(1,1,1))
            self.assertEqual(result["median_us"],8020)

    def test_real_control_and_clock_sockets(self):
        a_ip,b_ip="127.0.0.21","127.0.0.22"
        order=[]; failures=[]
        def board(server,role):
            try:
                with server,server.accept()[0] as conn,conn.makefile("rb") as stream:
                    conn.settimeout(5)
                    mode,_,_,count=stream.readline().decode().split()
                    self.assertEqual((mode,int(count)),("SUB" if role=="B" else "PUB",2))
                    log=fixture_sync(100,1000)
                    def send(lines): conn.sendall(("\n".join(lines)+"\n").encode())
                    # Check the live host clock service returns our nonce and ordered timestamps.
                    with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as clock:
                        clock.settimeout(3); clock.sendto(b"CLOCK 67",("127.0.0.1",7491))
                        nonce,t2,t3,_=map(int,clock.recv(128).split())
                        self.assertEqual(nonce,67); self.assertGreaterEqual(t3,t2)
                    order.append(role+" ready"); send(log+["READY"])
                    if role=="A": send(["SENT"])
                    self.assertEqual(stream.read(1),b"!")
                    events=["RX,1,777,0"] if role=="B" else ["TX,1,750,0","TX,2,850,0"]
                    send(events+["COUNTERS,0,0"]+[s.replace("pre","post") for s in fixture_sync(1000,1000)]+["DONE"])
            except BaseException as exc:
                failures.append(exc)
        threads=[]
        for ip,role in [(a_ip,"A"),(b_ip,"B")]:
            server=socket.socket(); server.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1)
            server.bind((ip,7490)); server.listen(1); server.settimeout(8)
            thread=threading.Thread(target=board,args=(server,role),daemon=True)
            thread.start(); threads.append(thread)
        with tempfile.TemporaryDirectory() as tmp:
            args=["run.py","s2","--broker","127.0.0.1","--a",a_ip,"--b",b_ip,"--iface","lo",
                  "--transport","quic","--count","2","--out",tmp]
            def host_cmd(*params):
                return '[{"dev":"lo"}]' if params[0]=="ip" else "qdisc noqueue 0: root"
            with patch.object(sys,"argv",args), patch.object(run,"cmd",host_cmd),patch.object(run.time,"sleep",lambda _:None):
                run.main()
            for thread in threads: thread.join(5)
            if failures: raise failures[0]
            self.assertEqual(order,["B ready","A ready"])
            result=json.loads(next(Path(tmp).glob("*/summary.json")).read_text())
            self.assertEqual((result["receive_ratio"],result["median_us"]),(.5,27))
if __name__=="__main__":
    unittest.main()
