# ZufyUI vendor snapshot

- Upstream: `https://github.com/zhc9968/ZufyUI`
- Version: `2.3.2`
- Commit: `ea9c5ff6c68adfba4b13c05782574c5eddbf5aa5`
- Commit date: `2026-12-25 21:13:31 +0800`
- Copied on: `2026-12-25`

`include/` is a direct copy of the upstream `src/include/` tree at that
commit. No vendored header is edited locally. `LICENSE` and `README.md` are
also direct copies. Upstream demos, tests, generated documentation, issue
evidence and build caches are intentionally excluded.

ZBroker uses the public aggregate headers as a header-only library. When
updating, wait until the upstream release commit exists, verify the worktree
matches the commit, replace `include/` wholesale, update this file, then run
the ZBroker Release build and tests.
