# BCM4360 hardware specification

Work in progress. Each file documents one hardware area.

| File | Area | Status |
|---|---|---|
| [chanspec.md](chanspec.md) | Channel specification word | draft |
| [radio-2069-tuning.md](radio-2069-tuning.md) | Tuning the 2069 radio to a channel | draft, partial |
| phy-init.md | AC-PHY initialisation sequence | todo |
| register-access.md | How PHY and radio registers are reached over MMIO | todo |

Conventions: register numbers in hex. "PHY reg" means the AC-PHY register space,
"radio reg" the 2069 radio register space; both are reached indirectly (see
register-access.md, todo).
