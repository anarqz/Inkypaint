#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the inkypaint contributors
# Set up mirrors between Forgejo and GitHub for every repository of an organization, through the two APIs.
#
#   push: each repository of the Forgejo organization gets a push mirror to the GitHub organization (Forgejo is the
#         source, GitHub a copy). A repository that already has a push mirror to the same address is left alone.
#   pull: each repository of the GitHub organization that Forgejo does not have yet is migrated as a pull mirror
#         (GitHub is the source, the Forgejo copy is read only).
#
# Do not use both for one repository: a pull mirror is read only, so a push mirror of it would only copy GitHub back.
#
# Tokens come from the environment, never from the command line:
#   FORGEJO_TOKEN   an access token of an account that can administer the Forgejo organization's repositories
#   GITHUB_TOKEN    a token that can write the GitHub repositories (push) or read them (pull)
#
#   scripts/forgejo-mirror-org.sh push|pull ORG [--forgejo URL] [--github-org NAME] [--interval 10m0s] [--dry-run]
set -euo pipefail
shopt -s inherit_errexit

mode=${1:-}
org=${2:-}
forgejo=https://git.doughston.dev
github_org=$org
interval=10m0s
dry=0
[ "$mode" = push ] || [ "$mode" = pull ] || { sed -n '4,20p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
[ -n "$org" ] || { echo "give the organization name" >&2; exit 2; }
shift 2
while [ $# -gt 0 ]; do
    case "$1" in
        --forgejo) forgejo=$2; shift 2 ;;
        --github-org) github_org=$2; shift 2 ;;
        --interval) interval=$2; shift 2 ;;
        --dry-run) dry=1; shift ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done
: "${FORGEJO_TOKEN:?set FORGEJO_TOKEN}"
: "${GITHUB_TOKEN:?set GITHUB_TOKEN}"
api="$forgejo/api/v1"
fauth="Authorization: token $FORGEJO_TOKEN"

# every page of a Forgejo list
forgejo_repos() {
    local page=1 out
    while :; do
        out=$(curl -fsS -H "$fauth" "$api/orgs/$org/repos?limit=50&page=$page") || return 1
        [ "$(jq length <<<"$out")" -gt 0 ] || break
        jq -r '.[].name' <<<"$out"
        page=$((page + 1))
    done
}

github_repos() {
    local page=1 out
    while :; do
        out=$(curl -fsS -H "Authorization: Bearer $GITHUB_TOKEN" "https://api.github.com/orgs/$github_org/repos?per_page=100&page=$page") || return 1
        [ "$(jq length <<<"$out")" -gt 0 ] || break
        jq -r '.[] | select(.archived | not) | .name' <<<"$out"
        page=$((page + 1))
    done
}

if [ "$mode" = push ]; then
    repos=$(forgejo_repos) || { echo "could not list the Forgejo repositories of $org (is FORGEJO_TOKEN right?)" >&2; exit 1; }
    for repo in $repos; do
        remote="https://github.com/$github_org/$repo.git"
        have=$(curl -fsS -H "$fauth" "$api/repos/$org/$repo/push_mirrors" | jq -r --arg r "$remote" '[.[] | select(.remote_address == $r)] | length')
        if [ "$have" -gt 0 ]; then echo "$repo: push mirror exists"; continue; fi
        if [ "$dry" = 1 ]; then echo "$repo: would add a push mirror to $remote"; continue; fi
        body=$(jq -n --arg r "$remote" --arg u "$github_org" --arg p "$GITHUB_TOKEN" --arg i "$interval" \
            '{remote_address: $r, remote_username: $u, remote_password: $p, interval: $i, sync_on_commit: true}')
        if curl -fsS -X POST -H "$fauth" -H "Content-Type: application/json" -d "$body" "$api/repos/$org/$repo/push_mirrors" > /dev/null; then
            echo "$repo: push mirror added"
        else
            echo "$repo: could not add the push mirror (does the GitHub repository exist, and can the token write it?)" >&2
        fi
    done
else
    existing=$(forgejo_repos) || { echo "could not list the Forgejo repositories of $org (is FORGEJO_TOKEN right?)" >&2; exit 1; }
    repos=$(github_repos) || { echo "could not list the GitHub repositories of $github_org (is GITHUB_TOKEN right?)" >&2; exit 1; }
    for repo in $repos; do
        if grep -qxF "$repo" <<<"$existing"; then echo "$repo: Forgejo has it"; continue; fi
        if [ "$dry" = 1 ]; then echo "$repo: would migrate it as a pull mirror"; continue; fi
        body=$(jq -n --arg c "https://github.com/$github_org/$repo.git" --arg o "$org" --arg n "$repo" --arg t "$GITHUB_TOKEN" --arg i "$interval" \
            '{clone_addr: $c, repo_owner: $o, repo_name: $n, service: "github", auth_token: $t, mirror: true, mirror_interval: $i}')
        if curl -fsS -X POST -H "$fauth" -H "Content-Type: application/json" -d "$body" "$api/repos/migrate" > /dev/null; then
            echo "$repo: pull mirror made"
        else
            echo "$repo: could not migrate it" >&2
        fi
    done
fi
