#!/usr/bin/env python3
import sys,json,os
d=os.environ["AUD_DIR"]; h=os.path.basename(sys.argv[1]); r=json.loads(sys.stdin.read() or "{}")
open(d+"/calls.log","a").write(h+" "+json.dumps(r)+"\n")
out={"ok":True}
if h=="legion-profile-helper" and "profile" in r:
    open(d+"/pp/platform-profile-0/profile","w").write(r["profile"]); out.update(effective=r["profile"],verified=True)
if h=="tune-helper" and r.get("op")=="scene_command":
    f=d+"/approved"; a=open(f).read().split("\n") if os.path.exists(f) else []
    if r.get("approve"): open(f,"a").write(r["command"]+"\n")
    elif r["command"] not in a: out={"ok":False,"error":"not approved","scene_approval_required":True}
print(json.dumps(out))
