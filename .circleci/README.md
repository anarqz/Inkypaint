# Inkypaint releases on CircleCI

Forgejo is the source of truth. CircleCI checks out the private GitHub mirror,
runs the existing package scripts on Ubuntu, and sends the verified Linux and
Windows packages to Forgejo. macOS is outside this pipeline.

## Connect the mirror

Use a GitHub App pipeline with `GRID0-net/Inkypaint` as both the configuration
and checkout repository. Set the config path to `.circleci/config.yml`. Add
one trigger for **Tag pushes** from that repository. The job filters accept
`v*` tags and exclude branches. Wait for the Forgejo mirror to catch up
before triggering a manual pipeline on a newly pushed branch.

Add these variables under CircleCI Project Settings → Environment Variables.

| Variable | Value |
| --- | --- |
| `FORGEJO_URL` | `https://git.doughston.dev` |
| `FORGEJO_OWNER` | `GRID0-net` |
| `FORGEJO_REPO` | `Inkypaint` |
| `FORGEJO_TOKEN` | Forgejo token scoped to `write:repository` for Inkypaint |

Enter the token in CircleCI. Limit the CircleCI project to trusted writers,
since jobs in the project can access its environment variables.

## Run a release

For a manual run, select the mirrored branch in **Trigger Pipeline** and set
`manual_release` to `true`. Leave `release_tag` empty for a
`dev-<12-character commit>` prerelease. To rebuild a specific version, supply
its tag and select the ref at that commit. Explicit `v*` tags must already
exist on Forgejo so a manual run cannot create another automatic trigger.

The publish job waits for both build jobs. It uploads the Linux tarball,
Windows ZIP and installer, and `SHA256SUMS` to a draft, checks the attachment
list, then publishes it. Rerun the failed publish job to resume an interrupted
draft. A published release with identical files is a no-op. Use a new tag to
publish differing files. Existing macOS assets are preserved.

During cutover, the same `v*` push can also start the legacy GitHub Actions
release workflow. Coordinate the test tag before pushing it so only one
publisher owns that tag. Disable GitHub Actions for Inkypaint only after both
CircleCI trigger paths are verified and the owner approves the change.
