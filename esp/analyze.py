"""Analyze one completed run; timestamps in microseconds."""
import argparse
import csv
import json
import math
import statistics
from pathlib import Path

def distribution(values):
    if not values:
        return {"n": 0, "median_us": None, "p95_us": None}
    values = sorted(values)
    return {"n": len(values), "median_us": statistics.median(values),
            "p95_us": values[math.ceil(.95*len(values))-1]}

def rows(folder, role):
    return [line.split(",") for line in (folder/f"{role}.log").read_text().splitlines()]

def anchor(log, phase):
    samples = []
    for row in log:
        if row[:2] == ["SYNC", phase]:
            a,b,c,d = map(int,row[2:])
            rtt = (d-a)-(c-b)
            if d>=a and c>=b and rtt>=0:
                samples.append((rtt,(a+d)/2,((b-a)+(c-d))/2))
    if len(samples)<3:
        raise ValueError(f"Missing {phase} calibration")
    return min(samples)

def mapper(log):
    r1,x1,o1 = anchor(log,"pre")
    r2,x2,o2 = anchor(log,"post")
    if x2<=x1:
        raise ValueError("Clock discontinuity")
    def convert(x):
        if not x1 <= x <= x2:
            raise ValueError("Event outside calibration interval")
        return x + o1 + (o2-o1)*(x-x1)/(x2-x1)
    return convert, {"pre_offset_us":o1,"post_offset_us":o2,
                     "pre_min_rtt_us":r1,"post_min_rtt_us":r2}

def table(path, header, data):
    with path.open("w",newline="",encoding="utf-8") as f:
        writer=csv.writer(f)
        writer.writerow(header)
        writer.writerows(data)

def analyze(folder):
    meta=json.loads((folder/"run.json").read_text())
    a=rows(folder,"A")
    if ["DONE"] not in a:
        raise ValueError("A run incomplete; inspect raw logs")
    if meta["scenario"]=="s1":
        hs=[(int(r[1]),int(r[2]) if r[3]=="ok" else None,r[3]) for r in a if r[0]=="HS"]
        if [i for i,_,_ in hs]!=list(range(1,meta["count"]+1)):
            raise ValueError("Missing S1 attempts")
        table(folder/"handshake.csv",["attempt","handshake_us","status"],hs)
        result=distribution([t for _,t,status in hs if status=="ok"])
        result.update(attempts=len(hs),timeouts=sum(s=="timeout" for _,_,s in hs),
                      errors=sum(s=="error" for _,_,s in hs),success_ratio=result["n"]/len(hs))
    else:
        b=rows(folder,"B")
        if ["DONE"] not in b: raise ValueError("B run incomplete")
        fa,ca=mapper(a); fb,cb=mapper(b)
        tx={int(r[1]):(int(r[2]),int(r[3])) for r in a if r[0]=="TX"}
        if set(tx)!=set(range(1,meta["count"]+1)): raise ValueError("Missing TX log")
        rx={}; duplicates=0
        for r in b:
            if r[0]=="RX":
                seq=int(r[1])
                if seq in rx: duplicates+=1
                else: rx[seq]=int(r[2])
        data=[]; times=[]
        for seq,(t,code) in sorted(tx.items()):
            recv=rx.get(seq)
            latency=fb(recv)-fa(t) if recv is not None and code==0 else None
            if latency is not None: times.append(latency)
            data.append([meta["run_id"],seq,t,recv,code,latency])
        table(folder/"latency.csv",["run_id","seq","send_local_us","recv_local_us","publish_status","latency_us"],data)
        accepted=sum(code==0 for _,code in tx.values())
        result=distribution(times)
        invalid,overflow=next((map(int,r[1:]) for r in b if r[0]=="COUNTERS"),(0,0))
        result.update(accepted=accepted,received_unique=len(times),duplicates=duplicates,
                      invalid_payloads=invalid,log_overflow=overflow,
                      receive_ratio=len(times)/accepted if accepted else None,
                      negative_samples=sum(t<0 for t in times),clock_A=ca,clock_B=cb,
                      clock_path_uncertainty_us=sum(max(c["pre_min_rtt_us"],c["post_min_rtt_us"])/2 for c in [ca,cb]))
    (folder/"summary.json").write_text(json.dumps(result,indent=2)+"\n")
    return result

if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder",type=Path)
    print(json.dumps(analyze(parser.parse_args().folder),indent=2))
