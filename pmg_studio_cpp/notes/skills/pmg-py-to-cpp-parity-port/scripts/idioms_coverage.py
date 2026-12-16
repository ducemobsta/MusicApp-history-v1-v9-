import json, sys, subprocess, collections
# re-run the same request generator by importing the parity script's request list is awkward; sample directly instead
binary = sys.argv[1]
reqs = [json.loads(l) for l in open(sys.argv[2])]
out = subprocess.run([binary], input="\n".join(json.dumps(r) for r in reqs) + "\n", capture_output=True, text=True).stdout.splitlines()
tot = collections.Counter()
for l in out:
    d = json.loads(l)
    for k, v in (d.get("report") or {}).items(): tot[k] += v
print(dict(tot))
