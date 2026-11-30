# purpose
provide p2p data channel to C++ apps

# directory layout
## git-tracked files
  AGENTS.md         global project rules
  AGENTS.d/INDEX.md situation-specific rules
  docs/*.md         documentations
  tests/            test scripts/cases

## local-only files
  AGENTS.local.md   host-specific rules
  sessions/
    INDEX.md        records of previous sessions
  var/              temporary files such as logs and test harnesses
  prompts/
    *.md            one-shot instruction file for agents. after reading, move it to consumed/.
    consumed/*.md   read instruction files

# rules
- no workaround without asking user.
- to avoid redoing work, ask user for any uncertains.
- use only english in git-tracked files.
- keep tests/ complete.
