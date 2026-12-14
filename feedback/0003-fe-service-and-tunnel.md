---
id: "0003"
title: "Serve the explorer as a systemd unit behind the Cloudflare Tunnel"
status: done
priority: P2
area: [tools, ops, docs]
created: 2026-12-14
updated: 2026-12-14
target_gain: "The format explorer reachable at a stable public URL without a laptop, a server process in a shell, or a rebuild"
compat: "Static files + one python3 process; no new dependency; mirrors the fidx explorer unit"
---

## Summary

`tools/explorer` was usable only by opening it from a checkout. It is now a
systemd unit (`pidx-explorer.service`, static server on 127.0.0.1:8785, path
prefix `/pidx`) with a Cloudflare Tunnel ingress for `<deployment-domain>` and
`www.<deployment-domain>`, so the explorer is reachable at `https://<deployment-domain>/pidx/`.

Deployment is derived from the repository, not hand-copied: `make fe-deploy`
builds the sample index, copies the static tree to `/srv/pidx-explorer`,
restarts the unit and checks `/pidx/` returns 200.

## Architecture / Flow

```text
[browser] --> https://<deployment-domain>/pidx/
                   |
                   v
        [cloudflared.service: ingress ^/pidx(/.*)?$]
                   |
                   v
        [127.0.0.1:8785  pidx-explorer.service]
                   |
                   v
        [/srv/pidx-explorer  (index.html, js/, styles.css, demo.pidx)]
                   |
         make fe-deploy  <-- tools/explorer/ in the repo (source of truth)
```

The prefix is not stripped anywhere: the page uses relative URLs, so every
request keeps `/pidx` and the static server removes it before touching the
filesystem. The same shape the fidx explorer unit uses.

## Code targets

| File                                | Role                                                                          |
| ----------------------------------- | ----------------------------------------------------------------------------- |
| `tools/explorer/serve.py`           | static server with `--port/--prefix/--root`, correct MIME types incl. `.pidx` |
| `deploy/pidx-explorer.service`      | the unit installed at `/etc/systemd/system/`                                  |
| `Makefile` (`fe-demo`, `fe-deploy`) | build the sample index, deploy the tree, restart, verify 200                  |
| `tools/explorer/js/app.js`          | "Load sample index" button, fetches `./demo.pidx` and fails soft when absent  |
| `<operator tunnel config>`     | two ingress rules (`<deployment-domain>`, `www.<deployment-domain>`)                              |

## Verification gates

| Gate          | Result                                                                                                    |
| ------------- | --------------------------------------------------------------------------------------------------------- |
| Unit          | `systemctl is-active pidx-explorer` → active                                                              |
| Local         | `/pidx/`, `/pidx/js/core.js`, `/pidx/demo.pidx` → 200                                                     |
| Public        | `https://<deployment-domain>/pidx/` → 200 (3958 B), assets and sample index 200                                     |
| Sample parses | the served `demo.pidx` parses in the explorer's own parser: 85 docs, 23 terms, `alpha beta` traces 4 hits |
| Config safety | tunnel config backed up before editing, YAML revalidated (26 rules)                                       |

## Decision log

- **2026-12-14** — systemd + tunnel ingress rather than serving the explorer
  from the ogit process: the explorer is a static tree, and giving it its own
  unit keeps a UI regression from being able to affect the git service.
- **2026-12-14** — the sample index is generated at deploy time by
  `tools/explorer/fixture.c` (the same generator the parity test uses), so the
  public demo can never describe a format the engine no longer writes. It is
  gitignored.
- **2026-12-14** — prefix-preserving ingress (no `uri strip_prefix`): the page's
  relative URLs keep working under a path mount, which is also why the fidx
  explorer is mounted the same way.
