"""Merges hand-identified runtime names (with their evidence) into runtime_names.json.
usage: python -I merge_names.py manual_names.json runtime_names.json"""
import json, sys
manual = json.load(open(sys.argv[1]))
names = json.load(open(sys.argv[2]))
for k, v in manual.items():
    names[k] = dict(v, why=v.get("why", "manual"), evidence=v.get("evidence", ""))
json.dump(names, open(sys.argv[2], "w"), indent=1)
print("names merged from %s:" % sys.argv[1].replace("\\", "/").split("/")[-1], len(manual))
