"""Print a Python module without its UI panel dict and view() methods (only DSP logic)."""
import ast, sys
path = sys.argv[1]
src = open(path).read()
lines = src.split("\n")
tree = ast.parse(src)
drop = []
for node in ast.walk(tree):
    if isinstance(node, ast.Assign) and any(isinstance(t, ast.Name) and t.id in ("panel",) for t in node.targets):
        drop.append((node.lineno, node.end_lineno))
    if isinstance(node, ast.FunctionDef) and node.name in ("view", "lcd_lines", "graph", "demo_track", "panel_view"):
        drop.append((node.lineno - len(node.decorator_list), node.end_lineno))
keep = [True] * (len(lines) + 1)
for a, b in drop:
    for i in range(a, b + 1):
        keep[i] = False
for i, l in enumerate(lines, 1):
    if keep[i] and "import panel as W" not in l:
        print(l)
