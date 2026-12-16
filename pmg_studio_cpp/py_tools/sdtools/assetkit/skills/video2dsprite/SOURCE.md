# Source

Vendored from [agent-sprite-forge](https://github.com/0x0funky/agent-sprite-forge) (`53dce6055984c610d833e77887939cbd0fb1c92b`).
MIT License — see `LICENSE`.

Adapted for Grok Build / app-builder sandbox (image tool paths, `read_file` for image inspection, workspace-relative script paths).

## gamekit adaptation

The python scripts were reimplemented as the `gamekit` package (vectorised, tool-schema'd, backend-agnostic) and the
skill text was rewritten to call gamekit tools instead of Grok tools. The legacy random prompt builder was not ported.
