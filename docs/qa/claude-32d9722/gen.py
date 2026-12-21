import random, sys
random.seed(18)
keys=["ID","ID_LIKE","PRETTY_NAME"," ID","\tID_LIKE","IDX","PRETTY_NAME "]
toks=["arch","Arch","GENTOO","ubuntu","debian","fedora","rhel","opensuse-tumbleweed","suse","nixos","NixOS","void","alpine","centos","archarm","manjaro","x"]
chars=['"',"'","\\","$","`","#"," ","\t","\r","a","b","İ","é","q",'""',"''"]
def val():
    r=random.random()
    if r<0.35:
        q=random.choice(['"',"'",""])
        body=" ".join(random.choice(toks) for _ in range(random.randint(0,3)))
        tail=random.choice(["",""," # c","\r","  ","x"," x",'"'])
        return q+body+q+tail
    s=""
    for _ in range(random.randint(0,8)):
        s+=random.choice(chars+toks)
    return s
cases=[]
for _ in range(20000):
    lines=[random.choice(keys)+"="+val() for _ in range(random.randint(1,5))]
    sep=random.choice(["\n","\r\n"])
    txt=sep.join(lines)+random.choice(["",sep,"\r"])
    cases.append(txt)
sys.stdout.buffer.write("\0".join(cases).encode())
