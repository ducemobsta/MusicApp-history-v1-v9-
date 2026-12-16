"""Turn a Python module that only holds data literals (NAME = {...}) into JSON, without executing it.
usage: python3 -I py_literal_to_json.py SRC.py NAME OUT.json [--pairs]   (ast.literal_eval: no code runs)"""
import ast, json, sys
src, name, out = sys.argv[1], sys.argv[2], sys.argv[3]
tree = ast.parse(open(src, encoding="utf-8").read())
val = None
for node in tree.body:
    if isinstance(node, ast.Assign) and any(isinstance(t, ast.Name) and t.id == name for t in node.targets):
        val = ast.literal_eval(node.value)
if val is None:
    sys.exit(f"{name} not found as a literal in {src}")
if isinstance(val, dict) and "--pairs" in sys.argv:
    val = [[k, v] for k, v in val.items()]   # keeps the order (JSON objects are unordered)
json.dump(val, open(out, "w", encoding="utf-8"), indent=0, sort_keys=False)
print(out, type(val).__name__, len(val))
