# ZufyUI vendor snapshot

- Upstream: `https://github.com/zhc9968/ZufyUI`
- Version: `2.3.4`
- Commit: `2df7afb501d89e2474a9ae3f1b9f0a7ed7754c43`
- Commit date: `2026-12-26 12:04:46 +0800`
- Copied on: `2026-12-26`

`include/` is a direct copy of the upstream `src/include/` tree at that
commit. No vendored header is edited locally. `LICENSE` and `README.md` are
also direct copies. Upstream demos, tests, generated documentation, issue
evidence and build caches are intentionally excluded.

ZBroker uses the public aggregate headers as a header-only library. When
updating, wait until the upstream release commit exists, verify the worktree
matches the commit, replace `include/` wholesale, update this file, then run
the ZBroker Release build and tests.
