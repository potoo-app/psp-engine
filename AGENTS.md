# PSP engine

What it is, how it is built and how it is released: `README.md`.

- Never change a file under `ppsspp/`. What the engine needs comes through PPSSPP's public classes and the hook in `potoo.cmake`, so its next release builds without a merge. A real bug in PPSSPP is fixed there.
- Code follows PPSSPP's style: tabs, C++17, and a comment only where the reason isn't in the code.
- The library may export only `potoo_engine_*`, and may open no socket. The workflow checks both.
- A new call goes into `potoo_engine.h` without changing the ones that are there, because Potoo also loads older engines. `POTOO_ENGINE_API` is raised only when that can't be kept.
- Checks: `tests/*.py` and `potoo-rounds`, as in `.github/workflows/engine.yml`.
