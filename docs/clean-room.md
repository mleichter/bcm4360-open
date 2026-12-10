# Clean-room rules

The driver must be an independent implementation. To keep it that way:

1. **Analysis and implementation are separate.** Reverse engineering of the
   proprietary driver happens outside this repository. Its only output here is
   the specification in `docs/spec/`.
2. **The specification describes behaviour, not code.** Allowed: register
   offsets, bit meanings, values written, ordering and timing, state machines,
   descriptions in prose. Not allowed: decompiled or disassembled code,
   Broadcom function bodies, or Broadcom identifiers beyond what is needed to
   name a hardware block.
3. **No Broadcom binary data.** Calibration and channel tables are not copied
   wholesale. Where per-channel values are needed, document how they are
   derived or measured; decide case by case (and record the decision) before
   any table enters the repository.
4. **Driver code cites the spec.** Non-obvious register sequences reference the
   section of `docs/spec/` they implement.
5. **Contributors state their exposure.** Note in the pull request whether you
   have read the proprietary driver's code or decompiler output.

Note: the initial specification work was done by the same person (assisted by
an AI tool) who will write the first driver code, so the separation is a
process discipline rather than two separate teams.

## Decisions under rule 3

- **2026-12-10, PHY tables and channel tuning records.** The initial AC-PHY
  tables and the 2069 radio's per-channel tuning records are Broadcom data
  and stay out of the repository. They are treated like the microcode: the
  extraction tool reads them from the user's own copy of the proprietary
  driver at install time and checks them against SHA-256 checksums. The
  specification documents their layout, order and use
  ([spec/phy-tables.md](spec/phy-tables.md)); the symbol names the tool
  needs to locate them are listed there and are the only Broadcom
  identifiers involved.
