"""Builds the recompiler's function table: every function of the il2cpp
section plus the pure runtime functions of frontier.json, with names from
methods.json. usage: python -I make_table.py functions.json frontier.json methods.json out.json"""
import json, sys
funcs, frontier, methods, out = sys.argv[1:5]
generated = set(json.load(open(sys.argv[5]))["generated"]) if len(sys.argv) > 5 else set()
names = {}
for m in json.load(open(methods)):
    names.setdefault(m["addr"], m["name"])
allf = json.load(open(funcs))["functions"]
translate = set(json.load(open(frontier))["translate"])
table = [{"addr": f["addr"], "size": f["size"], "name": names.get(f["addr"], "")}
         for f in allf if f["sec"] == "il2cpp" or f["addr"] in translate or f["addr"] in generated]
table.sort(key=lambda f: f["addr"])
json.dump({"functions": table}, open(out, "w"))
print("functions to translate:", len(table), "named:", sum(1 for f in table if f["name"]))
