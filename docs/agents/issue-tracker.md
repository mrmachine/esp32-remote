# Issue tracker: hybrid local and GitHub

Private development work lives as Markdown under `.scratch/`. Public reports, accepted public work and developer collaboration live in GitHub Issues for `mrmachine/esp32-remote`.

Never publish local planning material to GitHub unless the user explicitly asks.

## Local development conventions

- One feature per directory: `.scratch/<feature-slug>/`
- The spec is `.scratch/<feature-slug>/spec.md`
- Implementation tickets live at `.scratch/<feature-slug>/issues/<NN>-<slug>.md`
- Ticket numbers start at `01`
- Record triage state with a `Status:` line
- Append discussion under `## Comments`

When a skill says "publish to the issue tracker", create local Markdown unless the user explicitly requests public collaboration.

When a skill says "fetch the relevant ticket":

- A `.scratch/...` path refers to a local ticket.
- `#<number>` refers to a GitHub Issue.

## GitHub conventions

Use the `gh` CLI for public issue operations.

- Create: `gh issue create --title "..." --body "..."`
- Read: `gh issue view <number> --comments`
- List: `gh issue list`
- Comment: `gh issue comment <number> --body "..."`
- Label: `gh issue edit <number> --add-label "..."`
- Close: `gh issue close <number> --comment "..."`

`/triage` processes incoming GitHub Issues. Specs, decision maps and implementation tickets remain local unless the user asks to publish them.

Pull requests are not a triage request surface.

## Promoting local work

When local work is ready for public collaboration, create a GitHub Issue containing a deliberate public summary. Do not copy private notes wholesale. Add the resulting issue number to the local ticket.

## Local wayfinding

- Map: `.scratch/<effort>/map.md`
- Child ticket: `.scratch/<effort>/issues/NN-<slug>.md`
- Record ticket type with `Type: research`, `prototype`, `grilling` or `task`
- Record progress with `Status: claimed` or `Status: resolved`
- Record dependencies with `Blocked by: NN, NN`
- Resolve a ticket by adding `## Answer`, setting its status to `resolved`, and updating the map
