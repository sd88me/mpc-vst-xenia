# Xenia 1.1.3

- Fix a freeze (MPC stops responding) when several copies or a project load: parameter updates now reach MPC at a steady pace (the JV-880 2.0.6 fix). Knobs can take a few seconds to catch up after a patch change. Check: `tests/flood.sh`.
