# ADR-0023: Lab fault controller and environment guards

- Status: Accepted (Phase 6). Implements ADR-0002's privileged controller and overview §6.9.
- Date: 2026-11-28

## Context
Phase 6 injects faults: network latency, cuts and resets, node crashes and pauses, stalled
replication, resource pressure and workload spikes. A fault injector is the most dangerous
component in the project. Pointed at the wrong host it stops a real database. The master spec
says: never run destructive faults against external or production systems.

ADR-0002 already decided that one separate process, `ft-faultctl`, holds the privileges, and
overview §6.9 listed five guards. This ADR records how they are built and what they check.

## Decision
1. **One privileged process.** `ft-faultctl` is the only FaultTwin process that runs `docker`
   or talks to Toxiproxy. The experiment runner (`faulttwin-chaos`) holds no Docker access and
   asks for faults over a loopback REST API (`POST/GET/DELETE /v1/faults`) with a Bearer lab
   token. Workload spikes are the exception: they are extra client connections, need no
   privilege, and run in the runner.
2. **Every network fault goes through Toxiproxy 2.12.0.** The client path (application to
   primary), the replication path (each replica's WAL receiver to the primary) and the
   monitoring path (collectors to each node) each have their own proxy. Network faults are
   toxics on a proxy, or a disabled proxy, and never need privileges inside a database
   container. The replicas replicate through Toxiproxy; their entrypoint re-points
   `primary_conninfo` on every start, so existing volumes need no reset.
3. **Guards, all evaluated on every request (pure function, `evaluate_guards`):**
   - `lab_environment`: the controller was started with `FAULTTWIN_ENV=lab`. It also refuses to
     start without it.
   - `lab_token`: the token file exists, is a regular file, mode 0600, owned by the controller's
     user, at least 32 characters, and equals the presented Bearer token (constant-time compare).
   - `known_target`: the target is in the allow-list `lab/faultctl/lab-targets.json`, has a
     proxy for the requested path, and the fault kind fits the node role. The meta-db and the
     observability stack are not in it.
   - `target_label`, `compose_project`: the container (found by Compose project and service
     labels, never by a name the caller supplies) has `faulttwin.role=lab-target` and belongs to
     the Compose project `faulttwin-lab`.
   - `lab_network`: the container is attached only to `faulttwin-lab`, with an RFC 1918 or
     link-local IPv4 address.
   - `lab_guc`: the PostgreSQL server reports `faulttwin.lab = on` (a setting a production
     server would not have), read with `psql` inside the container.
   - `toxiproxy` (network faults): the Toxiproxy container passes the label, project and network
     guards too, and the proxy's upstream is the target itself (monitor path) or the primary
     (client and replication paths), so a proxy name cannot be used to reach another host.
   - `duration`: at most `max_duration_s` (300 s in the lab config, ceiling 30 min).
   - `one_fault_per_target`, `active_limit` (4).
4. **Facts are gathered only after the environment and token pass.** A caller without the token
   cannot make the controller even run `docker inspect`.
5. **Revert before apply.** Each fault is registered with its revert plan and deadline before
   the change is made. A reaper thread reverts at the deadline (the runner asks for the step
   duration plus a 10 s margin) and retries failed reverts. Shutdown reverts everything, newest
   first, and exits 1 if anything is left. At startup the controller removes leftover `ft-*`
   toxics and re-enables disabled proxies, and audits what it changed.
6. **Burners end on their own.** CPU, memory and disk-I/O pressure run as a process group in the
   target container (`docker exec -d ... setsid sh -c`) that exits after duration + 5 s even if
   the controller dies. A CPU limit is applied with `docker update --cpus` and restored.
7. **Audit.** Every evaluation (allowed or refused, with every guard's result), registration,
   apply, apply failure, revert and revert failure is one JSON line in an append-only audit log
   (`.lab/faultctl-audit.jsonl`). The token is never written.
8. **No shell, loopback only.** `docker` runs through `posix_spawnp` with an argument vector.
   Every value placed in a burner script is an enum-derived constant or a validated integer.
   The controller listens on 127.0.0.0/8 only, and talks to the Toxiproxy admin API over a
   loopback-only HTTP/1.1 client.

## Alternatives considered
- **Pumba or Chaos Mesh:** Chaos Mesh needs Kubernetes; Pumba needs the Docker socket in a
  container and its own guard story. Neither checks `faulttwin.lab=on`.
- **`tc netem` inside the containers:** needs `NET_ADMIN` in every database container and
  cannot separate the client, replication and monitoring paths as cleanly.
- **`docker update --memory` for memory pressure:** it caps memory instead of consuming it, and
  a cap below PostgreSQL's working set gets the server OOM-killed, which is a crash, not
  pressure. A process that holds N MiB is used instead.
- **`recovery_min_apply_delay` for stalled replication** (named in overview §6.9): it needs a
  restart or reload of the replica and delays every record. `pg_wal_replay_pause()` stops
  replay at once and resumes it at once, which makes ground-truth timestamps sharper.
- **A `stress-ng` sidecar** (overview §6.9): an extra image and a shared PID namespace for no
  extra capability; `sh` loops are enough for the pressure levels used.

## Consequences
- In the lab the separation is of capability, not of OS user: `ft-faultctl` runs on the host as
  the same user as the runner (it needs the Docker CLI). Running it in its own container with
  only the Docker socket is Phase 11 hardening.
- A crash of the controller mid-apply leaves a node fault (pause, stop, CPU limit) in place
  until someone reverts it; toxics and disabled proxies are reconciled at the next start, and
  burners end on their own. This is documented in the limitations.
- Docker cannot clear a CPU limit (`--cpus 0` is ignored), so a container that had none gets a
  limit equal to every host CPU after a CPU fault, which does not throttle it.
- Toxiproxy becomes a lab dependency. In this cloud container the official image could not be
  pulled (registry blob host blocked); a local image built from the same release's checksummed
  binaries was used through `FT_TOXIPROXY_IMAGE`. On the Mac and in CI the default is the
  official multi-arch image, pinned by digest.
